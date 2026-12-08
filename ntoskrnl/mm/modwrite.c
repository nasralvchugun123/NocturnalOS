/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Modified page writer and mapped page writer
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * Pages on the modified list are written out by two threads. The modified
 * page writer clusters private and paging file backed pages into contiguous
 * paging file slots. Pages of mapped data files are handed to the mapped
 * page writer, which writes them to their files: a file system that needs
 * memory to complete such a write never blocks paging file writes.
 *
 * While a page is written it is referenced and marked write in progress; it
 * returns to standby when the write succeeds and stays modified otherwise.
 */

/* GLOBALS *******************************************************************/

#define MI_WRITER_SCAN_LIMIT                256
#define MI_MAPPED_QUEUE_MAXIMUM             1024

//
// Frames waiting for the mapped page writer, chained through u1.Flink and
// protected by the PFN lock
//
static PFN_NUMBER MiMappedPageQueueHead;
static ULONG MiMappedPageQueueCount;

/* CLASSIFICATION ************************************************************/

//
// Data file page whose prototype still knows its subsection
//
FORCEINLINE
BOOLEAN
MiIsMappedFilePage(_In_ PMMPFN Pfn1)
{
    PSUBSECTION Subsection;

    if (!Pfn1->u3.e1.PrototypePte || !MI_IS_PTE_PROTOTYPE(Pfn1->OriginalPte)) return FALSE;

    Subsection = (PSUBSECTION)MI_GET_SUBSECTION_ADDRESS(&Pfn1->OriginalPte);
    return (Subsection->ControlArea->FilePointer != NULL) && !Subsection->ControlArea->u.Flags.Image;
}

FORCEINLINE
BOOLEAN
MiIsNoWritePage(_In_ PMMPFN Pfn1)
{
    PSUBSECTION Subsection = (PSUBSECTION)MI_GET_SUBSECTION_ADDRESS(&Pfn1->OriginalPte);
    return Subsection->ControlArea->u.Flags.NoModifiedWriting;
}

/* PAGING FILE WRITES ********************************************************/

//
// Gather up to Max paging file bound pages from the head of the modified
// list, handing mapped file pages over on the way. PFN lock held.
//
static
ULONG
MiGatherPagingFileCluster(
    _Out_writes_(Max) PPFN_NUMBER Pages,
    _In_ ULONG Max)
{
    PFN_NUMBER PageFrameIndex, Next;
    PMMPFN Pfn1;
    ULONG Count = 0, Scanned = 0;

    PageFrameIndex = MmModifiedPageListHead.Flink;
    while ((PageFrameIndex != MM_EMPTY_LIST) && (Scanned++ < MI_WRITER_SCAN_LIMIT))
    {
        if (Max && (Count == Max)) break;

        Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
        Next = Pfn1->u1.Flink;

        if (MiIsMappedFilePage(Pfn1))
        {
            MiUnlinkPageFromList(Pfn1);

            if (MiIsNoWritePage(Pfn1))
            {
                MiInsertPageInList(&MmModifiedNoWritePageListHead, PageFrameIndex);
            }
            else if (MiMappedPageQueueCount < MI_MAPPED_QUEUE_MAXIMUM)
            {
                //
                // Hold it for the mapped writer
                //
                Pfn1->u3.e2.ReferenceCount = 1;
                Pfn1->u3.e1.PageLocation = TransitionPage;
                Pfn1->u1.Flink = MiMappedPageQueueHead;
                MiMappedPageQueueHead = PageFrameIndex;
                MiMappedPageQueueCount++;
            }
            else
            {
                MiInsertPageInList(&MmModifiedPageListHead, PageFrameIndex);
            }
        }
        else if (Count < Max)
        {
            Pages[Count++] = PageFrameIndex;
        }

        PageFrameIndex = Next;
    }

    if (MiMappedPageQueueCount) KeSetEvent(&MiMappedPageWriterEvent, IO_NO_INCREMENT, FALSE);
    return Count;
}

