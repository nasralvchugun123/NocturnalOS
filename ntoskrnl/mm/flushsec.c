/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Writing mapped file pages back and purging them
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* GLOBALS *******************************************************************/

#define MI_FLUSH_CLUSTER                    MI_MAXIMUM_WRITE_CLUSTER

typedef struct _MI_WRITE_CLUSTER
{
    MDL Mdl;
    PFN_NUMBER Page[MI_FLUSH_CLUSTER];
} MI_WRITE_CLUSTER, *PMI_WRITE_CLUSTER;

/* CLUSTER WRITES ************************************************************/

//
// Write Count pages to File at Offset; the pages are referenced and marked
// write in progress by the caller
//
NTSTATUS
NTAPI
MiWritePageRun(
    _In_ PFILE_OBJECT File,
    _In_ PLARGE_INTEGER Offset,
    _In_reads_(Count) PPFN_NUMBER Pages,
    _In_ ULONG Count,
    _In_ ULONG ByteCount,
    _Out_ PIO_STATUS_BLOCK IoStatus)
{
    MI_WRITE_CLUSTER Cluster;
    KEVENT Event;
    NTSTATUS Status;
    ULONG i;

    ASSERT(Count && (Count <= MI_FLUSH_CLUSTER));
    ASSERT(ByteCount && (ByteCount <= (Count << PAGE_SHIFT)));

    MmInitializeMdl(&Cluster.Mdl, NULL, ByteCount);
    Cluster.Mdl.MdlFlags |= MDL_PAGES_LOCKED;
    for (i = 0; i < Count; i++) Cluster.Page[i] = Pages[i];

    KeInitializeEvent(&Event, NotificationEvent, FALSE);

    Status = IoSynchronousPageWrite(File, &Cluster.Mdl, Offset, &Event, IoStatus);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, WrPageOut, KernelMode, FALSE, NULL);
        Status = IoStatus->Status;
    }

    if (Cluster.Mdl.MdlFlags & MDL_MAPPED_TO_SYSTEM_VA)
    {
        MmUnmapLockedPages(Cluster.Mdl.MappedSystemVa, &Cluster.Mdl);
    }

    InterlockedIncrement((PLONG)&MmMappedWriteIoCount);
    InterlockedExchangeAdd((PLONG)&MmMappedPagesWriteCount, (LONG)Count);
    return Status;
}

//
// Take a resident, modified page under a prototype PTE for writing. PFN lock
// held. Returns the frame, or 0 if the page needs no write.
//
static
PFN_NUMBER
MiClaimDirtyProtoPage(
    _In_ PMMPTE ProtoPte)
{
    MMPTE TempPte = *ProtoPte;
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;

    if (MI_IS_PTE_VALID(TempPte))
    {
        PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&TempPte);
    }
    else if (MI_IS_PTE_TRANSITION(TempPte))
    {
        PageFrameIndex = MI_GET_PAGE_FRAME_FROM_TRANSITION_PTE(&TempPte);
    }
    else
    {
        return 0;
    }

    Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
    if (!Pfn1->u3.e1.Modified || Pfn1->u3.e1.WriteInProgress || Pfn1->u3.e1.ReadInProgress) return 0;

    if (Pfn1->u3.e2.ReferenceCount == 0)
    {
        //
        // Parked on the modified list
        //
        MiUnlinkPageFromList(Pfn1);
        Pfn1->u3.e1.PageLocation = TransitionPage;
    }

    Pfn1->u3.e2.ReferenceCount++;
    Pfn1->u3.e1.WriteInProgress = 1;
    Pfn1->u3.e1.Modified = 0;
    return PageFrameIndex;
}

