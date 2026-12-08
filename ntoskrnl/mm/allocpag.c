/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Pool page allocator
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * Nonpaged pool owns one virtual range. Pages are mapped on demand and are
 * not physically contiguous. Freed runs stay mapped on size-sorted free lists
 * (MMFREE_POOL_ENTRY written at the start of every free page, Owner pointing
 * at the run head) and are coalesced with their neighbours; only when too
 * much memory sits there are runs unmapped and their frames released.
 *
 * Paged pool owns another range tracked by an allocation bitmap and an
 * end-of-allocation bitmap. In this version paged pool is committed and made
 * resident at allocation time.
 */

/* GLOBALS *******************************************************************/

static RTL_BITMAP MiNonPagedPoolVaBitMap;
static ULONG MiNonPagedPoolVaHint;
static PFN_NUMBER MiNonPagedPoolFreePages;
static PFN_NUMBER MiNonPagedPoolFreeMaximum;

#define MI_NONPAGED_POOL_PROTECTION         MM_EXECUTE_READWRITE
#define MI_PAGED_POOL_PROTECTION            MM_READWRITE

/* HELPERS *******************************************************************/

FORCEINLINE
ULONG
MiFreeListIndex(_In_ PFN_NUMBER Pages)
{
    return (ULONG)min(Pages, MI_MAX_FREE_LIST_HEADS) - 1;
}

FORCEINLINE
PMMPFN
MiPoolPfn(_In_ PVOID Va)
{
    return MI_PFN_ELEMENT(MI_GET_PAGE_FRAME_FROM_PTE(MiGetPteAddress(Va)));
}

FORCEINLINE
ULONG
MiNonPagedPoolIndex(_In_ PVOID Va)
{
    return (ULONG)(((ULONG_PTR)Va - (ULONG_PTR)MmNonPagedPoolStart) >> PAGE_SHIFT);
}

FORCEINLINE
PVOID
MiNonPagedPoolVa(_In_ ULONG Index)
{
    return (PVOID)((ULONG_PTR)MmNonPagedPoolStart + ((ULONG_PTR)Index << PAGE_SHIFT));
}

static
VOID
MiSetFreeRunOwner(
    _In_ PMMFREE_POOL_ENTRY Entry,
    _In_ PFN_NUMBER FirstPage,
    _In_ PFN_NUMBER NumberOfPages,
    _In_ PMMFREE_POOL_ENTRY Owner)
{
    PMMFREE_POOL_ENTRY Page;
    PFN_NUMBER i;

    for (i = FirstPage; i < FirstPage + NumberOfPages; i++)
    {
        Page = (PMMFREE_POOL_ENTRY)((ULONG_PTR)Entry + (i << PAGE_SHIFT));
        Page->Signature = MM_FREE_POOL_SIGNATURE;
        Page->Owner = Owner;
        MiPoolPfn(Page)->u4.PoolFree = 1;
    }
}

/* NONPAGED POOL: MAPPING ****************************************************/

static
BOOLEAN
MiMapNonPagedPoolPages(
    _In_ PVOID BaseVa,
    _In_ PFN_NUMBER NumberOfPages)
{
    PMMPTE PointerPte;
    PFN_NUMBER i, PageFrameIndex;
    MMPTE TempPte;
    KIRQL OldIrql;

    if (!NT_SUCCESS(MiFillSystemPageDirectory(BaseVa, NumberOfPages << PAGE_SHIFT))) return FALSE;

    PointerPte = MiGetPteAddress(BaseVa);

    OldIrql = MiAcquirePfnLock();

    //
    // Nonpaged pool is resident memory: it is charged against both the
    // available and the resident available pages
    //
    if ((MmAvailablePages < NumberOfPages + MmMinimumFreePages / 2) ||
        (MmResidentAvailablePages < NumberOfPages + MI_MINIMUM_RESIDENT_AVAILABLE))
    {
        MiReleasePfnLock(OldIrql);
        return FALSE;
    }

    MmResidentAvailablePages -= NumberOfPages;

    for (i = 0; i < NumberOfPages; i++)
    {
        PageFrameIndex = MiRemoveAnyPage(MI_GET_NEXT_COLOR());

        MI_MAKE_VALID_KERNEL_PTE(&TempPte, PageFrameIndex, MI_NONPAGED_POOL_PROTECTION);
        MiInitializePfnAndMakePteValid(PageFrameIndex, &PointerPte[i], TempPte);
        MI_PFN_ELEMENT(PageFrameIndex)->u4.Usage = MiPfnUsageNonPagedPool;
    }

    MiReleasePfnLock(OldIrql);
    return TRUE;
}

