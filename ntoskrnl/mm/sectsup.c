/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Control areas, segments and their lifetime
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * A control area lives as long as sections or views reference it. A file
 * backed one with pages still in memory then moves to the unused segment
 * list, so that reopening the file finds its cached pages; the dereference
 * segment thread deletes the oldest ones when there are too many or memory
 * is short. Reference counts, flags and the section object pointers of the
 * file are protected by the PFN lock.
 */

/* GLOBALS *******************************************************************/

#define MI_CA_ON_UNUSED_LIST(Ca)            ((Ca)->u.Flags.filler0)
#define MI_SEGMENT_DELETE_BATCH             64
#define MI_UNUSED_TRIM_PER_PASS             32

POBJECT_TYPE MmSectionObjectType;

static GENERIC_MAPPING MiSectionMapping =
{
    STANDARD_RIGHTS_READ | SECTION_MAP_READ | SECTION_QUERY,
    STANDARD_RIGHTS_WRITE | SECTION_MAP_WRITE,
    STANDARD_RIGHTS_EXECUTE | SECTION_MAP_EXECUTE,
    SECTION_ALL_ACCESS
};

/* PROTOTYPE PTE LOOKUP ******************************************************/

PSUBSECTION
NTAPI
MiGetSubsectionForProto(
    _In_ PCONTROL_AREA ControlArea,
    _In_ PMMPTE ProtoPte)
{
    PSUBSECTION Subsection;

    for (Subsection = MI_FIRST_SUBSECTION(ControlArea); Subsection; Subsection = Subsection->NextSubsection)
    {
        if ((ProtoPte >= Subsection->SubsectionBase) &&
            (ProtoPte < Subsection->SubsectionBase + Subsection->PtesInSubsection))
        {
            return Subsection;
        }
    }

    return NULL;
}

PMMPTE
NTAPI
MiGetProtoPteForOffset(
    _In_ PCONTROL_AREA ControlArea,
    _In_ ULONG64 PageOffset,
    _Out_opt_ PSUBSECTION *SubsectionOut)
{
    PSEGMENT Segment = ControlArea->Segment;
    PSUBSECTION Subsection;
    PMMPTE ProtoPte;

    if (SubsectionOut) *SubsectionOut = NULL;

    if (ControlArea->u.Flags.Image || !ControlArea->FilePointer)
    {
        //
        // One contiguous array for images and paging file sections
        //
        if (PageOffset >= Segment->TotalNumberOfPtes) return NULL;
        ProtoPte = &Segment->PrototypePte[PageOffset];
        if (SubsectionOut) *SubsectionOut = MiGetSubsectionForProto(ControlArea, ProtoPte);
        return ProtoPte;
    }

    for (Subsection = MI_FIRST_SUBSECTION(ControlArea); Subsection; Subsection = Subsection->NextSubsection)
    {
        if (PageOffset < Subsection->PtesInSubsection)
        {
            if (SubsectionOut) *SubsectionOut = Subsection;
            return Subsection->SubsectionBase + PageOffset;
        }
        PageOffset -= Subsection->PtesInSubsection;
    }

    return NULL;
}

ULONG64
NTAPI
MiStartingOffset(
    _In_ PSUBSECTION Subsection,
    _In_ PMMPTE PteAddress)
{
    return ((ULONG64)Subsection->StartingSector << 9) +
           ((ULONG64)(PteAddress - Subsection->SubsectionBase) << PAGE_SHIFT);
}

/* SEGMENT PAGES *************************************************************/

