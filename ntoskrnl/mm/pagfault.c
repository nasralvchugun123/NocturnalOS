/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Page fault resolution: demand zero, transition, paging I/O,
 *              prototype PTEs and copy on write
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * All resolvers run with the working set lock of the faulting address space
 * held and return with it held. Hardware PTEs of that address space only
 * change under that lock; prototype PTEs and PFN entries change under the
 * PFN lock.
 *
 * Paging reads put every page they bring in on the standby list and the
 * instruction faults again, which then resolves as a cheap transition fault.
 * The working set lock is dropped for the duration of the read.
 */

/* GLOBALS *******************************************************************/

#define MI_SECTOR_SHIFT                     9

/* HELPERS *******************************************************************/

FORCEINLINE
ULONG
MiGetFaultColor(_In_opt_ PEPROCESS Process)
{
    return Process ? MI_GET_NEXT_PROCESS_COLOR(Process) : MI_GET_NEXT_COLOR();
}

//
// Valid PTE for a mapping made by a fault. The dirty bit is only preset for
// write faults so that clean pages can be discarded without a write.
//
FORCEINLINE
VOID
MiMakeFaultPte(
    _Out_ PMMPTE NewPte,
    _In_ PFN_NUMBER PageFrameIndex,
    _In_ ULONG Protection,
    _In_ BOOLEAN UserPage,
    _In_ BOOLEAN WriteFault)
{
    MI_MAKE_VALID_PTE(NewPte, PageFrameIndex, Protection, UserPage);
    if (WriteFault && (NewPte->u.Long & MM_PTE_WRITE_MASK))
    {
        NewPte->u.Long |= MM_PTE_DIRTY_MASK | MM_PTE_ACCESS_MASK;
    }
    else
    {
        NewPte->u.Long &= ~MM_PTE_DIRTY_MASK;
    }
}

//
// A valid prototype PTE only records the frame; hardware never uses it
//
FORCEINLINE
VOID
MiMakeValidProtoPte(
    _Out_ PMMPTE NewPte,
    _In_ PFN_NUMBER PageFrameIndex)
{
    NewPte->u.Long = ((ULONG64)PageFrameIndex << PAGE_SHIFT) | MM_PTE_VALID_MASK;
}

FORCEINLINE
PFN_NUMBER
MiGetPageTableFrame(_In_ PVOID VirtualAddress)
{
    return MI_GET_PAGE_FRAME_FROM_PTE(MiGetPdeAddress(VirtualAddress));
}

static
VOID
MiAddValidPageToWorkingSet(
    _In_ PMMSUPPORT WsInfo,
    _In_ PMMPTE PointerPte,
    _In_ PMMPFN Pfn1,
    _In_ ULONG Protection)
{
    WSLE_NUMBER Index;

    Index = MiAllocateWsle(WsInfo, PointerPte, Pfn1, MI_WSLE_PROTECTION(Protection));
    if (Index == MI_WSLE_LIST_END)
    {
        KeBugCheckEx(MEMORY_MANAGEMENT,
                     MI_BUGCHECK_WSLE_CORRUPT,
                     (ULONG_PTR)WsInfo,
                     (ULONG_PTR)PointerPte,
                     3);
    }
}

//
// Wait for a read another thread started; returns with the working set lock
// held again
//
static
NTSTATUS
MiWaitForCollidedFault(
    _In_ PMMINPAGE_SUPPORT Support,
    _In_ PMMSUPPORT WsInfo)
{
    PETHREAD Thread = PsGetCurrentThread();
    NTSTATUS Status;

    MiUnlockWorkingSet(Thread, WsInfo);
    Status = MiWaitForInPageComplete(NULL, Support);
    MiFreeInPageSupportBlock(Support);
    MiLockWorkingSet(Thread, WsInfo);

    return NT_SUCCESS(Status) ? STATUS_SUCCESS : Status;
}

/* PROTOTYPE PTE LOOKUP ******************************************************/

PMMPTE
NTAPI
MiGetProtoPteAddress(
    _In_ PMMVAD Vad,
    _In_ ULONG_PTR Vpn)
{
    PMMPTE ProtoPte;
    ULONG64 PageOffset;

    if (!Vad->FirstPrototypePte) return NULL;

    ProtoPte = Vad->FirstPrototypePte + (Vpn - Vad->StartingVpn);
    if (ProtoPte <= Vad->LastContiguousPte) return ProtoPte;

    //
    // The view runs into an extension of the segment
    //
    PageOffset = ((ULONG64)Vad->u2.VadFlags2.FileOffset << (16 - PAGE_SHIFT)) +
                 (Vpn - Vad->StartingVpn);
    return MiGetProtoPteForOffset(Vad->ControlArea, PageOffset, NULL);
}