static
VOID
MiUnmapNonPagedPoolPages(
    _In_ PVOID BaseVa,
    _In_ PFN_NUMBER NumberOfPages)
{
    PMMPTE PointerPte;
    PFN_NUMBER i, PageFrameIndex;
    KIRQL OldIrql;

    PointerPte = MiGetPteAddress(BaseVa);

    //
    // Erase, shoot down, then give the frames back: no processor may still
    // reach a frame once it is on a free list
    //
    for (i = 0; i < NumberOfPages; i++)
    {
        PointerPte[i].u.Long &= ~MM_PTE_VALID_MASK;
    }

    MiFlushTbRange(BaseVa, NumberOfPages, FALSE);

    OldIrql = MiAcquirePfnLock();
    for (i = 0; i < NumberOfPages; i++)
    {
        PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&PointerPte[i]);
        MI_ERASE_PTE(&PointerPte[i]);
        MiReleaseFrame(MI_PFN_ELEMENT(PageFrameIndex), PageFrameIndex);
    }
    MmResidentAvailablePages += NumberOfPages;
    MiReleasePfnLock(OldIrql);
}

/* NONPAGED POOL: FREE RUNS **************************************************/

static
VOID
MiInsertFreeRun(
    _In_ PMMFREE_POOL_ENTRY Entry)
{
    InsertTailList(&MmNonPagedPoolFreeListHead[MiFreeListIndex(Entry->Size)], &Entry->List);
}

static
PVOID
MiAllocateFromFreeRuns(
    _In_ PFN_NUMBER NumberOfPages)
{
    PLIST_ENTRY ListHead, NextEntry;
    PMMFREE_POOL_ENTRY Entry;
    ULONG Index;
    PVOID Va;

    for (Index = MiFreeListIndex(NumberOfPages); Index < MI_MAX_FREE_LIST_HEADS; Index++)
    {
        ListHead = &MmNonPagedPoolFreeListHead[Index];
        for (NextEntry = ListHead->Flink; NextEntry != ListHead; NextEntry = NextEntry->Flink)
        {
            Entry = CONTAINING_RECORD(NextEntry, MMFREE_POOL_ENTRY, List);
            ASSERT(Entry->Signature == MM_FREE_POOL_SIGNATURE);
            ASSERT(Entry->Owner == Entry);

            if (Entry->Size < NumberOfPages) continue;

            RemoveEntryList(&Entry->List);

            //
            // Carve from the end so the run header stays where it is
            //
            if (Entry->Size > NumberOfPages)
            {
                Entry->Size -= (PFN_COUNT)NumberOfPages;
                MiInsertFreeRun(Entry);
                Va = (PVOID)((ULONG_PTR)Entry + ((ULONG_PTR)Entry->Size << PAGE_SHIFT));
            }
            else
            {
                Va = Entry;
            }

            MiNonPagedPoolFreePages -= NumberOfPages;
            return Va;
        }
    }

    return NULL;
}

static
VOID
MiTrimNonPagedPoolFreeRuns(VOID)
{
    PLIST_ENTRY ListHead;
    PMMFREE_POOL_ENTRY Entry;
    ULONG Index;
    PFN_NUMBER Size;

    //
    // Give back the largest (and oldest) runs first until half of the
    // allowance is left
    //
    for (Index = MI_MAX_FREE_LIST_HEADS; Index-- > 0; )
    {
        ListHead = &MmNonPagedPoolFreeListHead[Index];
        while (!IsListEmpty(ListHead) && (MiNonPagedPoolFreePages > MiNonPagedPoolFreeMaximum / 2))
        {
            Entry = CONTAINING_RECORD(ListHead->Flink, MMFREE_POOL_ENTRY, List);
            RemoveEntryList(&Entry->List);

            Size = Entry->Size;
            MiNonPagedPoolFreePages -= Size;

            MiUnmapNonPagedPoolPages(Entry, Size);
            RtlClearBits(&MiNonPagedPoolVaBitMap, MiNonPagedPoolIndex(Entry), (ULONG)Size);
        }
    }
}