//
// Take every frame away from a run of prototype PTEs. Frames with I/O in
// flight are waited for.
//
static
VOID
MiPurgePrototypePtes(
    _In_ PMMPTE FirstPte,
    _In_ ULONG Count)
{
    PMMPTE ProtoPte;
    MMPTE TempPte;
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1, PtePfn;
    LARGE_INTEGER Delay;
    KIRQL OldIrql;
    ULONG i, Batch;

    i = 0;
    while (i < Count)
    {
        OldIrql = MiAcquirePfnLock();

        for (Batch = 0; (Batch < MI_SEGMENT_DELETE_BATCH) && (i < Count); Batch++, i++)
        {
            ProtoPte = &FirstPte[i];
            TempPte = *ProtoPte;

            if (MI_IS_PTE_VALID(TempPte))
            {
                KeBugCheckEx(MEMORY_MANAGEMENT,
                             MI_BUGCHECK_CONTROL_AREA_CORRUPT,
                             (ULONG_PTR)ProtoPte,
                             TempPte.u.Long,
                             1);
            }

            if (MI_IS_PTE_TRANSITION(TempPte))
            {
                PageFrameIndex = MI_GET_PAGE_FRAME_FROM_TRANSITION_PTE(&TempPte);
                Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

                if (Pfn1->u3.e2.ReferenceCount)
                {
                    //
                    // Being read or written: come back for it
                    //
                    MiReleasePfnLock(OldIrql);
                    Delay.QuadPart = -10 * 1000;
                    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
                    OldIrql = MiAcquirePfnLock();
                    Batch--;
                    i--;
                    continue;
                }

                MiUnlinkPageFromList(Pfn1);

                PtePfn = MiGetPfnEntry(Pfn1->u4.PteFrame);
                if (PtePfn) MiDecrementShareCount(PtePfn, Pfn1->u4.PteFrame);

                MiReleasePageFileSpace(Pfn1->OriginalPte);
                MI_SET_PFN_DELETED(Pfn1);
                Pfn1->u3.e1.Modified = 0;
                MiInsertPageInFreeList(PageFrameIndex);
            }
            else if (MI_IS_PTE_IN_PAGEFILE(TempPte))
            {
                MiReleasePageFileSpace(TempPte);
            }

            ProtoPte->u.Long = 0;
        }

        MiReleasePfnLock(OldIrql);
    }
}

VOID
NTAPI
MiDeleteSegmentPages(
    _In_ PSEGMENT Segment)
{
    PCONTROL_AREA ControlArea = Segment->ControlArea;
    PSUBSECTION Subsection;

    if (ControlArea->u.Flags.Image || !ControlArea->FilePointer)
    {
        MiPurgePrototypePtes(Segment->PrototypePte, Segment->TotalNumberOfPtes);
        return;
    }

    for (Subsection = MI_FIRST_SUBSECTION(ControlArea); Subsection; Subsection = Subsection->NextSubsection)
    {
        MiPurgePrototypePtes(Subsection->SubsectionBase, Subsection->PtesInSubsection);
    }
}

static
BOOLEAN
MiPtesHaveResidentPages(
    _In_ PMMPTE FirstPte,
    _In_ ULONG Count)
{
    ULONG i;

    for (i = 0; i < Count; i++)
    {
        if (MI_IS_PTE_VALID(FirstPte[i]) || MI_IS_PTE_TRANSITION(FirstPte[i])) return TRUE;
    }

    return FALSE;
}

//
// PFN lock held
//
static
BOOLEAN
MiSegmentHasResidentPages(
    _In_ PCONTROL_AREA ControlArea)
{
    PSEGMENT Segment = ControlArea->Segment;
    PSUBSECTION Subsection;

    if (!Segment) return FALSE;

    if (ControlArea->u.Flags.Image || !ControlArea->FilePointer)
    {
        return MiPtesHaveResidentPages(Segment->PrototypePte, Segment->TotalNumberOfPtes);
    }

    for (Subsection = MI_FIRST_SUBSECTION(ControlArea); Subsection; Subsection = Subsection->NextSubsection)
    {
        if (MiPtesHaveResidentPages(Subsection->SubsectionBase, Subsection->PtesInSubsection)) return TRUE;
    }

    return FALSE;
}

/* SEGMENT DELETION **********************************************************/