static
VOID
MiReleaseWrittenPages(
    _In_reads_(Count) PPFN_NUMBER Pages,
    _In_ ULONG Count,
    _In_ BOOLEAN Failed)
{
    PMMPFN Pfn1;
    KIRQL OldIrql;
    ULONG i;

    OldIrql = MiAcquirePfnLock();
    for (i = 0; i < Count; i++)
    {
        Pfn1 = MI_PFN_ELEMENT(Pages[i]);
        Pfn1->u3.e1.WriteInProgress = 0;
        if (Failed) Pfn1->u3.e1.Modified = 1;
        MiDecrementReferenceCount(Pfn1, Pages[i]);
    }
    MiReleasePfnLock(OldIrql);
}

//
// Write every dirty page of [FirstPte, LastPte] inside one subsection
//
static
NTSTATUS
MiFlushSubsectionRange(
    _In_ PSUBSECTION Subsection,
    _In_ PMMPTE FirstPte,
    _In_ PMMPTE LastPte,
    _Inout_ PIO_STATUS_BLOCK IoStatus)
{
    PFILE_OBJECT File = Subsection->ControlArea->FilePointer;
    PFN_NUMBER Pages[MI_FLUSH_CLUSTER];
    PMMPTE ProtoPte, ClusterStart;
    LARGE_INTEGER Offset;
    ULONG64 DataEnd;
    ULONG Count, ByteCount;
    IO_STATUS_BLOCK WriteStatus;
    NTSTATUS Status, Result = STATUS_SUCCESS;
    PFN_NUMBER PageFrameIndex;
    KIRQL OldIrql;

    DataEnd = ((ULONG64)Subsection->StartingSector << 9) +
              ((ULONG64)Subsection->NumberOfFullSectors << 9) +
              Subsection->u.SubsectionFlags.SectorEndOffset;

    ProtoPte = FirstPte;
    while (ProtoPte <= LastPte)
    {
        OldIrql = MiAcquirePfnLock();

        //
        // Skip clean pages, then gather a run of dirty ones
        //
        while ((ProtoPte <= LastPte) && !(PageFrameIndex = MiClaimDirtyProtoPage(ProtoPte))) ProtoPte++;

        if (ProtoPte > LastPte)
        {
            MiReleasePfnLock(OldIrql);
            break;
        }

        ClusterStart = ProtoPte;
        Pages[0] = PageFrameIndex;
        Count = 1;
        ProtoPte++;

        while ((Count < MI_FLUSH_CLUSTER) && (ProtoPte <= LastPte) &&
               (PageFrameIndex = MiClaimDirtyProtoPage(ProtoPte)))
        {
            Pages[Count++] = PageFrameIndex;
            ProtoPte++;
        }

        MiReleasePfnLock(OldIrql);

        Offset.QuadPart = (LONGLONG)MiStartingOffset(Subsection, ClusterStart);
        if ((ULONG64)Offset.QuadPart >= DataEnd)
        {
            //
            // Entirely past the end of the file: nothing to write
            //
            MiReleaseWrittenPages(Pages, Count, FALSE);
            continue;
        }

        ByteCount = (ULONG)min((ULONG64)Count << PAGE_SHIFT, ALIGN_UP_BY(DataEnd - Offset.QuadPart, 512));

        Status = MiWritePageRun(File, &Offset, Pages, Count, ByteCount, &WriteStatus);
        MiReleaseWrittenPages(Pages, Count, !NT_SUCCESS(Status));

        if (!NT_SUCCESS(Status))
        {
            Result = Status;
            *IoStatus = WriteStatus;
        }
        else
        {
            IoStatus->Information += ByteCount;
        }
    }

    return Result;
}