/* NONPAGED POOL *************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeNonPagedPool(VOID)
{
    ULONG i;

    for (i = 0; i < MI_MAX_FREE_LIST_HEADS; i++)
    {
        InitializeListHead(&MmNonPagedPoolFreeListHead[i]);
    }

    RtlInitializeBitMap(&MiNonPagedPoolVaBitMap,
                        MiNonPagedPoolVaBitMapBuffer,
                        (ULONG)MmMaximumNonPagedPoolInPages);
    RtlClearAllBits(&MiNonPagedPoolVaBitMap);
    MiNonPagedPoolVaHint = 0;

    MiNonPagedPoolFreePages = 0;
    MiNonPagedPoolFreeMaximum = max(64, MmNumberOfPhysicalPages / 512);

    MmAllocatedNonPagedPoolPages = 0;
}

static
PVOID
MiAllocateNonPagedPoolPages(
    _In_ PFN_NUMBER NumberOfPages)
{
    PVOID Va;
    ULONG Index;
    PMMPFN Pfn1;
    KIRQL OldIrql;

    OldIrql = KeAcquireQueuedSpinLock(LockQueueMmNonPagedPoolLock);

    Va = MiAllocateFromFreeRuns(NumberOfPages);
    if (!Va)
    {
        Index = RtlFindClearBitsAndSet(&MiNonPagedPoolVaBitMap, (ULONG)NumberOfPages, MiNonPagedPoolVaHint);
        if (Index == MAXULONG)
        {
            //
            // Out of address space: the cached runs are the only reserve
            //
            KeReleaseQueuedSpinLock(LockQueueMmNonPagedPoolLock, OldIrql);
            DPRINT1("Mm: nonpaged pool VA exhausted (%Iu pages)\n", NumberOfPages);
            return NULL;
        }

        Va = MiNonPagedPoolVa(Index);
        if (!MiMapNonPagedPoolPages(Va, NumberOfPages))
        {
            RtlClearBits(&MiNonPagedPoolVaBitMap, Index, (ULONG)NumberOfPages);
            KeReleaseQueuedSpinLock(LockQueueMmNonPagedPoolLock, OldIrql);
            return NULL;
        }

        MiNonPagedPoolVaHint = Index + (ULONG)NumberOfPages;
        if (MiNonPagedPoolVaHint >= MiNonPagedPoolVaBitMap.SizeOfBitMap) MiNonPagedPoolVaHint = 0;
    }
    else
    {
        PFN_NUMBER i;

        for (i = 0; i < NumberOfPages; i++)
        {
            MiPoolPfn((PVOID)((ULONG_PTR)Va + (i << PAGE_SHIFT)))->u4.PoolFree = 0;
        }
    }

    //
    // Mark the allocation boundaries; the size lives in the first frame
    //
    Pfn1 = MiPoolPfn(Va);
    Pfn1->u3.e1.StartOfAllocation = 1;
    Pfn1->u1.PoolAllocationPages = NumberOfPages;
    MiPoolPfn((PVOID)((ULONG_PTR)Va + ((NumberOfPages - 1) << PAGE_SHIFT)))->u3.e1.EndOfAllocation = 1;

    MmAllocatedNonPagedPoolPages += NumberOfPages;
    MmAllocatedNonPagedPool = MmAllocatedNonPagedPoolPages;

    KeReleaseQueuedSpinLock(LockQueueMmNonPagedPoolLock, OldIrql);
    return Va;
}

static
ULONG
MiFreeNonPagedPoolPages(
    _In_ PVOID Va)
{
    PMMPFN Pfn1;
    PFN_NUMBER NumberOfPages, AllocationPages;
    PMMFREE_POOL_ENTRY Entry, Next, Previous;
    PVOID NextVa, PreviousVa;
    KIRQL OldIrql;

    OldIrql = KeAcquireQueuedSpinLock(LockQueueMmNonPagedPoolLock);

    Pfn1 = MiPoolPfn(Va);
    if (!Pfn1->u3.e1.StartOfAllocation || Pfn1->u4.PoolFree)
    {
        KeBugCheckEx(BAD_POOL_CALLER, 0x41, (ULONG_PTR)Va, Pfn1->u3.EntireField, 0);
    }

    NumberOfPages = Pfn1->u1.PoolAllocationPages;
    AllocationPages = NumberOfPages;
    ASSERT(NumberOfPages != 0);

    Pfn1->u3.e1.StartOfAllocation = 0;
    Pfn1->u1.PoolAllocationPages = 0;
    MiPoolPfn((PVOID)((ULONG_PTR)Va + ((NumberOfPages - 1) << PAGE_SHIFT)))->u3.e1.EndOfAllocation = 0;

    MmAllocatedNonPagedPoolPages -= NumberOfPages;
    MmAllocatedNonPagedPool = MmAllocatedNonPagedPoolPages;

    //
    // Build the run, then merge with the following and preceding runs
    //
    Entry = (PMMFREE_POOL_ENTRY)Va;
    Entry->Size = (PFN_COUNT)NumberOfPages;
    MiSetFreeRunOwner(Entry, 0, NumberOfPages, Entry);

    NextVa = (PVOID)((ULONG_PTR)Va + (NumberOfPages << PAGE_SHIFT));
    if (((ULONG_PTR)NextVa <= (ULONG_PTR)MmNonPagedPoolEnd) &&
        RtlCheckBit(&MiNonPagedPoolVaBitMap, MiNonPagedPoolIndex(NextVa)) &&
        MiPoolPfn(NextVa)->u4.PoolFree)
    {
        Next = (PMMFREE_POOL_ENTRY)NextVa;
        ASSERT(Next->Owner == Next);
        RemoveEntryList(&Next->List);
        MiSetFreeRunOwner(Entry, Entry->Size, Next->Size, Entry);
        Entry->Size += Next->Size;
        MiNonPagedPoolFreePages -= Next->Size;
        NumberOfPages = Entry->Size;
    }

    if ((ULONG_PTR)Va > (ULONG_PTR)MmNonPagedPoolStart)
    {
        PreviousVa = (PVOID)((ULONG_PTR)Va - PAGE_SIZE);
        if (RtlCheckBit(&MiNonPagedPoolVaBitMap, MiNonPagedPoolIndex(PreviousVa)) &&
            MiPoolPfn(PreviousVa)->u4.PoolFree)
        {
            Previous = ((PMMFREE_POOL_ENTRY)PreviousVa)->Owner;
            ASSERT(Previous->Owner == Previous);
            RemoveEntryList(&Previous->List);
            MiSetFreeRunOwner(Previous, Previous->Size, Entry->Size, Previous);
            MiNonPagedPoolFreePages -= Previous->Size;
            Previous->Size += Entry->Size;
            Entry = Previous;
        }
    }

    MiInsertFreeRun(Entry);
    MiNonPagedPoolFreePages += Entry->Size;

    if (MiNonPagedPoolFreePages > MiNonPagedPoolFreeMaximum)
    {
        MiTrimNonPagedPoolFreeRuns();
    }

    KeReleaseQueuedSpinLock(LockQueueMmNonPagedPoolLock, OldIrql);

    return (ULONG)AllocationPages;
}

/* PAGED POOL ****************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializePagedPool(VOID)
{
    PRTL_BITMAP Bitmap;
    ULONG Pages;
    SIZE_T Size;

    MmPagedPoolStart = (PVOID)MI_PAGED_POOL_START;
    MmPagedPoolEnd = (PVOID)((ULONG_PTR)MmPagedPoolStart + MmSizeOfPagedPoolInBytes - 1);
    Pages = (ULONG)(MmSizeOfPagedPoolInBytes >> PAGE_SHIFT);

    Size = sizeof(RTL_BITMAP) + ALIGN_UP_BY(Pages, 32) / 8;

    Bitmap = MiAllocatePoolPages(NonPagedPool, Size);
    if (!Bitmap) KeBugCheckEx(INSTALL_MORE_MEMORY, MmNumberOfPhysicalPages, Pages, 0, 2);
    RtlInitializeBitMap(Bitmap, (PULONG)(Bitmap + 1), Pages);
    RtlClearAllBits(Bitmap);
    MmPagedPoolInfo.PagedPoolAllocationMap = Bitmap;

    Bitmap = MiAllocatePoolPages(NonPagedPool, Size);
    if (!Bitmap) KeBugCheckEx(INSTALL_MORE_MEMORY, MmNumberOfPhysicalPages, Pages, 0, 3);
    RtlInitializeBitMap(Bitmap, (PULONG)(Bitmap + 1), Pages);
    RtlClearAllBits(Bitmap);
    MmPagedPoolInfo.EndOfPagedPoolBitmap = Bitmap;

    MmPagedPoolInfo.FirstPteForPagedPool = MiGetPteAddress(MmPagedPoolStart);
    MmPagedPoolInfo.LastPteForPagedPool = MiGetPteAddress(MmPagedPoolEnd);
    MmPagedPoolInfo.NextPdeForPagedPoolExpansion = MiGetPdeAddress(MmPagedPoolStart);
    MmPagedPoolInfo.PagedPoolHint = 0;
    MmPagedPoolInfo.PagedPoolCommit = 0;
    MmPagedPoolInfo.AllocatedPagedPool = 0;

    MmAllocatedPagedPoolPages = 0;
}

static
BOOLEAN
MiMakePagedPoolResident(
    _In_ PVOID BaseVa,
    _In_ PFN_NUMBER NumberOfPages)
{
    PMMPTE PointerPte;
    PFN_NUMBER i, PageFrameIndex;
    MMPTE TempPte;
    KIRQL OldIrql;
    ULONG Tries = 0;

    if (!NT_SUCCESS(MiFillSystemPageDirectory(BaseVa, NumberOfPages << PAGE_SHIFT))) return FALSE;

    PointerPte = MiGetPteAddress(BaseVa);

    OldIrql = MiAcquirePfnLock();

    //
    // Give the writers and the trimmer a few chances to produce pages
    //
    while (MmAvailablePages < NumberOfPages + MmMinimumFreePages)
    {
        LARGE_INTEGER Interval;

        if ((++Tries > 5) || !MiInitializationComplete)
        {
            MiReleasePfnLock(OldIrql);
            return FALSE;
        }

        MiReleasePfnLock(OldIrql);
        KeSetEvent(&MmWorkingSetManagerEvent, IO_NO_INCREMENT, FALSE);
        if (MiModifiedWriterActive) MiSignalModifiedWriter();
        Interval.QuadPart = -100 * 10000;
        KeDelayExecutionThread(KernelMode, FALSE, &Interval);
        OldIrql = MiAcquirePfnLock();
    }

    if (MmResidentAvailablePages < NumberOfPages + MI_MINIMUM_RESIDENT_AVAILABLE)
    {
        MiReleasePfnLock(OldIrql);
        return FALSE;
    }
    MmResidentAvailablePages -= NumberOfPages;

    for (i = 0; i < NumberOfPages; i++)
    {
        ASSERT(PointerPte[i].u.Long == 0);
        MI_MAKE_DEMAND_ZERO_PTE(&PointerPte[i], MI_PAGED_POOL_PROTECTION);

        PageFrameIndex = MiRemoveAnyPage(MI_GET_NEXT_COLOR());
        MI_MAKE_VALID_KERNEL_PTE(&TempPte, PageFrameIndex, MI_PAGED_POOL_PROTECTION);
        MiInitializePfnAndMakePteValid(PageFrameIndex, &PointerPte[i], TempPte);
        MI_PFN_ELEMENT(PageFrameIndex)->u4.Usage = MiPfnUsagePagedPool;
    }

    MiReleasePfnLock(OldIrql);
    return TRUE;
}

static
PVOID
MiAllocatePagedPoolPages(
    _In_ PFN_NUMBER NumberOfPages)
{
    ULONG Index;
    PVOID Va;

    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);

    //
    // Paged pool is commitment like any private memory
    //
    if (!MiChargeCommitmentCantExpand(NumberOfPages, FALSE)) return NULL;

    KeAcquireGuardedMutex(&MmPagedPoolMutex);

    Index = RtlFindClearBitsAndSet(MmPagedPoolInfo.PagedPoolAllocationMap,
                                   (ULONG)NumberOfPages,
                                   MmPagedPoolInfo.PagedPoolHint);
    if (Index == MAXULONG)
    {
        KeReleaseGuardedMutex(&MmPagedPoolMutex);
        MiReturnCommitment(NumberOfPages);
        DPRINT1("Mm: paged pool VA exhausted (%Iu pages)\n", NumberOfPages);
        return NULL;
    }

    RtlSetBit(MmPagedPoolInfo.EndOfPagedPoolBitmap, Index + (ULONG)NumberOfPages - 1);
    MmPagedPoolInfo.PagedPoolHint = Index + (ULONG)NumberOfPages;

    Va = (PVOID)((ULONG_PTR)MmPagedPoolStart + ((ULONG_PTR)Index << PAGE_SHIFT));

    if (!MiMakePagedPoolResident(Va, NumberOfPages))
    {
        RtlClearBit(MmPagedPoolInfo.EndOfPagedPoolBitmap, Index + (ULONG)NumberOfPages - 1);
        RtlClearBits(MmPagedPoolInfo.PagedPoolAllocationMap, Index, (ULONG)NumberOfPages);
        KeReleaseGuardedMutex(&MmPagedPoolMutex);
        MiReturnCommitment(NumberOfPages);
        return NULL;
    }

    MmPagedPoolInfo.PagedPoolCommit += NumberOfPages;
    MmPagedPoolInfo.AllocatedPagedPool += NumberOfPages;
    MmAllocatedPagedPoolPages += NumberOfPages;
    MmPagedPoolCommit += NumberOfPages;

    KeReleaseGuardedMutex(&MmPagedPoolMutex);

    MiTrackCommit(MmCommitPagedPool, (SSIZE_T)NumberOfPages);
    return Va;
}

static
ULONG
MiGetPagedPoolAllocationPages(
    _In_ ULONG Index)
{
    ULONG EndIndex;

    if (!RtlCheckBit(MmPagedPoolInfo.PagedPoolAllocationMap, Index)) return 0;

    EndIndex = RtlFindSetBits(MmPagedPoolInfo.EndOfPagedPoolBitmap, 1, Index);
    if ((EndIndex == MAXULONG) || (EndIndex < Index))
    {
        KeBugCheckEx(MEMORY_MANAGEMENT, MI_BUGCHECK_POOL_PAGES_CORRUPT, Index, EndIndex, 0);
    }

    return EndIndex - Index + 1;
}

static
ULONG
MiFreePagedPoolPages(
    _In_ PVOID Va)
{
    ULONG Index, NumberOfPages, i;
    PMMPTE PointerPte;
    PFN_NUMBER PageFrameIndex;
    KIRQL OldIrql;

    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);

    Index = (ULONG)(((ULONG_PTR)Va - (ULONG_PTR)MmPagedPoolStart) >> PAGE_SHIFT);

    KeAcquireGuardedMutex(&MmPagedPoolMutex);

    //
    // Must be the start of an allocation: the previous page is free or ends
    // another allocation
    //
    if (!RtlCheckBit(MmPagedPoolInfo.PagedPoolAllocationMap, Index) ||
        ((Index != 0) &&
         RtlCheckBit(MmPagedPoolInfo.PagedPoolAllocationMap, Index - 1) &&
         !RtlCheckBit(MmPagedPoolInfo.EndOfPagedPoolBitmap, Index - 1)))
    {
        KeBugCheckEx(BAD_POOL_CALLER, 0x50, (ULONG_PTR)Va, Index, 0);
    }

    NumberOfPages = MiGetPagedPoolAllocationPages(Index);

    PointerPte = MiGetPteAddress(Va);
    for (i = 0; i < NumberOfPages; i++)
    {
        PointerPte[i].u.Long &= ~MM_PTE_VALID_MASK;
    }

    MiFlushTbRange(Va, NumberOfPages, FALSE);

    OldIrql = MiAcquirePfnLock();
    for (i = 0; i < NumberOfPages; i++)
    {
        PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&PointerPte[i]);
        MI_ERASE_PTE(&PointerPte[i]);
        MiReleaseFrame(MI_PFN_ELEMENT(PageFrameIndex), PageFrameIndex);
    }
    MmResidentAvailablePages += NumberOfPages;
    MiReleasePfnLock(OldIrql);

    RtlClearBit(MmPagedPoolInfo.EndOfPagedPoolBitmap, Index + NumberOfPages - 1);
    RtlClearBits(MmPagedPoolInfo.PagedPoolAllocationMap, Index, NumberOfPages);
    if (Index < MmPagedPoolInfo.PagedPoolHint) MmPagedPoolInfo.PagedPoolHint = Index;

    MmPagedPoolInfo.PagedPoolCommit -= NumberOfPages;
    MmPagedPoolInfo.AllocatedPagedPool -= NumberOfPages;
    MmAllocatedPagedPoolPages -= NumberOfPages;
    MmPagedPoolCommit -= NumberOfPages;

    KeReleaseGuardedMutex(&MmPagedPoolMutex);

    MiReturnCommitment(NumberOfPages);
    MiTrackCommit(MmCommitPagedPool, -(SSIZE_T)NumberOfPages);
    return NumberOfPages;
}

/* PUBLIC INTERFACE **********************************************************/