VOID
NTAPI
MiSegmentDelete(
    _In_ PSEGMENT Segment)
{
    PCONTROL_AREA ControlArea = Segment->ControlArea;
    PSUBSECTION Subsection, Next;
    PFILE_OBJECT FileObject = ControlArea->FilePointer;
    SIZE_T Committed;

    MiDeleteSegmentPages(Segment);

    //
    // Paging file backed sections hold their commitment until now
    //
    if (!FileObject && Segment->NumberOfCommittedPages)
    {
        Committed = Segment->NumberOfCommittedPages;
        MiReturnCommitment(Committed);
        InterlockedExchangeAddSizeT(&MmSharedCommit, (SIZE_T)(-(SSIZE_T)Committed));
        MiTrackCommit(MmCommitPageFileBacked, -(SSIZE_T)Committed);
    }

    //
    // Extension subsections of data files have their own PTE arrays
    //
    if (FileObject && !ControlArea->u.Flags.Image)
    {
        Subsection = MI_FIRST_SUBSECTION(ControlArea)->NextSubsection;
        while (Subsection)
        {
            Next = Subsection->NextSubsection;
            ExFreePoolWithTag(Subsection->SubsectionBase, TAG_MM_SEGMENT);
            ExFreePoolWithTag(Subsection, TAG_MM_SUBSECTION);
            Subsection = Next;
        }
    }

    if (ControlArea->u.Flags.Image) MiFreeImageFixups(Segment);

    if (Segment->ExtendInfo) ExFreePoolWithTag(Segment->ExtendInfo, TAG_MM_EXTEND);
    ExFreePoolWithTag(Segment, TAG_MM_SEGMENT);
    ExFreePoolWithTag(ControlArea, TAG_MM_CONTROL_AREA);

    if (FileObject) ObDereferenceObject(FileObject);
}

//
// Write back what the file still needs, detach from the file, free it all
//
static
VOID
MiDeleteControlArea(
    _In_ PCONTROL_AREA ControlArea)
{
    PSECTION_OBJECT_POINTERS SectionObjectPointers;
    IO_STATUS_BLOCK IoStatus;
    KIRQL OldIrql;

    ASSERT(ControlArea->u.Flags.BeingDeleted);

    if (ControlArea->FilePointer && !ControlArea->u.Flags.Image &&
        !ControlArea->u.Flags.NoModifiedWriting && ControlArea->Segment)
    {
        (VOID)MiFlushSectionInternal(NULL, NULL, MI_FIRST_SUBSECTION(ControlArea), NULL, TRUE, &IoStatus);
    }

    OldIrql = MiAcquirePfnLock();
    if (ControlArea->FilePointer)
    {
        SectionObjectPointers = ControlArea->FilePointer->SectionObjectPointer;
        if (SectionObjectPointers)
        {
            if (ControlArea->u.Flags.Image)
            {
                if (SectionObjectPointers->ImageSectionObject == ControlArea)
                {
                    SectionObjectPointers->ImageSectionObject = NULL;
                }
            }
            else if (SectionObjectPointers->DataSectionObject == ControlArea)
            {
                SectionObjectPointers->DataSectionObject = NULL;
            }
        }
    }
    MiReleasePfnLock(OldIrql);

    if (ControlArea->WaitingForDeletion)
    {
        KeSetEvent(&ControlArea->WaitingForDeletion->Event, IO_NO_INCREMENT, FALSE);
    }

    if (ControlArea->Segment)
    {
        MiSegmentDelete(ControlArea->Segment);
    }
    else
    {
        if (ControlArea->FilePointer) ObDereferenceObject(ControlArea->FilePointer);
        ExFreePoolWithTag(ControlArea, TAG_MM_CONTROL_AREA);
    }
}

/* UNUSED SEGMENTS ***********************************************************/

VOID
NTAPI
MiInsertUnusedSegment(
    _In_ PCONTROL_AREA ControlArea)
{
    MI_ASSERT_PFN_LOCK_HELD();

    if (MI_CA_ON_UNUSED_LIST(ControlArea)) return;

    InsertTailList(&MmUnusedSegmentList, &ControlArea->DereferenceList);
    MI_CA_ON_UNUSED_LIST(ControlArea) = 1;
    MmUnusedSegmentCount++;

    if (MmUnusedSegmentCount > MmUnusedSegmentTrimLevel)
    {
        KeSetEvent(&MmUnusedSegmentCleanup, IO_NO_INCREMENT, FALSE);
    }
}