NTSTATUS
NTAPI
MiFlushSectionInternal(
    _In_ PMMPTE StartingPte,
    _In_ PMMPTE FinalPte,
    _In_ PSUBSECTION FirstSubsection,
    _In_ PSUBSECTION LastSubsection,
    _In_ BOOLEAN Synchronize,
    _Out_ PIO_STATUS_BLOCK IoStatus)
{
    PSUBSECTION Subsection;
    PMMPTE First, Last;
    NTSTATUS Status, Result = STATUS_SUCCESS;

    UNREFERENCED_PARAMETER(Synchronize);

    IoStatus->Status = STATUS_SUCCESS;
    IoStatus->Information = 0;

    if (!FirstSubsection->ControlArea->FilePointer || FirstSubsection->ControlArea->u.Flags.Image)
    {
        return STATUS_SUCCESS;
    }

    for (Subsection = FirstSubsection; Subsection; Subsection = Subsection->NextSubsection)
    {
        First = Subsection->SubsectionBase;
        Last = First + Subsection->PtesInSubsection - 1;

        if ((Subsection == FirstSubsection) && StartingPte) First = StartingPte;
        if ((Subsection == LastSubsection) && FinalPte) Last = FinalPte;

        if (First <= Last)
        {
            Status = MiFlushSubsectionRange(Subsection, First, Last, IoStatus);
            if (!NT_SUCCESS(Status)) Result = Status;
        }

        if (Subsection == LastSubsection) break;
    }

    if (!NT_SUCCESS(Result)) IoStatus->Status = Result;
    return Result;
}

/* SECTION OBJECT POINTER INTERFACES *****************************************/

//
// Keep a data control area alive across a long operation
//
static
PCONTROL_AREA
MiReferenceDataControlArea(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer)
{
    PCONTROL_AREA ControlArea;
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();
    ControlArea = (PCONTROL_AREA)SectionObjectPointer->DataSectionObject;
    if (!ControlArea || ControlArea->u.Flags.BeingCreated || ControlArea->u.Flags.BeingDeleted ||
        !ControlArea->Segment)
    {
        MiReleasePfnLock(OldIrql);
        return NULL;
    }

    ControlArea->NumberOfMappedViews++;
    MiReleasePfnLock(OldIrql);
    return ControlArea;
}

static
VOID
MiDereferenceDataControlArea(
    _In_ PCONTROL_AREA ControlArea)
{
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();
    ControlArea->NumberOfMappedViews--;
    MiCheckControlArea(ControlArea, OldIrql);
}

NTSTATUS
NTAPI
MmFlushSection(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_opt_ PLARGE_INTEGER Offset,
    _In_ SIZE_T RegionSize,
    _Out_ PIO_STATUS_BLOCK IoStatus,
    _In_ ULONG AcquireFile)
{
    PCONTROL_AREA ControlArea;
    PSUBSECTION Subsection;
    PMMPTE ProtoPte, LastPte;
    ULONG64 Page, EndPage;
    IO_STATUS_BLOCK PartStatus;
    NTSTATUS Status, Result = STATUS_SUCCESS;

    UNREFERENCED_PARAMETER(AcquireFile);

    IoStatus->Status = STATUS_SUCCESS;
    IoStatus->Information = 0;

    ControlArea = MiReferenceDataControlArea(SectionObjectPointer);
    if (!ControlArea) return STATUS_SUCCESS;

    if (!Offset)
    {
        Result = MiFlushSectionInternal(NULL, NULL, MI_FIRST_SUBSECTION(ControlArea), NULL, TRUE, IoStatus);
        MiDereferenceDataControlArea(ControlArea);
        return Result;
    }

    Page = (ULONG64)Offset->QuadPart >> PAGE_SHIFT;
    EndPage = ((ULONG64)Offset->QuadPart + max(RegionSize, 1) - 1) >> PAGE_SHIFT;

    while (Page <= EndPage)
    {
        ProtoPte = MiGetProtoPteForOffset(ControlArea, Page, &Subsection);
        if (!ProtoPte || !Subsection) break;

        LastPte = Subsection->SubsectionBase + Subsection->PtesInSubsection - 1;
        if ((ULONG64)(LastPte - ProtoPte) > EndPage - Page) LastPte = ProtoPte + (EndPage - Page);

        Status = MiFlushSectionInternal(ProtoPte, LastPte, Subsection, Subsection, TRUE, &PartStatus);
        IoStatus->Information += PartStatus.Information;
        if (!NT_SUCCESS(Status)) Result = Status;

        Page += (ULONG64)(LastPte - ProtoPte) + 1;
    }

    MiDereferenceDataControlArea(ControlArea);
    IoStatus->Status = Result;
    return Result;
}