/* PAGING READS **************************************************************/

//
// Bytes of file data behind a page of a subsection; the rest of the page is
// zero (image section tails, data past the end of the file)
//
static
ULONG
MiGetValidBytesInSubsectionPage(
    _In_ PSUBSECTION Subsection,
    _In_ PMMPTE ProtoPte)
{
    ULONG64 DataBytes, PageStart;

    DataBytes = ((ULONG64)Subsection->NumberOfFullSectors << MI_SECTOR_SHIFT) +
                Subsection->u.SubsectionFlags.SectorEndOffset;
    PageStart = (ULONG64)(ProtoPte - Subsection->SubsectionBase) << PAGE_SHIFT;

    if (PageStart >= DataBytes) return 0;
    if ((DataBytes - PageStart) >= PAGE_SIZE) return PAGE_SIZE;
    return (ULONG)(DataBytes - PageStart);
}

//
// Finish a page just read from a file: zero what the file did not cover and,
// for an image moved to a new base, apply the page's fixups
//
static
VOID
MiFinishFilePage(
    _In_ PFN_NUMBER PageFrameIndex,
    _In_ ULONG ValidBytes,
    _In_opt_ PMI_IMAGE_FIXUPS Fixups,
    _In_ ULONG PageIndex)
{
    PVOID Va;
    KIRQL OldIrql;

    if ((ValidBytes >= PAGE_SIZE) && !Fixups) return;

    Va = MiMapPageInHyperSpace(PsGetCurrentProcess(), PageFrameIndex, &OldIrql);
    if (ValidBytes < PAGE_SIZE) RtlZeroMemory((PUCHAR)Va + ValidBytes, PAGE_SIZE - ValidBytes);
    if (Fixups) MiApplyImageFixups(Fixups, PageIndex, Va);
    MiUnmapPageInHyperSpace(PsGetCurrentProcess(), Va, OldIrql);
}