PVOID
NTAPI
MiAllocatePoolPages(
    _In_ POOL_TYPE PoolType,
    _In_ SIZE_T SizeInBytes)
{
    PFN_NUMBER NumberOfPages;

    NumberOfPages = BYTES_TO_PAGES(SizeInBytes);
    if (NumberOfPages == 0) NumberOfPages = 1;
    if (NumberOfPages > MAXULONG / 2) return NULL;

    //
    // Session pool shares the global pools while there is a single session
    //
    if ((PoolType & BASE_POOL_TYPE_MASK) == PagedPool)
    {
        return MiAllocatePagedPoolPages(NumberOfPages);
    }

    return MiAllocateNonPagedPoolPages(NumberOfPages);
}

ULONG
NTAPI
MiFreePoolPages(
    _In_ PVOID StartingAddress)
{
    ASSERT(PAGE_ALIGN(StartingAddress) == StartingAddress);

    if (MI_IS_NONPAGED_POOL_ADDRESS(StartingAddress))
    {
        return MiFreeNonPagedPoolPages(StartingAddress);
    }

    if (MI_IS_PAGED_POOL_ADDRESS(StartingAddress))
    {
        return MiFreePagedPoolPages(StartingAddress);
    }

    KeBugCheckEx(BAD_POOL_CALLER, 0x42, (ULONG_PTR)StartingAddress, 0, 0);
}