static
BOOLEAN
MiWritePagingFileCluster(VOID)
{
    PFN_NUMBER Pages[MI_MAXIMUM_WRITE_CLUSTER];
    PMMPAGING_FILE PagingFile;
    PMMPFN Pfn1;
    LARGE_INTEGER Offset;
    IO_STATUS_BLOCK IoStatus;
    struct
    {
        MDL Mdl;
        PFN_NUMBER Page[MI_MAXIMUM_WRITE_CLUSTER];
    } Cluster;
    KEVENT Event;
    ULONG Count, i, PageFileIndex, PageFileOffset, Protection;
    NTSTATUS Status;
    KIRQL OldIrql;

    if (!MmNumberOfPagingFiles) return FALSE;

    OldIrql = MiAcquirePfnLock();

    Count = MiGatherPagingFileCluster(Pages, MI_MAXIMUM_WRITE_CLUSTER);
    if (!Count)
    {
        MiReleasePfnLock(OldIrql);
        return FALSE;
    }

    //
    // Contiguous slots for the whole cluster, or fewer pages
    //
    PageFileOffset = 0;
    while (Count && !(PageFileOffset = MiAllocatePageFileSpace(Count, &PageFileIndex)))
    {
        Count /= 2;
    }

    if (!Count)
    {
        MiReleasePfnLock(OldIrql);
        return FALSE;
    }

    for (i = 0; i < Count; i++)
    {
        Pfn1 = MI_PFN_ELEMENT(Pages[i]);

        MiUnlinkPageFromList(Pfn1);
        Pfn1->u3.e2.ReferenceCount = 1;
        Pfn1->u3.e1.PageLocation = TransitionPage;
        Pfn1->u3.e1.WriteInProgress = 1;
        Pfn1->u3.e1.Modified = 0;

        //
        // A previous copy is stale; the page's home becomes the new slot
        //
        MiReleasePageFileSpace(Pfn1->OriginalPte);
        Protection = MI_GET_PROTECTION_FROM_SOFT_PTE(&Pfn1->OriginalPte);
        if (MI_IS_PTE_PROTOTYPE(Pfn1->OriginalPte)) Protection = MM_EXECUTE_WRITECOPY;
        MI_MAKE_PAGEFILE_PTE(&Pfn1->OriginalPte, PageFileIndex, PageFileOffset + i, Protection);

        Cluster.Page[i] = Pages[i];
    }

    MiReleasePfnLock(OldIrql);

    PagingFile = MmPagingFile[PageFileIndex];

    MmInitializeMdl(&Cluster.Mdl, NULL, (SIZE_T)Count << PAGE_SHIFT);
    Cluster.Mdl.MdlFlags |= MDL_PAGES_LOCKED;

    Offset.QuadPart = (LONGLONG)PageFileOffset << PAGE_SHIFT;
    KeInitializeEvent(&Event, NotificationEvent, FALSE);

    Status = IoSynchronousPageWrite(PagingFile->File, &Cluster.Mdl, &Offset, &Event, &IoStatus);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, WrPageOut, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    if (Cluster.Mdl.MdlFlags & MDL_MAPPED_TO_SYSTEM_VA)
    {
        MmUnmapLockedPages(Cluster.Mdl.MappedSystemVa, &Cluster.Mdl);
    }

    InterlockedIncrement((PLONG)&MmDirtyWriteIoCount);
    InterlockedExchangeAdd((PLONG)&MmDirtyPagesWriteCount, (LONG)Count);

    OldIrql = MiAcquirePfnLock();
    for (i = 0; i < Count; i++)
    {
        Pfn1 = MI_PFN_ELEMENT(Pages[i]);
        Pfn1->u3.e1.WriteInProgress = 0;

        if (!NT_SUCCESS(Status))
        {
            //
            // Keep the data; the slot is useless
            //
            Protection = MI_GET_PROTECTION_FROM_SOFT_PTE(&Pfn1->OriginalPte);
            MiReleasePageFileSpace(Pfn1->OriginalPte);
            MI_MAKE_DEMAND_ZERO_PTE(&Pfn1->OriginalPte, Protection);
            Pfn1->u3.e1.Modified = 1;
        }

        MiDecrementReferenceCount(Pfn1, Pages[i]);
    }
    MiReleasePfnLock(OldIrql);

    if (!NT_SUCCESS(Status)) DPRINT1("Mm: paging file write failed: %lx\n", Status);
    return NT_SUCCESS(Status);
}