//
// Read the page behind PointerPte (a hardware PTE in paging file format, or a
// prototype PTE in paging file or subsection format). File reads are
// clustered over the following prototype PTEs of the same subsection.
//
static
NTSTATUS
MiResolveInPageFault(
    _In_ PMMPTE PointerPte,
    _In_ BOOLEAN PrototypePte,
    _In_opt_ PEPROCESS Process,
    _In_opt_ PMMSUPPORT WsInfo)
{
    PETHREAD Thread = PsGetCurrentThread();
    PMMINPAGE_SUPPORT Support;
    PSUBSECTION Subsection = NULL;
    PCONTROL_AREA ControlArea;
    PMI_IMAGE_FIXUPS Fixups;
    PMMPAGING_FILE PagingFile;
    MMPTE TempPte;
    PMMPTE ClusterPte;
    PFN_NUMBER PageFrameIndex;
    PPFN_NUMBER PageArray;
    PMMPFN Pfn1;
    ULONG Count, MaxCount, i, ValidBytes;
    LARGE_INTEGER Offset;
    PFILE_OBJECT File;
    IO_STATUS_BLOCK IoStatus;
    KEVENT Event;
    NTSTATUS Status;
    KIRQL OldIrql;

    Support = MiGetInPageSupportBlock(FALSE);
    if (!Support) return STATUS_NO_MEMORY;

    OldIrql = MiAcquirePfnLock();
    while (MiEnsureAvailablePageOrWait(Process, OldIrql))
    {
        NOTHING;
    }

    //
    // The PTE may have been resolved while we waited for memory
    //
    TempPte = *PointerPte;
    if (MI_IS_PTE_IN_PAGEFILE(TempPte))
    {
        PagingFile = MmPagingFile[MI_GET_PAGEFILE_INDEX(TempPte)];
        if (!PagingFile || !PagingFile->File)
        {
            MiReleasePfnLock(OldIrql);
            MiFreeInPageSupportBlock(Support);
            return STATUS_IN_PAGE_ERROR;
        }

        File = PagingFile->File;
        Offset.QuadPart = (LONGLONG)MI_GET_PAGEFILE_OFFSET(TempPte) << PAGE_SHIFT;
        MaxCount = 1;
    }
    else if (PrototypePte && MI_IS_PTE_PROTOTYPE(TempPte))
    {
        Subsection = (PSUBSECTION)MI_GET_SUBSECTION_ADDRESS(&TempPte);
        ControlArea = Subsection->ControlArea;
        if (ControlArea->u.Flags.FailAllIo || !ControlArea->FilePointer)
        {
            MiReleasePfnLock(OldIrql);
            MiFreeInPageSupportBlock(Support);
            return STATUS_IN_PAGE_ERROR;
        }

        File = ControlArea->FilePointer;
        Offset.QuadPart = (LONGLONG)MiStartingOffset(Subsection, PointerPte);

        //
        // Cluster forward inside the subsection while memory is plentiful
        //
        MaxCount = 1;
        if (MmAvailablePages > MmPlentyFreePages)
        {
            MaxCount = min(MmReadClusterSize + 1, MI_MAXIMUM_READ_CLUSTER);
            MaxCount = (ULONG)min((ULONG_PTR)MaxCount,
                                  (ULONG_PTR)(Subsection->SubsectionBase +
                                              Subsection->PtesInSubsection - PointerPte));
        }
    }
    else
    {
        MiReleasePfnLock(OldIrql);
        MiFreeInPageSupportBlock(Support);
        return STATUS_SUCCESS;
    }

    //
    // Frames go into transition with the read in progress
    //
    PageArray = Support->Page;
    Count = 0;
    for (i = 0; i < MaxCount; i++)
    {
        ClusterPte = PointerPte + i;
        if (i)
        {
            if (ClusterPte->u.Long != TempPte.u.Long) break;
            if (MmAvailablePages < MmMinimumFreePages) break;
        }

        PageFrameIndex = MiRemoveAnyPage(MiGetFaultColor(Process));
        MiInitializeTransitionPfn(PageFrameIndex, ClusterPte);

        Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
        Pfn1->u1.InPageSupport = Support;
        Pfn1->u4.Usage = PrototypePte ? MiPfnUsageFile : MiPfnUsagePageFileBacked;
        PageArray[Count++] = PageFrameIndex;
    }

    Support->BasePte = PointerPte;
    Support->Pfn = MI_PFN_ELEMENT(PageArray[0]);
    Support->FilePointer = File;
    Support->ReadOffset = Offset;

    MiReleasePfnLock(OldIrql);

    //
    // Nothing of ours can change the transition PTEs now; let other threads
    // of the address space run while the disk works
    //
    if (WsInfo) MiUnlockWorkingSet(Thread, WsInfo);

    MmInitializeMdl(&Support->Mdl, NULL, (SIZE_T)Count << PAGE_SHIFT);
    Support->Mdl.MdlFlags |= (MDL_PAGES_LOCKED | MDL_IO_PAGE_READ);

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Status = IoPageRead(File, &Support->Mdl, &Offset, &Event, &IoStatus);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, WrPageIn, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    //
    // Reading past the end of a file is not an error for mapped data
    //
    if ((Status == STATUS_END_OF_FILE) && Subsection) Status = STATUS_SUCCESS;

    InterlockedIncrement((PLONG)&MmPageReadIoCount);
    InterlockedExchangeAdd((PLONG)&MmPageReadCount, (LONG)Count);

    if (NT_SUCCESS(Status) && Subsection)
    {
        //
        // The frames are still being read as far as anyone else can tell:
        // no one maps them before they hold their final contents
        //
        ControlArea = Subsection->ControlArea;
        Fixups = ControlArea->u.Flags.Image ? MI_GET_IMAGE_INFORMATION(ControlArea->Segment)->Fixups : NULL;

        for (i = 0; i < Count; i++)
        {
            ValidBytes = MiGetValidBytesInSubsectionPage(Subsection, PointerPte + i);
            MiFinishFilePage(PageArray[i],
                             ValidBytes,
                             Fixups,
                             (ULONG)((PointerPte + i) - ControlArea->Segment->PrototypePte));
        }
    }

    OldIrql = MiAcquirePfnLock();
    for (i = 0; i < Count; i++)
    {
        PageFrameIndex = PageArray[i];
        Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

        ASSERT(Pfn1->u3.e1.ReadInProgress);
        Pfn1->u3.e1.ReadInProgress = 0;
        Pfn1->u1.Flink = 0;

        if (!NT_SUCCESS(Status) && !MI_PFN_IS_DELETED(Pfn1))
        {
            //
            // Give the PTE its backing store back and drop the frame
            //
            MiRestoreTransitionPte(Pfn1);
            Pfn1->OriginalPte.u.Long = 0;
        }

        MiDecrementReferenceCount(Pfn1, PageFrameIndex);
    }
    MiReleasePfnLock(OldIrql);

    MiCompleteInPage(Support, Status);
    MiFreeInPageSupportBlock(Support);

    if (WsInfo) MiLockWorkingSet(Thread, WsInfo);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Mm: paging read failed %lx at %I64x\n", Status, Offset.QuadPart);
        return Status;
    }

    return STATUS_SUCCESS;
}