VOID
NTAPI
MiRemoveUnusedSegment(
    _In_ PCONTROL_AREA ControlArea)
{
    MI_ASSERT_PFN_LOCK_HELD();

    if (!MI_CA_ON_UNUSED_LIST(ControlArea)) return;

    RemoveEntryList(&ControlArea->DereferenceList);
    MI_CA_ON_UNUSED_LIST(ControlArea) = 0;
    MmUnusedSegmentCount--;
}

static
VOID
MiQueueControlAreaDeletion(
    _In_ PCONTROL_AREA ControlArea)
{
    MI_ASSERT_PFN_LOCK_HELD();

    ControlArea->u.Flags.BeingDeleted = 1;
    InsertTailList(&MmDereferenceSegmentHeader, &ControlArea->DereferenceList);
}

/* REFERENCES ****************************************************************/

VOID
NTAPI
MiCheckControlArea(
    _In_ PCONTROL_AREA ControlArea,
    _In_ KIRQL OldIrql)
{
    BOOLEAN Queue = FALSE;

    MI_ASSERT_PFN_LOCK_HELD();

    if (ControlArea->NumberOfSectionReferences ||
        ControlArea->NumberOfMappedViews ||
        ControlArea->u.Flags.BeingDeleted ||
        ControlArea->u.Flags.BeingCreated)
    {
        MiReleasePfnLock(OldIrql);
        return;
    }

    //
    // Keep the pages of a closed file around as a cache
    //
    if (ControlArea->FilePointer &&
        !ControlArea->u.Flags.DeleteOnClose &&
        !ControlArea->u.Flags.FailAllIo &&
        MiSegmentHasResidentPages(ControlArea))
    {
        MiInsertUnusedSegment(ControlArea);
    }
    else
    {
        MiRemoveUnusedSegment(ControlArea);
        MiQueueControlAreaDeletion(ControlArea);
        Queue = TRUE;
    }

    MiReleasePfnLock(OldIrql);

    if (Queue) KeReleaseSemaphore(&MmDereferenceSegmentSemaphore, IO_NO_INCREMENT, 1, FALSE);
}

VOID
NTAPI
MiDereferenceControlArea(
    _In_ PCONTROL_AREA ControlArea)
{
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();
    ASSERT(ControlArea->NumberOfSectionReferences != 0);
    ControlArea->NumberOfSectionReferences--;
    if (ControlArea->NumberOfUserReferences) ControlArea->NumberOfUserReferences--;
    MiCheckControlArea(ControlArea, OldIrql);
}

BOOLEAN
NTAPI
MiCheckControlAreaStatus(
    _In_ ULONG SectionCheckType,
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointers,
    _In_ BOOLEAN DelayClose,
    _Out_ PCONTROL_AREA *ControlAreaOut,
    _Out_ PKIRQL OldIrql)
{
    PCONTROL_AREA ControlArea;
    KIRQL Irql;

    UNREFERENCED_PARAMETER(DelayClose);

    *ControlAreaOut = NULL;

    Irql = MiAcquirePfnLock();

    ControlArea = (SectionCheckType == 1) ? (PCONTROL_AREA)SectionObjectPointers->ImageSectionObject
                                          : (PCONTROL_AREA)SectionObjectPointers->DataSectionObject;
    if (!ControlArea || ControlArea->u.Flags.BeingDeleted)
    {
        MiReleasePfnLock(Irql);
        return TRUE;
    }

    if (ControlArea->NumberOfMappedViews || ControlArea->NumberOfSectionReferences)
    {
        MiReleasePfnLock(Irql);
        return FALSE;
    }

    //
    // Unreferenced: hand it to the caller with the PFN lock held
    //
    *ControlAreaOut = ControlArea;
    *OldIrql = Irql;
    return TRUE;
}

VOID
NTAPI
MiCleanSection(
    _In_ PCONTROL_AREA ControlArea,
    _In_ BOOLEAN DirtyDataPagesOk)
{
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();

    if (ControlArea->NumberOfMappedViews || ControlArea->NumberOfSectionReferences ||
        ControlArea->u.Flags.BeingDeleted)
    {
        MiReleasePfnLock(OldIrql);
        return;
    }

    if (DirtyDataPagesOk) ControlArea->u.Flags.NoModifiedWriting = 1;

    MiRemoveUnusedSegment(ControlArea);
    ControlArea->u.Flags.BeingDeleted = 1;
    MiReleasePfnLock(OldIrql);

    MiDeleteControlArea(ControlArea);
}