BOOLEAN
NTAPI
MmPurgeSection(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_opt_ PLARGE_INTEGER Offset,
    _In_ SIZE_T RegionSize,
    _In_ ULONG IgnoreCacheViews)
{
    PCONTROL_AREA ControlArea;
    PSUBSECTION Subsection;
    PMMPTE ProtoPte;
    MMPTE TempPte;
    ULONG64 Page, EndPage, Total;
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;
    BOOLEAN Result = TRUE;
    KIRQL OldIrql;

    ControlArea = MiReferenceDataControlArea(SectionObjectPointer);
    if (!ControlArea) return TRUE;

    //
    // Pages mapped by processes cannot be thrown away (our reference counts
    // as one view)
    //
    if ((ControlArea->NumberOfMappedViews - 1) > ControlArea->NumberOfSystemCacheViews)
    {
        MiDereferenceDataControlArea(ControlArea);
        return FALSE;
    }

    if (!IgnoreCacheViews && ControlArea->NumberOfSystemCacheViews)
    {
        //
        // Cached views keep their own pages; only unmapped ones are purged
        //
    }

    Total = 0;
    for (Subsection = MI_FIRST_SUBSECTION(ControlArea); Subsection; Subsection = Subsection->NextSubsection)
    {
        Total += Subsection->PtesInSubsection;
    }

    Page = Offset ? ((ULONG64)Offset->QuadPart >> PAGE_SHIFT) : 0;
    EndPage = (Offset && RegionSize) ? (((ULONG64)Offset->QuadPart + RegionSize - 1) >> PAGE_SHIFT) : Total - 1;

    for (; Page <= EndPage; Page++)
    {
        ProtoPte = MiGetProtoPteForOffset(ControlArea, Page, &Subsection);
        if (!ProtoPte) break;

        OldIrql = MiAcquirePfnLock();
        TempPte = *ProtoPte;

        if (MI_IS_PTE_VALID(TempPte))
        {
            Result = FALSE;
        }
        else if (MI_IS_PTE_TRANSITION(TempPte))
        {
            PageFrameIndex = MI_GET_PAGE_FRAME_FROM_TRANSITION_PTE(&TempPte);
            Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

            if (Pfn1->u3.e2.ReferenceCount)
            {
                Result = FALSE;
            }
            else
            {
                MiUnlinkPageFromList(Pfn1);
                Pfn1->u3.e1.Modified = 0;
                MiRestoreTransitionPte(Pfn1);
                Pfn1->OriginalPte.u.Long = 0;
                MiInsertPageInFreeList(PageFrameIndex);
            }
        }

        MiReleasePfnLock(OldIrql);
    }

    MiDereferenceDataControlArea(ControlArea);
    return Result;
}

/* FILE SYSTEM INTERFACES ****************************************************/

BOOLEAN
NTAPI
MmFlushImageSection(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_ MMFLUSH_TYPE FlushType)
{
    PCONTROL_AREA ControlArea;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(FlushType);

    OldIrql = MiAcquirePfnLock();
    ControlArea = (PCONTROL_AREA)SectionObjectPointer->ImageSectionObject;
    if (!ControlArea || ControlArea->u.Flags.BeingDeleted)
    {
        MiReleasePfnLock(OldIrql);
        return TRUE;
    }

    if (ControlArea->u.Flags.BeingCreated || ControlArea->NumberOfMappedViews ||
        ControlArea->NumberOfSectionReferences)
    {
        MiReleasePfnLock(OldIrql);
        return FALSE;
    }
    MiReleasePfnLock(OldIrql);

    //
    // Unused cached image: drop it so the file can change
    //
    MiCleanSection(ControlArea, TRUE);
    return TRUE;
}