/* DEMAND ZERO ***************************************************************/

NTSTATUS
NTAPI
MiResolveDemandZeroFault(
    _In_ PVOID VirtualAddress,
    _In_ PMMPTE PointerPte,
    _In_ ULONG Protection,
    _In_opt_ PEPROCESS Process,
    _In_ PMMSUPPORT WsInfo)
{
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;
    MMPTE TempPte;
    BOOLEAN UserPage;
    KIRQL OldIrql;

    UserPage = MI_IS_USER_ADDRESS(VirtualAddress);
    Protection &= ~MM_GUARD_PAGE;
    if (MI_IS_PROTECTION_NOACCESS(Protection)) return STATUS_ACCESS_VIOLATION;

    if (UserPage && (PointerPte->u.Long == 0)) MiIncrementPageTableReferences(VirtualAddress);

    OldIrql = MiAcquirePfnLock();
    while (MiEnsureAvailablePageOrWait(Process, OldIrql))
    {
        NOTHING;
    }

    //
    // The original PTE keeps the protection for when the page leaves
    //
    MI_MAKE_DEMAND_ZERO_PTE(&TempPte, Protection);
    MI_WRITE_INVALID_PTE(PointerPte, TempPte);

    PageFrameIndex = MiRemoveZeroPage(MiGetFaultColor(Process));
    MiInitializePfn(PageFrameIndex, PointerPte, FALSE);

    Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
    Pfn1->u4.Usage = UserPage ? MiPfnUsageProcessPrivate : MiPfnUsagePagedPool;
    if (MI_IS_PROTECTION_NOCACHE(Protection)) Pfn1->u3.e1.CacheAttribute = MiNonCached;
    else if (MI_IS_PROTECTION_WRITECOMBINE(Protection)) Pfn1->u3.e1.CacheAttribute = MiWriteCombined;

    MiMakeFaultPte(&TempPte, PageFrameIndex, Protection, UserPage, FALSE);
    MI_WRITE_VALID_PTE(PointerPte, TempPte);

    MiReleasePfnLock(OldIrql);

    MiAddValidPageToWorkingSet(WsInfo, PointerPte, Pfn1, Protection);

    if (Process) InterlockedIncrementSizeT(&Process->NumberOfPrivatePages);
    InterlockedIncrement((PLONG)&MmDemandZeroCount);
    return STATUS_SUCCESS;
}

/* TRANSITION ****************************************************************/

//
// Take a transition frame back into use. Returns FALSE with the support
// block referenced when a read is still running on it.
//
static
BOOLEAN
MiReclaimTransitionFrame(
    _In_ PMMPFN Pfn1,
    _Out_ PMMINPAGE_SUPPORT *Collided)
{
    MI_ASSERT_PFN_LOCK_HELD();

    *Collided = NULL;

    if (Pfn1->u3.e1.ReadInProgress)
    {
        *Collided = Pfn1->u1.InPageSupport;
        InterlockedIncrement(&(*Collided)->WaitCount);
        return FALSE;
    }

    ASSERT(Pfn1->u2.ShareCount == 0);

    if (Pfn1->u3.e2.ReferenceCount == 0)
    {
        //
        // On the standby or modified list
        //
        MiUnlinkPageFromList(Pfn1);
    }

    //
    // Being written or locked otherwise: the "mapped" reference joins
    //
    Pfn1->u3.e2.ReferenceCount++;
    Pfn1->u3.e1.PageLocation = ActiveAndValid;
    return TRUE;
}