POOL_TYPE
NTAPI
MmDeterminePoolType(
    _In_ PVOID VirtualAddress)
{
    if (MI_IS_NONPAGED_POOL_ADDRESS(VirtualAddress)) return NonPagedPool;
    if (MI_IS_PAGED_POOL_ADDRESS(VirtualAddress)) return PagedPool;
    if (MI_IS_SESSION_ADDRESS(VirtualAddress)) return PagedPoolSession;

    KeBugCheckEx(BAD_POOL_CALLER, 0x42, (ULONG_PTR)VirtualAddress, 0, 0);
}

SIZE_T
NTAPI
MiGetPoolAllocationSize(
    _In_ PVOID StartingAddress)
{
    ULONG Pages;
    KIRQL OldIrql;

    if (MI_IS_NONPAGED_POOL_ADDRESS(StartingAddress))
    {
        OldIrql = KeAcquireQueuedSpinLock(LockQueueMmNonPagedPoolLock);
        Pages = (ULONG)MiPoolPfn(StartingAddress)->u1.PoolAllocationPages;
        KeReleaseQueuedSpinLock(LockQueueMmNonPagedPoolLock, OldIrql);
        return (SIZE_T)Pages << PAGE_SHIFT;
    }

    if (MI_IS_PAGED_POOL_ADDRESS(StartingAddress))
    {
        KeAcquireGuardedMutex(&MmPagedPoolMutex);
        Pages = MiGetPagedPoolAllocationPages(
            (ULONG)(((ULONG_PTR)StartingAddress - (ULONG_PTR)MmPagedPoolStart) >> PAGE_SHIFT));
        KeReleaseGuardedMutex(&MmPagedPoolMutex);
        return (SIZE_T)Pages << PAGE_SHIFT;
    }

    return 0;
}

BOOLEAN
NTAPI
MiIsPoolPageAllocationStart(
    _In_ PVOID StartingAddress)
{
    ULONG Index;

    if (BYTE_OFFSET(StartingAddress)) return FALSE;

    if (MI_IS_NONPAGED_POOL_ADDRESS(StartingAddress))
    {
        if (!RtlCheckBit(&MiNonPagedPoolVaBitMap, MiNonPagedPoolIndex(StartingAddress))) return FALSE;
        return (BOOLEAN)MiPoolPfn(StartingAddress)->u3.e1.StartOfAllocation;
    }

    if (MI_IS_PAGED_POOL_ADDRESS(StartingAddress))
    {
        Index = (ULONG)(((ULONG_PTR)StartingAddress - (ULONG_PTR)MmPagedPoolStart) >> PAGE_SHIFT);
        if (!RtlCheckBit(MmPagedPoolInfo.PagedPoolAllocationMap, Index)) return FALSE;
        return (Index == 0) ||
               !RtlCheckBit(MmPagedPoolInfo.PagedPoolAllocationMap, Index - 1) ||
               RtlCheckBit(MmPagedPoolInfo.EndOfPagedPoolBitmap, Index - 1);
    }

    return FALSE;
}

/* EOF */