VOID
NTAPI
MiModifiedPageWriter(
    _In_ PVOID StartContext)
{
    LARGE_INTEGER Timeout;
    PFN_NUMBER Target;
    ULONG Clusters;

    UNREFERENCED_PARAMETER(StartContext);

    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY + 1);
    Timeout.QuadPart = -10 * 1000 * 1000 * 5;

    for (;;)
    {
        KeWaitForSingleObject(&MmModifiedPageWriterEvent, WrFreePage, KernelMode, FALSE, &Timeout);
        KeClearEvent(&MmModifiedPageWriterEvent);

        //
        // Under pressure write until the list is short; otherwise just
        // keep it below its maximum
        //
        Target = (MmAvailablePages < MmPlentyFreePages) ? MmModifiedPageMinimum : (MmModifiedPageMaximum / 2);

        Clusters = 0;
        while ((MmModifiedPageListHead.Total > Target) && (Clusters < 4096))
        {
            if (!MiWritePagingFileCluster()) break;
            Clusters++;
        }

        //
        // Mapped file pages also go out periodically, pressure or not
        //
        if (MmModifiedPageListHead.Total)
        {
            KIRQL OldIrql = MiAcquirePfnLock();
            PFN_NUMBER Unused[1];
            (VOID)MiGatherPagingFileCluster(Unused, 0);
            MiReleasePfnLock(OldIrql);
        }
    }
}

/* MAPPED FILE WRITES ********************************************************/

//
// Claim neighbours of a queued page that are also on the modified list
//
static
ULONG
MiClusterMappedPages(
    _In_ PMMPFN Pfn1,
    _In_ PSUBSECTION Subsection,
    _Out_writes_(MI_MAXIMUM_WRITE_CLUSTER) PPFN_NUMBER Pages,
    _In_ PFN_NUMBER FirstPage)
{
    PMMPTE ProtoPte, LastPte;
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn2;
    MMPTE TempPte;
    ULONG Count = 1;

    Pages[0] = FirstPage;
    ProtoPte = MI_PFN_PTE_ADDRESS(Pfn1) + 1;
    LastPte = Subsection->SubsectionBase + Subsection->PtesInSubsection;

    while ((Count < MI_MAXIMUM_WRITE_CLUSTER) && (ProtoPte < LastPte))
    {
        TempPte = *ProtoPte;
        if (!MI_IS_PTE_TRANSITION(TempPte)) break;

        PageFrameIndex = MI_GET_PAGE_FRAME_FROM_TRANSITION_PTE(&TempPte);
        Pfn2 = MI_PFN_ELEMENT(PageFrameIndex);
        if ((Pfn2->u3.e2.ReferenceCount != 0) || (Pfn2->u3.e1.PageLocation != ModifiedPageList)) break;

        MiUnlinkPageFromList(Pfn2);
        Pfn2->u3.e2.ReferenceCount = 1;
        Pfn2->u3.e1.PageLocation = TransitionPage;
        Pfn2->u3.e1.WriteInProgress = 1;
        Pfn2->u3.e1.Modified = 0;
        Pages[Count++] = PageFrameIndex;
        ProtoPte++;
    }

    return Count;
}