static
NTSTATUS
MiResolveTransitionFault(
    _In_ PVOID VirtualAddress,
    _In_ PMMPTE PointerPte,
    _In_ BOOLEAN WriteFault,
    _In_ PMMSUPPORT WsInfo)
{
    PMMINPAGE_SUPPORT Collided;
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;
    MMPTE TempPte;
    ULONG Protection;
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();

    TempPte = *PointerPte;
    if (!MI_IS_PTE_TRANSITION(TempPte))
    {
        MiReleasePfnLock(OldIrql);
        return STATUS_SUCCESS;
    }

    PageFrameIndex = MI_GET_PAGE_FRAME_FROM_TRANSITION_PTE(&TempPte);
    Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

    if (!MiReclaimTransitionFrame(Pfn1, &Collided))
    {
        MiReleasePfnLock(OldIrql);
        return MiWaitForCollidedFault(Collided, WsInfo);
    }

    Pfn1->u2.ShareCount = 1;

    Protection = MI_GET_PROTECTION_FROM_TRANSITION_PTE(&TempPte);
    MiMakeFaultPte(&TempPte, PageFrameIndex, Protection,
                   MI_IS_USER_ADDRESS(VirtualAddress), WriteFault);
    MI_WRITE_VALID_PTE(PointerPte, TempPte);

    MiReleasePfnLock(OldIrql);

    MiAddValidPageToWorkingSet(WsInfo, PointerPte, Pfn1, Protection);
    InterlockedIncrement((PLONG)&MmTransitionFaultCount);
    return STATUS_SUCCESS;
}

/* PROTOTYPE PTES ************************************************************/

//
// Private copy of a shared page for a write to a copy-on-write view.
// Called with the PFN lock held and the hardware PTE not valid; the shared
// frame is referenced (share count already taken) by the caller.
//
static
PMMPFN
MiMakePrivateCopy(
    _In_ PMMPTE PointerPte,
    _In_ PFN_NUMBER SharedFrame,
    _In_ ULONG Protection,
    _In_ BOOLEAN UserPage,
    _In_opt_ PEPROCESS Process)
{
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;
    MMPTE TempPte;

    MI_ASSERT_PFN_LOCK_HELD();
    ASSERT(!MI_IS_PTE_VALID(*PointerPte));

    PageFrameIndex = MiRemoveAnyPage(MiGetFaultColor(Process));
    MiCopyPhysicalPage(PageFrameIndex, SharedFrame);

    MiInitializePfn(PageFrameIndex, PointerPte, TRUE);
    Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
    Pfn1->u4.Usage = UserPage ? MiPfnUsageProcessPrivate : MiPfnUsageSystemCache;

    //
    // The copy is ordinary read/write memory from now on
    //
    MI_MAKE_DEMAND_ZERO_PTE(&Pfn1->OriginalPte, Protection);

    MiMakeFaultPte(&TempPte, PageFrameIndex, Protection, UserPage, TRUE);
    MI_WRITE_VALID_PTE(PointerPte, TempPte);

    if (Process) InterlockedIncrementSizeT(&Process->NumberOfPrivatePages);
    InterlockedIncrement((PLONG)&MmCopyOnWriteCount);
    return Pfn1;
}