BOOLEAN
NTAPI
MmCanFileBeTruncated(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_opt_ PLARGE_INTEGER NewFileSize)
{
    PCONTROL_AREA ControlArea;
    BOOLEAN Result = TRUE;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(NewFileSize);

    if (!MmFlushImageSection(SectionObjectPointer, MmFlushForWrite)) return FALSE;

    OldIrql = MiAcquirePfnLock();
    ControlArea = (PCONTROL_AREA)SectionObjectPointer->DataSectionObject;
    if (ControlArea && !ControlArea->u.Flags.BeingDeleted &&
        (ControlArea->NumberOfMappedViews > ControlArea->NumberOfSystemCacheViews))
    {
        Result = FALSE;
    }
    MiReleasePfnLock(OldIrql);

    return Result;
}

BOOLEAN
NTAPI
MmForceSectionClosed(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_ BOOLEAN DelayClose)
{
    PCONTROL_AREA ControlArea;
    KIRQL OldIrql;
    BOOLEAN Result = TRUE;

    UNREFERENCED_PARAMETER(DelayClose);

    if (!MmFlushImageSection(SectionObjectPointer, MmFlushForDelete)) Result = FALSE;

    OldIrql = MiAcquirePfnLock();
    ControlArea = (PCONTROL_AREA)SectionObjectPointer->DataSectionObject;
    if (ControlArea && !ControlArea->u.Flags.BeingDeleted && !ControlArea->u.Flags.BeingCreated)
    {
        if (ControlArea->NumberOfMappedViews || ControlArea->NumberOfSectionReferences)
        {
            MiReleasePfnLock(OldIrql);
            return FALSE;
        }
        MiReleasePfnLock(OldIrql);
        MiCleanSection(ControlArea, FALSE);
        return Result;
    }
    MiReleasePfnLock(OldIrql);

    return Result;
}

BOOLEAN
NTAPI
MmDoesFileHaveUserWritableReferences(
    _In_ PSECTION_OBJECT_POINTERS SectionPointer)
{
    PCONTROL_AREA ControlArea;
    BOOLEAN Result = FALSE;
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();
    ControlArea = (PCONTROL_AREA)SectionPointer->DataSectionObject;
    if (ControlArea && ControlArea->WritableUserReferences) Result = TRUE;
    MiReleasePfnLock(OldIrql);

    return Result;
}

BOOLEAN
NTAPI
MmDisableModifiedWriteOfSection(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer)
{
    PCONTROL_AREA ControlArea;
    BOOLEAN Result = FALSE;
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();
    ControlArea = (PCONTROL_AREA)SectionObjectPointer->DataSectionObject;
    if (ControlArea && !ControlArea->u.Flags.BeingDeleted)
    {
        ControlArea->u.Flags.NoModifiedWriting = 1;
        Result = TRUE;
    }
    MiReleasePfnLock(OldIrql);

    return Result;
}

/* SYSTEM SERVICE ************************************************************/