/* DEREFERENCE SEGMENT THREAD ************************************************/

static
VOID
MiTrimUnusedSegments(
    _In_ BOOLEAN All)
{
    PCONTROL_AREA ControlArea;
    PLIST_ENTRY Entry;
    ULONG Trimmed = 0;
    KIRQL OldIrql;

    for (;;)
    {
        OldIrql = MiAcquirePfnLock();

        if (IsListEmpty(&MmUnusedSegmentList) ||
            (!All &&
             (MmUnusedSegmentCount <= MmUnusedSegmentTrimLevel) &&
             (MmAvailablePages >= MmPlentyFreePages)) ||
            (!All && (Trimmed >= MI_UNUSED_TRIM_PER_PASS)))
        {
            MiReleasePfnLock(OldIrql);
            return;
        }

        Entry = MmUnusedSegmentList.Flink;
        ControlArea = CONTAINING_RECORD(Entry, CONTROL_AREA, DereferenceList);
        MiRemoveUnusedSegment(ControlArea);
        ControlArea->u.Flags.BeingDeleted = 1;

        MiReleasePfnLock(OldIrql);

        MiDeleteControlArea(ControlArea);
        Trimmed++;
    }
}

VOID
NTAPI
MiDereferenceSegmentThread(
    _In_ PVOID StartContext)
{
    PVOID WaitObjects[2];
    PCONTROL_AREA ControlArea;
    PLIST_ENTRY Entry;
    LARGE_INTEGER Timeout;
    KIRQL OldIrql;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(StartContext);

    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY + 2);

    WaitObjects[0] = &MmDereferenceSegmentSemaphore;
    WaitObjects[1] = &MmUnusedSegmentCleanup;
    Timeout.QuadPart = -10 * 1000 * 1000 * 5;

    for (;;)
    {
        Status = KeWaitForMultipleObjects(2, WaitObjects, WaitAny, WrVirtualMemory,
                                          KernelMode, FALSE, &Timeout, NULL);

        //
        // Queued deletions first
        //
        for (;;)
        {
            OldIrql = MiAcquirePfnLock();
            if (IsListEmpty(&MmDereferenceSegmentHeader))
            {
                MiReleasePfnLock(OldIrql);
                break;
            }

            Entry = RemoveHeadList(&MmDereferenceSegmentHeader);
            MiReleasePfnLock(OldIrql);

            ControlArea = CONTAINING_RECORD(Entry, CONTROL_AREA, DereferenceList);
            MiDeleteControlArea(ControlArea);
        }

        if (Status == STATUS_WAIT_1) KeClearEvent(&MmUnusedSegmentCleanup);

        MiTrimUnusedSegments(FALSE);
    }
}

/* SECTION OBJECT ************************************************************/

VOID
NTAPI
MiSectionDelete(
    _In_ PVOID Object)
{
    PSECTION Section = (PSECTION)Object;

    if (!Section->Segment) return;

    if (Section->u.Flags.Based)
    {
        KeAcquireGuardedMutex(&MmSectionBasedMutex);
        KeReleaseGuardedMutex(&MmSectionBasedMutex);
    }

    MiDereferenceControlArea(Section->Segment->ControlArea);
}

static
VOID
NTAPI
MiSectionClose(
    _In_opt_ PEPROCESS Process,
    _In_ PVOID Object,
    _In_ ACCESS_MASK GrantedAccess,
    _In_ ULONG_PTR ProcessHandleCount,
    _In_ ULONG_PTR SystemHandleCount)
{
    UNREFERENCED_PARAMETER(Process);
    UNREFERENCED_PARAMETER(Object);
    UNREFERENCED_PARAMETER(GrantedAccess);
    UNREFERENCED_PARAMETER(ProcessHandleCount);
    UNREFERENCED_PARAMETER(SystemHandleCount);
}