static
NTSTATUS
MiResolveProtoPteFault(
    _In_ BOOLEAN WriteFault,
    _In_ PVOID VirtualAddress,
    _In_ PMMPTE PointerPte,
    _In_ PMMPTE ProtoPte,
    _In_ ULONG Protection,
    _In_opt_ PEPROCESS Process,
    _In_ PMMSUPPORT WsInfo)
{
    PMMINPAGE_SUPPORT Collided;
    PFN_NUMBER PageFrameIndex, PageTableFrame;
    PMMPFN Pfn1, PtePfn;
    MMPTE ProtoContents, TempPte;
    BOOLEAN UserPage;
    KIRQL OldIrql;

    UserPage = MI_IS_USER_ADDRESS(VirtualAddress);
    Protection &= ~MM_GUARD_PAGE;
    if (MI_IS_PROTECTION_NOACCESS(Protection)) return STATUS_ACCESS_VIOLATION;

    OldIrql = MiAcquirePfnLock();

    ProtoContents = *ProtoPte;

    if (MI_IS_PTE_VALID(ProtoContents))
    {
        PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&ProtoContents);
        Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
        ASSERT(Pfn1->u2.ShareCount != 0);
    }
    else if (MI_IS_PTE_TRANSITION(ProtoContents))
    {
        PageFrameIndex = MI_GET_PAGE_FRAME_FROM_TRANSITION_PTE(&ProtoContents);
        Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

        if (!MiReclaimTransitionFrame(Pfn1, &Collided))
        {
            MiReleasePfnLock(OldIrql);
            return MiWaitForCollidedFault(Collided, WsInfo);
        }

        MiMakeValidProtoPte(&TempPte, PageFrameIndex);
        MI_WRITE_VALID_PTE(ProtoPte, TempPte);
        InterlockedIncrement((PLONG)&MmTransitionFaultCount);
    }
    else if (ProtoContents.u.Long == 0)
    {
        //
        // Reserved, never committed part of a section
        //
        MiReleasePfnLock(OldIrql);
        return STATUS_ACCESS_VIOLATION;
    }
    else if (MI_IS_PTE_DEMAND_ZERO(ProtoContents))
    {
        while (MiEnsureAvailablePageOrWait(Process, OldIrql))
        {
            NOTHING;
        }

        if (ProtoPte->u.Long != ProtoContents.u.Long)
        {
            MiReleasePfnLock(OldIrql);
            return STATUS_SUCCESS;
        }

        PageFrameIndex = MiRemoveZeroPage(MiGetFaultColor(Process));
        MiInitializePfn(PageFrameIndex, ProtoPte, FALSE);

        Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
        Pfn1->u4.Usage = MiPfnUsagePageFileBacked;

        //
        // MiInitializePfn counted a mapping we have not made yet
        //
        Pfn1->u2.ShareCount = 0;

        MiMakeValidProtoPte(&TempPte, PageFrameIndex);
        MI_WRITE_VALID_PTE(ProtoPte, TempPte);
        InterlockedIncrement((PLONG)&MmDemandZeroCount);
    }
    else
    {
        //
        // Paging file or file data: read it, then fault again
        //
        MiReleasePfnLock(OldIrql);
        return MiResolveInPageFault(ProtoPte, TRUE, Process, WsInfo);
    }

    if (WriteFault && MI_IS_PROTECTION_COPY_ON_WRITE(Protection))
    {
        //
        // Hold the shared page across the copy, then let it go back to
        // transition if no one else maps it
        //
        Pfn1->u2.ShareCount++;
        Protection &= ~MM_PROTECTION_COPY_MASK;
        PtePfn = MiMakePrivateCopy(PointerPte, PageFrameIndex, Protection, UserPage, Process);
        MiDecrementShareCount(Pfn1, PageFrameIndex);

        MiReleasePfnLock(OldIrql);

        MiAddValidPageToWorkingSet(WsInfo, PointerPte, PtePfn, Protection);
        return STATUS_SUCCESS;
    }

    //
    // Map the shared page. The hardware page table counts it as a user.
    //
    Pfn1->u2.ShareCount++;

    PageTableFrame = MiGetPageTableFrame(VirtualAddress);
    PtePfn = MiGetPfnEntry(PageTableFrame);
    if (PtePfn) PtePfn->u2.ShareCount++;

    MiMakeFaultPte(&TempPte, PageFrameIndex, Protection, UserPage,
                   WriteFault && MI_IS_PROTECTION_WRITABLE(Protection));
    MI_WRITE_VALID_PTE(PointerPte, TempPte);

    MiReleasePfnLock(OldIrql);

    MiAddValidPageToWorkingSet(WsInfo, PointerPte, Pfn1, Protection);
    return STATUS_SUCCESS;
}

/* COPY ON WRITE *************************************************************/