static
VOID
NTAPI
MiMappedPageWriter(
    _In_ PVOID StartContext)
{
    PFN_NUMBER Pages[MI_MAXIMUM_WRITE_CLUSTER];
    PFN_NUMBER PageFrameIndex;
    PSUBSECTION Subsection;
    PMMPFN Pfn1;
    LARGE_INTEGER Offset;
    IO_STATUS_BLOCK IoStatus;
    ULONG64 DataEnd;
    ULONG Count, ByteCount, i;
    NTSTATUS Status;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(StartContext);

    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY + 1);

    for (;;)
    {
        KeWaitForSingleObject(&MiMappedPageWriterEvent, WrFreePage, KernelMode, FALSE, NULL);
        KeClearEvent(&MiMappedPageWriterEvent);

        for (;;)
        {
            OldIrql = MiAcquirePfnLock();

            PageFrameIndex = MiMappedPageQueueHead;
            if (!PageFrameIndex)
            {
                MiReleasePfnLock(OldIrql);
                break;
            }

            Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
            MiMappedPageQueueHead = Pfn1->u1.Flink;
            MiMappedPageQueueCount--;
            Pfn1->u1.Flink = 0;

            //
            // The page may have been deleted or faulted back meanwhile
            //
            if (MI_PFN_IS_DELETED(Pfn1) || !Pfn1->u3.e1.Modified || !MiIsMappedFilePage(Pfn1))
            {
                MiDecrementReferenceCount(Pfn1, PageFrameIndex);
                MiReleasePfnLock(OldIrql);
                continue;
            }

            Pfn1->u3.e1.WriteInProgress = 1;
            Pfn1->u3.e1.Modified = 0;

            Subsection = (PSUBSECTION)MI_GET_SUBSECTION_ADDRESS(&Pfn1->OriginalPte);
            Count = MiClusterMappedPages(Pfn1, Subsection, Pages, PageFrameIndex);

            MiReleasePfnLock(OldIrql);

            Offset.QuadPart = (LONGLONG)MiStartingOffset(Subsection, MI_PFN_PTE_ADDRESS(Pfn1));
            DataEnd = ((ULONG64)Subsection->StartingSector << 9) +
                      ((ULONG64)Subsection->NumberOfFullSectors << 9) +
                      Subsection->u.SubsectionFlags.SectorEndOffset;

            if ((ULONG64)Offset.QuadPart >= DataEnd)
            {
                Status = STATUS_SUCCESS;
            }
            else
            {
                ByteCount = (ULONG)min((ULONG64)Count << PAGE_SHIFT,
                                       ALIGN_UP_BY(DataEnd - Offset.QuadPart, 512));
                Status = MiWritePageRun(Subsection->ControlArea->FilePointer,
                                        &Offset, Pages, Count, ByteCount, &IoStatus);
            }

            OldIrql = MiAcquirePfnLock();
            for (i = 0; i < Count; i++)
            {
                Pfn1 = MI_PFN_ELEMENT(Pages[i]);
                Pfn1->u3.e1.WriteInProgress = 0;
                if (!NT_SUCCESS(Status)) Pfn1->u3.e1.Modified = 1;
                MiDecrementReferenceCount(Pfn1, Pages[i]);
            }
            MiReleasePfnLock(OldIrql);

            if (!NT_SUCCESS(Status)) DPRINT1("Mm: mapped page write failed: %lx\n", Status);
        }
    }
}

/* CONTROL ********************************************************************/

VOID
NTAPI
MiWriteModifiedPagesForControlArea(
    _In_ PCONTROL_AREA ControlArea)
{
    IO_STATUS_BLOCK IoStatus;

    if (!ControlArea->FilePointer || ControlArea->u.Flags.Image) return;
    (VOID)MiFlushSectionInternal(NULL, NULL, MI_FIRST_SUBSECTION(ControlArea), NULL, TRUE, &IoStatus);
}

NTSTATUS
NTAPI
MiWriteModifiedPagesNow(
    _In_ BOOLEAN Wait)
{
    LARGE_INTEGER Delay;
    ULONG Tries;

    MiSignalModifiedWriter();
    if (!Wait) return STATUS_SUCCESS;

    Delay.QuadPart = -10 * 1000 * 10;
    for (Tries = 0; (Tries < 500) && (MmModifiedPageListHead.Total > MmModifiedPageMinimum); Tries++)
    {
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }

    return STATUS_SUCCESS;
}

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeModifiedWriter(VOID)
{
    HANDLE ThreadHandle;
    NTSTATUS Status;

    MiMappedPageQueueHead = 0;
    MiMappedPageQueueCount = 0;

    Status = PsCreateSystemThread(&ThreadHandle, THREAD_ALL_ACCESS, NULL, NULL, NULL,
                                  MiMappedPageWriter, NULL);
    if (NT_SUCCESS(Status)) ZwClose(ThreadHandle);

    Status = PsCreateSystemThread(&ThreadHandle, THREAD_ALL_ACCESS, NULL, NULL, NULL,
                                  MiModifiedPageWriter, NULL);
    if (!NT_SUCCESS(Status))
    {
        KeBugCheckEx(MEMORY_MANAGEMENT, 0x61949, (ULONG_PTR)Status, 0, 0);
    }
    ZwClose(ThreadHandle);

    MiModifiedWriterActive = TRUE;
}

/* EOF */