//
// \Device\PhysicalMemory: views of it map frames directly
//
CODE_SEG("INIT")
static
NTSTATUS
MiCreatePhysicalMemorySection(VOID)
{
    PCONTROL_AREA ControlArea;
    PSEGMENT Segment;
    PSECTION Section;
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Device\\PhysicalMemory");
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE Handle;
    NTSTATUS Status;

    ControlArea = ExAllocatePoolZero(NonPagedPool, sizeof(MI_CONTROL_AREA_HEADER), TAG_MM_CONTROL_AREA);
    Segment = ExAllocatePoolZero(PagedPool, sizeof(SEGMENT), TAG_MM_SEGMENT);
    if (!ControlArea || !Segment) return STATUS_INSUFFICIENT_RESOURCES;

    ControlArea->Segment = Segment;
    ControlArea->NumberOfSectionReferences = 1;
    ControlArea->u.Flags.PhysicalMemory = 1;
    Segment->ControlArea = ControlArea;
    Segment->SizeOfSegment = (ULONG64)(MmHighestPhysicalPage + 1) << PAGE_SHIFT;
    Segment->PrototypePte = NULL;
    MiPhysicalMemoryControlArea = ControlArea;

    InitializeObjectAttributes(&ObjectAttributes, &Name, OBJ_PERMANENT | OBJ_KERNEL_EXCLUSIVE, NULL, NULL);

    Status = ObCreateObject(KernelMode, MmSectionObjectType, &ObjectAttributes, KernelMode,
                            NULL, sizeof(SECTION), sizeof(SECTION), 0, (PVOID *)&Section);
    if (!NT_SUCCESS(Status)) return Status;

    RtlZeroMemory(Section, sizeof(SECTION));
    Section->Segment = Segment;
    Section->SizeOfSection.QuadPart = Segment->SizeOfSegment;
    Section->u.Flags.PhysicalMemory = 1;
    Section->InitialPageProtection = PAGE_EXECUTE_READWRITE;

    Status = ObInsertObject(Section, NULL, SECTION_MAP_READ, 0, NULL, &Handle);
    if (!NT_SUCCESS(Status)) return Status;

    ObCloseHandle(Handle, KernelMode);
    MiPhysicalMemorySection = Section;
    return STATUS_SUCCESS;
}

/* INITIALIZATION ************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeSectionSupport(VOID)
{
    //
    // Keep about one unused segment per 64 KB of RAM above a floor
    //
    MmUnusedSegmentTrimLevel = (ULONG)max(1000, MmNumberOfPhysicalPages / 16);
    MmUnusedSegmentCount = 0;
}

CODE_SEG("INIT")
BOOLEAN
NTAPI
MmInitSectionImplementation(VOID)
{
    OBJECT_TYPE_INITIALIZER ObjectTypeInitializer;
    UNICODE_STRING Name;
    NTSTATUS Status;

    RtlZeroMemory(&ObjectTypeInitializer, sizeof(ObjectTypeInitializer));
    RtlInitUnicodeString(&Name, L"Section");
    ObjectTypeInitializer.Length = sizeof(ObjectTypeInitializer);
    ObjectTypeInitializer.DefaultPagedPoolCharge = sizeof(SECTION);
    ObjectTypeInitializer.PoolType = PagedPool;
    ObjectTypeInitializer.UseDefaultObject = TRUE;
    ObjectTypeInitializer.GenericMapping = MiSectionMapping;
    ObjectTypeInitializer.DeleteProcedure = MiSectionDelete;
    ObjectTypeInitializer.CloseProcedure = MiSectionClose;
    ObjectTypeInitializer.ValidAccessMask = SECTION_ALL_ACCESS;
    ObjectTypeInitializer.InvalidAttributes = OBJ_OPENLINK;

    Status = ObCreateObjectType(&Name, &ObjectTypeInitializer, NULL, &MmSectionObjectType);
    if (!NT_SUCCESS(Status)) return FALSE;

    Status = MiCreatePhysicalMemorySection();
    if (!NT_SUCCESS(Status)) DPRINT1("Mm: no \\Device\\PhysicalMemory: %lx\n", Status);

    return TRUE;
}

/* EOF */