NTSTATUS
NTAPI
MiCopyOnWrite(
    _In_ PVOID FaultingAddress,
    _In_ PMMPTE PointerPte,
    _In_ PMMSUPPORT WsInfo)
{
    PEPROCESS Process = NULL;
    PMMWSL Wsl = MiGetWorkingSetList(WsInfo);
    PFN_NUMBER SharedFrame, PageTableFrame;
    PMMPFN SharedPfn, NewPfn, PtePfn;
    MMPTE TempPte, ProtoFormat;
    WSLE_NUMBER Index;
    ULONG Protection;
    BOOLEAN UserPage;
    KIRQL OldIrql;

    FaultingAddress = PAGE_ALIGN(FaultingAddress);
    UserPage = MI_IS_USER_ADDRESS(FaultingAddress);
    if (UserPage) Process = PsGetCurrentProcess();

    OldIrql = MiAcquirePfnLock();
    while (MiEnsureAvailablePageOrWait(Process, OldIrql))
    {
        NOTHING;
    }

    TempPte = *PointerPte;
    if (!MI_IS_PTE_VALID(TempPte) || !(TempPte.u.Long & MM_PTE_COPY_ON_WRITE_MASK))
    {
        MiReleasePfnLock(OldIrql);
        return STATUS_SUCCESS;
    }

    SharedFrame = MI_GET_PAGE_FRAME_FROM_PTE(&TempPte);
    SharedPfn = MI_PFN_ELEMENT(SharedFrame);

    Protection = (TempPte.u.Long & MM_PTE_NO_EXECUTE_MASK) ? MM_READWRITE : MM_EXECUTE_READWRITE;

    if (!SharedPfn->u3.e1.PrototypePte)
    {
        //
        // Already private (the copy was made through another path): just
        // make it writable
        //
        TempPte.u.Long &= ~MM_PTE_COPY_ON_WRITE_MASK;
        TempPte.u.Long |= MM_PTE_WRITE_MASK | MM_PTE_DIRTY_MASK;
        MI_UPDATE_VALID_PTE(PointerPte, TempPte);
        MI_MAKE_DEMAND_ZERO_PTE(&SharedPfn->OriginalPte, Protection);
        MiReleasePfnLock(OldIrql);
        MiFlushTbEntry(FaultingAddress);
        return STATUS_SUCCESS;
    }

    //
    // Unmap the shared page everywhere before the private copy appears
    //
    MI_MAKE_PROTOTYPE_PTE(&ProtoFormat, SharedPfn->PteAddress, Protection | MM_PROTECTION_COPY_MASK);
    (VOID)MI_CAPTURE_AND_CLEAR_PTE(PointerPte, ProtoFormat);
    MiFlushTbEntry(FaultingAddress);

    NewPfn = MiMakePrivateCopy(PointerPte, SharedFrame, Protection, UserPage, Process);

    //
    // The page table loses the shared user and gained the private one in
    // MiInitializePfn
    //
    PageTableFrame = MiGetPageTableFrame(FaultingAddress);
    PtePfn = MiGetPfnEntry(PageTableFrame);
    if (PtePfn) MiDecrementShareCount(PtePfn, PageTableFrame);
    MiDecrementShareCount(SharedPfn, SharedFrame);

    MiReleasePfnLock(OldIrql);

    //
    // The working set entry switches from hashed to direct in place
    //
    Index = MiLocateWsle(FaultingAddress, Wsl, MI_WSLE_LIST_END);
    if (Index == MI_WSLE_LIST_END)
    {
        KeBugCheckEx(MEMORY_MANAGEMENT, MI_BUGCHECK_WSLE_CORRUPT,
                     (ULONG_PTR)Wsl, (ULONG_PTR)FaultingAddress, 4);
    }

    MiRemoveWsle(Index, Wsl);
    Wsl->Wsle[Index].u1.Long = (ULONG_PTR)FaultingAddress | MI_WSLE_VALID | MI_WSLE_DIRECT |
                               MI_WSLE_PROTECTION(Protection);
    NewPfn->u1.WsIndex = Index;

    return STATUS_SUCCESS;
}

/* DISPATCH ******************************************************************/