NTSTATUS
NTAPI
NtFlushVirtualMemory(
    _In_ HANDLE ProcessHandle,
    _Inout_ PVOID *BaseAddress,
    _Inout_ PSIZE_T RegionSize,
    _Out_ PIO_STATUS_BLOCK IoStatus)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    PETHREAD Thread = PsGetCurrentThread();
    PEPROCESS Process;
    PVOID Base;
    SIZE_T Size;
    ULONG_PTR Va, End;
    PMMVAD Vad;
    PCONTROL_AREA ControlArea = NULL;
    PMMPTE PointerPte, FirstProto = NULL, LastProto = NULL;
    PSUBSECTION Subsection = NULL;
    MMPTE TempPte;
    PMMPFN Pfn1;
    IO_STATUS_BLOCK LocalStatus = {0};
    KAPC_STATE ApcState;
    KIRQL OldIrql;
    NTSTATUS Status;

    _SEH2_TRY
    {
        if (PreviousMode != KernelMode)
        {
            ProbeForWritePointer(BaseAddress);
            ProbeForWriteSize_t(RegionSize);
            ProbeForWriteIoStatusBlock(IoStatus);
        }
        Base = *BaseAddress;
        Size = *RegionSize;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    if ((ULONG_PTR)Base > (ULONG_PTR)MI_HIGHEST_VAD_ADDRESS) return STATUS_INVALID_PARAMETER_2;

    Status = ObReferenceObjectByHandle(ProcessHandle,
                                       PROCESS_VM_OPERATION,
                                       PsProcessType,
                                       PreviousMode,
                                       (PVOID *)&Process,
                                       NULL);
    if (!NT_SUCCESS(Status)) return Status;

    KeStackAttachProcess(&Process->Pcb, &ApcState);
    MiLockProcessAddressSpace(Process);

    Vad = MiLocateVad(Process, Base);
    if (!Vad || Vad->u.VadFlags.PrivateMemory || !Vad->ControlArea)
    {
        Status = STATUS_NOT_MAPPED_VIEW;
        goto Exit;
    }

    Va = (ULONG_PTR)PAGE_ALIGN(Base);
    End = Size ? min(((ULONG_PTR)Base + Size - 1) | (PAGE_SIZE - 1), (ULONG_PTR)MI_VAD_END_VA(Vad))
               : (ULONG_PTR)MI_VAD_END_VA(Vad);
    ControlArea = Vad->ControlArea;

    //
    // Fold the hardware dirty bits of this view into the pages
    //
    MiLockProcessWorkingSet(Process, Thread);
    for (; Va <= End; Va += PAGE_SIZE)
    {
        if (!MiIsPdeForAddressValid((PVOID)Va)) continue;
        PointerPte = MiGetPteAddress((PVOID)Va);
        TempPte = *PointerPte;
        if (!MI_IS_PTE_VALID(TempPte) || !(TempPte.u.Long & MM_PTE_DIRTY_MASK)) continue;

        Pfn1 = MiGetPfnEntry(MI_GET_PAGE_FRAME_FROM_PTE(&TempPte));
        if (!Pfn1 || !Pfn1->u3.e1.PrototypePte) continue;

        OldIrql = MiAcquirePfnLock();
        InterlockedAnd64((volatile LONG64 *)&PointerPte->u.Long, ~(LONG64)MM_PTE_DIRTY_MASK);
        Pfn1->u3.e1.Modified = 1;
        MiReleasePfnLock(OldIrql);
        MiFlushTbEntry((PVOID)Va);
    }
    MiUnlockProcessWorkingSet(Process, Thread);

    FirstProto = MiGetProtoPteAddress(Vad, (ULONG_PTR)PAGE_ALIGN(Base) >> PAGE_SHIFT);
    LastProto = MiGetProtoPteAddress(Vad, End >> PAGE_SHIFT);
    if (FirstProto) Subsection = MiGetSubsectionForProto(ControlArea, FirstProto);

    Status = STATUS_SUCCESS;

Exit:
    MiUnlockProcessAddressSpace(Process);
    KeUnstackDetachProcess(&ApcState);

    if (NT_SUCCESS(Status) && Subsection && FirstProto && LastProto)
    {
        Status = MiFlushSectionInternal(FirstProto, LastProto, Subsection,
                                        MiGetSubsectionForProto(ControlArea, LastProto),
                                        TRUE, &LocalStatus);
    }

    ObDereferenceObject(Process);

    _SEH2_TRY
    {
        *BaseAddress = PAGE_ALIGN(Base);
        *RegionSize = Size;
        *IoStatus = LocalStatus;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
    }
    _SEH2_END;

    return Status;
}

/* EOF */