NTSTATUS
NTAPI
MiDispatchFault(
    _In_ ULONG FaultCode,
    _In_ PVOID VirtualAddress,
    _In_ PMMPTE PointerPte,
    _In_opt_ PMMPTE PointerProtoPte,
    _In_ BOOLEAN RecheckAccess,
    _In_opt_ PEPROCESS Process,
    _In_ PMMSUPPORT WsInfo,
    _In_opt_ PMMVAD Vad)
{
    MMPTE TempPte;
    BOOLEAN WriteFault;

    UNREFERENCED_PARAMETER(RecheckAccess);
    UNREFERENCED_PARAMETER(Vad);

    WriteFault = MI_IS_WRITE_ACCESS(FaultCode);

    //
    // Make sure the page can be entered in the working set before anything
    // is changed
    //
    if (!MiEnsureFreeWsle(WsInfo)) return STATUS_NO_MEMORY;

    TempPte = *PointerPte;

    if (MI_IS_PTE_VALID(TempPte)) return STATUS_SUCCESS;

    if (PointerProtoPte || MI_IS_PTE_PROTOTYPE(TempPte))
    {
        if (!PointerProtoPte) PointerProtoPte = MI_GET_PROTO_ADDRESS(&TempPte);

        return MiResolveProtoPteFault(WriteFault,
                                      VirtualAddress,
                                      PointerPte,
                                      PointerProtoPte,
                                      MI_GET_PROTECTION_FROM_PROTO_PTE(PointerPte),
                                      Process,
                                      WsInfo);
    }

    if (MI_IS_PTE_TRANSITION(TempPte))
    {
        return MiResolveTransitionFault(VirtualAddress, PointerPte, WriteFault, WsInfo);
    }

    if (MI_IS_PTE_IN_PAGEFILE(TempPte))
    {
        return MiResolveInPageFault(PointerPte, FALSE, Process, WsInfo);
    }

    return MiResolveDemandZeroFault(VirtualAddress,
                                    PointerPte,
                                    MI_GET_PROTECTION_FROM_SOFT_PTE(&TempPte),
                                    Process,
                                    WsInfo);
}

//
// Bring the page behind a prototype PTE into memory (standby) without any
// working set: used by the cache manager interfaces
//
NTSTATUS
NTAPI
MiReadPrototypePte(
    _In_ PMMPTE ProtoPte)
{
    MMPTE TempPte = *ProtoPte;

    if (MI_IS_PTE_VALID(TempPte) || MI_IS_PTE_TRANSITION(TempPte) || !TempPte.u.Long) return STATUS_SUCCESS;
    if (MI_IS_PTE_DEMAND_ZERO(TempPte)) return STATUS_SUCCESS;

    return MiResolveInPageFault(ProtoPte, TRUE, NULL, NULL);
}

/* SYSTEM ADDRESS HELPERS ****************************************************/

NTSTATUS
NTAPI
MiMakeSystemAddressValid(
    _In_ PVOID VirtualAddress,
    _In_opt_ PEPROCESS CurrentProcess)
{
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(CurrentProcess);
    ASSERT(!MI_IS_USER_ADDRESS(VirtualAddress));

    while (!MmIsAddressValid(VirtualAddress))
    {
        Status = MmAccessFault(0, VirtualAddress, KernelMode, NULL);
        if (!NT_SUCCESS(Status))
        {
            KeBugCheckEx(KERNEL_DATA_INPAGE_ERROR,
                         1,
                         (ULONG_PTR)Status,
                         (ULONG_PTR)CurrentProcess,
                         (ULONG_PTR)VirtualAddress);
        }
    }

    return STATUS_SUCCESS;
}

BOOLEAN
NTAPI
MiMakeSystemAddressValidPfn(
    _In_ PVOID VirtualAddress,
    _In_ KIRQL OldIrql)
{
    BOOLEAN LockReleased = FALSE;
    NTSTATUS Status;

    MI_ASSERT_PFN_LOCK_HELD();

    while (!MmIsAddressValid(VirtualAddress))
    {
        MiReleasePfnLock(OldIrql);
        LockReleased = TRUE;

        Status = MmAccessFault(0, VirtualAddress, KernelMode, NULL);
        if (!NT_SUCCESS(Status))
        {
            KeBugCheckEx(KERNEL_DATA_INPAGE_ERROR,
                         3,
                         (ULONG_PTR)Status,
                         0,
                         (ULONG_PTR)VirtualAddress);
        }

        (VOID)MiAcquirePfnLock();
    }

    return LockReleased;
}

VOID
NTAPI
MiPrefetchVirtualRange(
    _In_ PEPROCESS Process,
    _In_ PVOID StartingAddress,
    _In_ SIZE_T NumberOfBytes)
{
    ULONG_PTR Va, End;

    ASSERT(Process == PsGetCurrentProcess());
    UNREFERENCED_PARAMETER(Process);

    Va = (ULONG_PTR)PAGE_ALIGN(StartingAddress);
    End = (ULONG_PTR)StartingAddress + NumberOfBytes;

    for (; Va < End; Va += PAGE_SIZE)
    {
        if (MmIsAddressValid((PVOID)Va)) continue;
        (VOID)MmAccessFault(0, (PVOID)Va, KernelMode, NULL);
    }
}

/* EOF */
