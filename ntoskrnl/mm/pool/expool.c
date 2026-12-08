/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Executive pool block allocator
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "../mi.h"

/*
 * Small blocks (up to POOL_MAX_ALLOC bytes) are carved from pool pages in
 * 16 byte units, each preceded by a POOL_HEADER. A page never holds blocks of
 * two descriptors. Free blocks of two or more units sit on the descriptor's
 * ListHeads[BlockSize]; one unit free blocks are only reachable through their
 * neighbours. Blocks of up to POOL_SMALL_LISTS units are cached per processor
 * on the PRCB lookaside lists and stay "allocated" while cached.
 *
 * Larger requests take whole pages from Mm and are tracked by address in the
 * big page table (tag, size, quota). Those addresses are page aligned, small
 * blocks never are.
 */

/* GLOBALS *******************************************************************/

POOL_DESCRIPTOR NonPagedPoolDescriptor;
PPOOL_DESCRIPTOR ExpPagedPoolDescriptor[POOL_MAXIMUM_PAGED_POOLS + 1];
ULONG ExpNumberOfPagedPools;
ULONG ExpPoolFlags;
ULONG PoolHitTag;

static PPOOL_DESCRIPTOR PoolVector[2];
static ULONG ExpPagedPoolRover;

#define EXP_DEFAULT_PAGED_POOLS             4

//
// PoolType field of an allocated header: base type + 1, plus flags
//
#define POOL_HEADER_TYPE_MASK               0x03
#define POOL_HEADER_QUOTA                   0x08
#define POOL_HEADER_SESSION                 0x20

#define TAG_NONE                            'enoN'
#define TAG_BIG                             ' GIB'

#define POOL_ENTRY(x)                       ((PPOOL_HEADER)((ULONG_PTR)(x) - sizeof(POOL_HEADER)))
#define POOL_FREE_BLOCK(x)                  ((PLIST_ENTRY)((ULONG_PTR)(x) + sizeof(POOL_HEADER)))
#define POOL_BLOCK(x, i)                    ((PPOOL_HEADER)((ULONG_PTR)(x) + ((LONG_PTR)(i) * POOL_BLOCK_SIZE)))
#define POOL_NEXT_BLOCK(x)                  POOL_BLOCK((x), (x)->BlockSize)
#define POOL_PREV_BLOCK(x)                  POOL_BLOCK((x), -((LONG)(x)->PreviousSize))

FORCEINLINE BOOLEAN ExpIsPageEnd(_In_ PVOID Block) { return (PAGE_ALIGN(Block) == Block); }

/* LOCKING *******************************************************************/

FORCEINLINE
KIRQL
ExLockPool(_In_ PPOOL_DESCRIPTOR Descriptor)
{
    if ((Descriptor->PoolType & BASE_POOL_TYPE_MASK) == NonPagedPool)
    {
        return KeAcquireQueuedSpinLock(LockQueueNonPagedPoolLock);
    }

    KeAcquireGuardedMutex(Descriptor->LockAddress);
    return PASSIVE_LEVEL;
}

FORCEINLINE
VOID
ExUnlockPool(_In_ PPOOL_DESCRIPTOR Descriptor, _In_ KIRQL OldIrql)
{
    if ((Descriptor->PoolType & BASE_POOL_TYPE_MASK) == NonPagedPool)
    {
        KeReleaseQueuedSpinLock(LockQueueNonPagedPoolLock, OldIrql);
    }
    else
    {
        KeReleaseGuardedMutex(Descriptor->LockAddress);
    }
}

/* VALIDATION ****************************************************************/

static
VOID
ExpCheckPoolHeader(
    _In_ PPOOL_HEADER Entry)
{
    PPOOL_HEADER Previous, Next;

    if (Entry->BlockSize == 0)
    {
        KeBugCheckEx(BAD_POOL_HEADER, POOL_HEADER_IS_ZERO, (ULONG_PTR)Entry, Entry->Ulong1, 0);
    }

    if (Entry->PreviousSize)
    {
        if (ExpIsPageEnd(Entry))
        {
            KeBugCheckEx(BAD_POOL_HEADER, POOL_HEADER_NOT_ALIGNED, (ULONG_PTR)Entry, Entry->Ulong1, 0);
        }

        Previous = POOL_PREV_BLOCK(Entry);
        if ((PAGE_ALIGN(Previous) != PAGE_ALIGN(Entry)) || (Previous->BlockSize != Entry->PreviousSize))
        {
            KeBugCheckEx(BAD_POOL_HEADER,
                         POOL_ENTRIES_NOT_ALIGNED_PREVIOUS,
                         (ULONG_PTR)Previous,
                         __LINE__,
                         (ULONG_PTR)Entry);
        }
    }
    else if (!ExpIsPageEnd(Entry))
    {
        KeBugCheckEx(BAD_POOL_HEADER, POOL_HEADER_NOT_ALIGNED, (ULONG_PTR)Entry, Entry->Ulong1, 1);
    }

    Next = POOL_NEXT_BLOCK(Entry);
    if (!ExpIsPageEnd(Next))
    {
        if (PAGE_ALIGN(Next) != PAGE_ALIGN(Entry) || (Next->PreviousSize != Entry->BlockSize))
        {
            KeBugCheckEx(BAD_POOL_HEADER,
                         POOL_ENTRIES_NOT_ALIGNED_NEXT,
                         (ULONG_PTR)Next,
                         __LINE__,
                         (ULONG_PTR)Entry);
        }
    }
}

FORCEINLINE
VOID
ExpCheckListEntry(
    _In_ PLIST_ENTRY ListEntry)
{
    if ((ListEntry->Flink->Blink != ListEntry) || (ListEntry->Blink->Flink != ListEntry))
    {
        KeBugCheckEx(BAD_POOL_HEADER,
                     POOL_CORRUPTED_LIST,
                     (ULONG_PTR)ListEntry,
                     (ULONG_PTR)ListEntry->Flink,
                     (ULONG_PTR)ListEntry->Blink);
    }
}

FORCEINLINE
VOID
ExpRemoveFreeBlock(
    _In_ PPOOL_HEADER Entry)
{
    PLIST_ENTRY ListEntry;

    if (Entry->BlockSize == 1) return;

    ListEntry = POOL_FREE_BLOCK(Entry);
    ExpCheckListEntry(ListEntry);
    RemoveEntryList(ListEntry);
}

FORCEINLINE
VOID
ExpInsertFreeBlock(
    _In_ PPOOL_DESCRIPTOR Descriptor,
    _In_ PPOOL_HEADER Entry)
{
    if (Entry->BlockSize == 1) return;

    ExpCheckListEntry(&Descriptor->ListHeads[Entry->BlockSize]);
    InsertHeadList(&Descriptor->ListHeads[Entry->BlockSize], POOL_FREE_BLOCK(Entry));
}

static
VOID
ExpCheckPoolIrql(
    _In_ POOL_TYPE PoolType,
    _In_ SIZE_T NumberOfBytes,
    _In_opt_ PVOID Entry)
{
    KIRQL Irql = KeGetCurrentIrql();

    if ((PoolType & BASE_POOL_TYPE_MASK) == PagedPool)
    {
        if (Irql > APC_LEVEL)
        {
            KeBugCheckEx(BAD_POOL_CALLER,
                         Entry ? POOL_FREE_IRQL_INVALID : POOL_ALLOC_IRQL_INVALID,
                         Irql,
                         PoolType,
                         Entry ? (ULONG_PTR)Entry : NumberOfBytes);
        }
    }
    else if (Irql > DISPATCH_LEVEL)
    {
        KeBugCheckEx(BAD_POOL_CALLER,
                     Entry ? POOL_FREE_IRQL_INVALID : POOL_ALLOC_IRQL_INVALID,
                     Irql,
                     PoolType,
                     Entry ? (ULONG_PTR)Entry : NumberOfBytes);
    }
}

/* DESCRIPTORS ***************************************************************/

static
VOID
ExInitializePoolDescriptor(
    _In_ PPOOL_DESCRIPTOR Descriptor,
    _In_ POOL_TYPE PoolType,
    _In_ ULONG PoolIndex,
    _In_ ULONG Threshold,
    _In_opt_ PVOID PoolLock)
{
    ULONG i;

    RtlZeroMemory(Descriptor, sizeof(*Descriptor));
    Descriptor->PoolType = PoolType;
    Descriptor->PoolIndex = PoolIndex;
    Descriptor->Threshold = Threshold;
    Descriptor->LockAddress = PoolLock;

    for (i = 0; i < POOL_LISTS_PER_PAGE; i++)
    {
        InitializeListHead(&Descriptor->ListHeads[i]);
    }
}

CODE_SEG("INIT")
VOID
NTAPI
InitializePool(
    _In_ POOL_TYPE PoolType,
    _In_ ULONG Threshold)
{
    PUCHAR Buffer;
    PKGUARDED_MUTEX Mutex;
    PPOOL_DESCRIPTOR Descriptor;
    ULONG i;

    if (PoolType == NonPagedPool)
    {
        ExpInitializePoolTracking();

        ExInitializePoolDescriptor(&NonPagedPoolDescriptor, NonPagedPool, 0, Threshold, NULL);
        PoolVector[NonPagedPool] = &NonPagedPoolDescriptor;
        return;
    }

    ASSERT(PoolType == PagedPool);

    //
    // Several paged pools so that threads on different processors rarely
    // wait on each other's mutex
    //
    ExpNumberOfPagedPools = EXP_DEFAULT_PAGED_POOLS;

    Buffer = ExAllocatePoolWithTag(NonPagedPool,
                                   ExpNumberOfPagedPools * (sizeof(POOL_DESCRIPTOR) + sizeof(KGUARDED_MUTEX)),
                                   'looP');
    if (!Buffer) KeBugCheckEx(MUST_SUCCEED_POOL_EMPTY, sizeof(POOL_DESCRIPTOR), 0, 0, 0);

    Mutex = (PKGUARDED_MUTEX)(Buffer + ExpNumberOfPagedPools * sizeof(POOL_DESCRIPTOR));
    for (i = 0; i < ExpNumberOfPagedPools; i++)
    {
        Descriptor = (PPOOL_DESCRIPTOR)(Buffer + i * sizeof(POOL_DESCRIPTOR));
        KeInitializeGuardedMutex(&Mutex[i]);
        ExInitializePoolDescriptor(Descriptor, PagedPool, i, Threshold, &Mutex[i]);
        ExpPagedPoolDescriptor[i] = Descriptor;
    }

    PoolVector[PagedPool] = ExpPagedPoolDescriptor[0];
}

FORCEINLINE
PPOOL_DESCRIPTOR
ExpSelectPagedPool(VOID)
{
    ULONG Index;

    if (ExpNumberOfPagedPools <= 1) return ExpPagedPoolDescriptor[0];

    Index = (KeGetCurrentProcessorNumber() + ExpPagedPoolRover++) % ExpNumberOfPagedPools;
    return ExpPagedPoolDescriptor[Index];
}

/* SMALL BLOCKS **************************************************************/

static
PPOOL_HEADER
ExpAllocateSmallBlock(
    _In_ PPOOL_DESCRIPTOR Descriptor,
    _In_ POOL_TYPE PoolType,
    _In_ ULONG BlockSize)
{
    PLIST_ENTRY ListHead;
    PPOOL_HEADER Entry, Fragment, Next;
    ULONG Remainder;
    KIRQL OldIrql;

    OldIrql = ExLockPool(Descriptor);

    for (ListHead = &Descriptor->ListHeads[BlockSize];
         ListHead < &Descriptor->ListHeads[POOL_LISTS_PER_PAGE];
         ListHead++)
    {
        if (IsListEmpty(ListHead)) continue;

        ExpCheckListEntry(ListHead);
        Entry = POOL_ENTRY(ListHead->Flink);
        ExpCheckPoolHeader(Entry);
        if ((Entry->PoolType != 0) || (Entry->BlockSize != (ListHead - Descriptor->ListHeads)))
        {
            KeBugCheckEx(BAD_POOL_HEADER, POOL_CORRUPTED_LIST, (ULONG_PTR)Entry, Entry->Ulong1, 2);
        }
        ExpRemoveFreeBlock(Entry);

        //
        // Split: the allocation keeps the front, the rest stays free
        //
        Remainder = Entry->BlockSize - BlockSize;
        if (Remainder)
        {
            Fragment = POOL_BLOCK(Entry, BlockSize);
            Fragment->Ulong1 = 0;
            Fragment->PreviousSize = (USHORT)BlockSize;
            Fragment->BlockSize = (USHORT)Remainder;
            Fragment->PoolIndex = Entry->PoolIndex;
            Fragment->PoolType = 0;
            Fragment->PoolTag = 0;

            Next = POOL_NEXT_BLOCK(Fragment);
            if (!ExpIsPageEnd(Next)) Next->PreviousSize = (USHORT)Remainder;

            Entry->BlockSize = (USHORT)BlockSize;
            ExpInsertFreeBlock(Descriptor, Fragment);
        }

        Descriptor->RunningAllocs++;
        Descriptor->TotalBytes += (SIZE_T)BlockSize * POOL_BLOCK_SIZE;
        ExUnlockPool(Descriptor, OldIrql);
        return Entry;
    }

    ExUnlockPool(Descriptor, OldIrql);

    //
    // Nothing free: a new page for this descriptor
    //
    Entry = MiAllocatePoolPages(PoolType, PAGE_SIZE);
    if (!Entry) return NULL;

    Entry->Ulong1 = 0;
    Entry->PreviousSize = 0;
    Entry->BlockSize = (USHORT)BlockSize;
    Entry->PoolIndex = (USHORT)Descriptor->PoolIndex;
    Entry->PoolTag = 0;

    Fragment = NULL;
    Remainder = POOL_LISTS_PER_PAGE - BlockSize;
    if (Remainder)
    {
        Fragment = POOL_BLOCK(Entry, BlockSize);
        Fragment->Ulong1 = 0;
        Fragment->PreviousSize = (USHORT)BlockSize;
        Fragment->BlockSize = (USHORT)Remainder;
        Fragment->PoolIndex = (USHORT)Descriptor->PoolIndex;
        Fragment->PoolType = 0;
        Fragment->PoolTag = 0;
    }

    OldIrql = ExLockPool(Descriptor);
    if (Fragment) ExpInsertFreeBlock(Descriptor, Fragment);
    Descriptor->TotalPages++;
    Descriptor->RunningAllocs++;
    Descriptor->TotalBytes += (SIZE_T)BlockSize * POOL_BLOCK_SIZE;
    ExUnlockPool(Descriptor, OldIrql);

    return Entry;
}

static
VOID
ExpFreeSmallBlock(
    _In_ PPOOL_DESCRIPTOR Descriptor,
    _In_ PPOOL_HEADER Entry)
{
    PPOOL_HEADER Next, Previous;
    ULONG BlockSize;
    KIRQL OldIrql;

    OldIrql = ExLockPool(Descriptor);

    ExpCheckPoolHeader(Entry);

    Descriptor->RunningDeAllocs++;
    Descriptor->TotalBytes -= (SIZE_T)Entry->BlockSize * POOL_BLOCK_SIZE;

    Entry->PoolType = 0;
    BlockSize = Entry->BlockSize;

    //
    // Merge with the following block
    //
    Next = POOL_NEXT_BLOCK(Entry);
    if (!ExpIsPageEnd(Next) && (Next->PoolType == 0))
    {
        ExpRemoveFreeBlock(Next);
        BlockSize += Next->BlockSize;
    }

    //
    // Merge with the preceding block
    //
    if (Entry->PreviousSize)
    {
        Previous = POOL_PREV_BLOCK(Entry);
        if (Previous->PoolType == 0)
        {
            ExpRemoveFreeBlock(Previous);
            BlockSize += Previous->BlockSize;
            Entry = Previous;
        }
    }

    //
    // A whole free page goes back to Mm
    //
    if (BlockSize == POOL_LISTS_PER_PAGE)
    {
        ASSERT(ExpIsPageEnd(Entry));
        Descriptor->TotalPages--;
        ExUnlockPool(Descriptor, OldIrql);

        MiFreePoolPages(Entry);
        return;
    }

    Entry->BlockSize = (USHORT)BlockSize;
    Next = POOL_NEXT_BLOCK(Entry);
    if (!ExpIsPageEnd(Next)) Next->PreviousSize = (USHORT)BlockSize;

    ExpInsertFreeBlock(Descriptor, Entry);
    ExUnlockPool(Descriptor, OldIrql);
}

/* LOOKASIDE LISTS ***********************************************************/

FORCEINLINE
PGENERAL_LOOKASIDE
ExpPoolLookaside(
    _In_ POOL_TYPE BaseType,
    _In_ ULONG BlockSize,
    _In_ BOOLEAN PerProcessor)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    PGENERAL_LOOKASIDE Lookaside;

    if (BaseType == PagedPool)
    {
        Lookaside = PerProcessor ? Prcb->PPPagedLookasideList[BlockSize - 1].P
                                 : Prcb->PPPagedLookasideList[BlockSize - 1].L;
    }
    else
    {
        Lookaside = PerProcessor ? Prcb->PPNPagedLookasideList[BlockSize - 1].P
                                 : Prcb->PPNPagedLookasideList[BlockSize - 1].L;
    }

    return Lookaside;
}

static
PPOOL_HEADER
ExpAllocateFromLookaside(
    _In_ POOL_TYPE BaseType,
    _In_ ULONG BlockSize)
{
    PGENERAL_LOOKASIDE Lookaside;
    PVOID Block;

    Lookaside = ExpPoolLookaside(BaseType, BlockSize, TRUE);
    if (!Lookaside) return NULL;

    Lookaside->TotalAllocates++;
    Block = InterlockedPopEntrySList(&Lookaside->ListHead);
    if (!Block)
    {
        Lookaside = ExpPoolLookaside(BaseType, BlockSize, FALSE);
        Lookaside->TotalAllocates++;
        Block = InterlockedPopEntrySList(&Lookaside->ListHead);
    }

    if (!Block) return NULL;

    //
    // Pool lists count hits in AllocateHits
    //
    Lookaside->AllocateHits++;
    return POOL_ENTRY(Block);
}

static
BOOLEAN
ExpFreeToLookaside(
    _In_ POOL_TYPE BaseType,
    _In_ PPOOL_HEADER Entry)
{
    PGENERAL_LOOKASIDE Lookaside;
    ULONG BlockSize = Entry->BlockSize;

    Lookaside = ExpPoolLookaside(BaseType, BlockSize, TRUE);
    if (!Lookaside) return FALSE;

    Lookaside->TotalFrees++;
    if (ExQueryDepthSList(&Lookaside->ListHead) < Lookaside->Depth)
    {
        Lookaside->FreeHits++;
        InterlockedPushEntrySList(&Lookaside->ListHead, (PSLIST_ENTRY)(Entry + 1));
        return TRUE;
    }

    Lookaside = ExpPoolLookaside(BaseType, BlockSize, FALSE);
    Lookaside->TotalFrees++;
    if (ExQueryDepthSList(&Lookaside->ListHead) < Lookaside->Depth)
    {
        Lookaside->FreeHits++;
        InterlockedPushEntrySList(&Lookaside->ListHead, (PSLIST_ENTRY)(Entry + 1));
        return TRUE;
    }

    return FALSE;
}

/* ALLOCATION ****************************************************************/

static
PVOID
ExpAllocatePool(
    _In_ POOL_TYPE PoolType,
    _In_ SIZE_T NumberOfBytes,
    _In_ ULONG Tag,
    _In_opt_ PEPROCESS QuotaProcess)
{
    POOL_TYPE BaseType = PoolType & BASE_POOL_TYPE_MASK;
    PPOOL_DESCRIPTOR Descriptor;
    PPOOL_HEADER Entry;
    ULONG BlockSize;
    PFN_NUMBER Pages;
    PVOID Va;

    ExpCheckPoolIrql(PoolType, NumberOfBytes, NULL);

    Tag &= ~PROTECTED_POOL;
    if (Tag == 0) Tag = TAG_NONE;
    if (PoolHitTag && (Tag == PoolHitTag)) DbgBreakPoint();

    //
    // Pages: anything that does not fit a pool page, and cache aligned
    // requests (page alignment is cache alignment)
    //
    if ((NumberOfBytes > POOL_MAX_ALLOC) || (PoolType & CACHE_ALIGNED_POOL_MASK))
    {
        Va = MiAllocatePoolPages(BaseType, NumberOfBytes);
        if (!Va) return NULL;

        Pages = BYTES_TO_PAGES(NumberOfBytes);
        if (Pages == 0) Pages = 1;

        if (!ExpAddTagForBigPages(Va, Tag, (ULONG)Pages, BaseType, QuotaProcess))
        {
            Tag = TAG_BIG;
        }

        Descriptor = (BaseType == PagedPool) ? ExpPagedPoolDescriptor[0] : &NonPagedPoolDescriptor;
        InterlockedIncrement(&Descriptor->RunningAllocs);
        InterlockedExchangeAdd(&Descriptor->TotalBigPages, (LONG)Pages);
        InterlockedExchangeAddSizeT(&Descriptor->TotalBytes, Pages << PAGE_SHIFT);

        ExpInsertPoolTracker(Tag, Pages << PAGE_SHIFT, BaseType);
        return Va;
    }

    if (NumberOfBytes == 0) NumberOfBytes = 1;
    BlockSize = (ULONG)((NumberOfBytes + sizeof(POOL_HEADER) + (POOL_BLOCK_SIZE - 1)) / POOL_BLOCK_SIZE);
    ASSERT(BlockSize < POOL_LISTS_PER_PAGE);

    Entry = NULL;
    if (BlockSize <= POOL_SMALL_LISTS)
    {
        Entry = ExpAllocateFromLookaside(BaseType, BlockSize);
        if (Entry) ASSERT(Entry->BlockSize == BlockSize);
    }

    if (!Entry)
    {
        Descriptor = (BaseType == PagedPool) ? ExpSelectPagedPool() : &NonPagedPoolDescriptor;
        Entry = ExpAllocateSmallBlock(Descriptor, BaseType, BlockSize);
        if (!Entry) return NULL;
    }

    Entry->PoolType = (UCHAR)((BaseType + 1) | (QuotaProcess ? POOL_HEADER_QUOTA : 0));
    Entry->PoolTag = Tag;
    Entry->ProcessBilled = QuotaProcess;

    ExpInsertPoolTracker(Tag, (SIZE_T)BlockSize * POOL_BLOCK_SIZE, BaseType);
    return Entry + 1;
}

static
PVOID
ExpHandleAllocationFailure(
    _In_ POOL_TYPE PoolType,
    _In_ SIZE_T NumberOfBytes,
    _In_ ULONG Tag)
{
    if (PoolType & MUST_SUCCEED_POOL_MASK)
    {
        KeBugCheckEx(MUST_SUCCEED_POOL_EMPTY, NumberOfBytes, MmAllocatedNonPagedPoolPages, Tag, 0);
    }

    if (PoolType & POOL_RAISE_IF_ALLOCATION_FAILURE)
    {
        ExRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);
    }

    DPRINT1("Pool: %Iu bytes of %s pool for '%.4s' failed\n",
            NumberOfBytes,
            (PoolType & BASE_POOL_TYPE_MASK) ? "paged" : "nonpaged",
            (PCHAR)&Tag);
    return NULL;
}

PVOID
NTAPI
ExAllocatePoolWithTag(
    _In_ POOL_TYPE PoolType,
    _In_ SIZE_T NumberOfBytes,
    _In_ ULONG Tag)
{
    PVOID Block;

    Block = ExpAllocatePool(PoolType, NumberOfBytes, Tag, NULL);
    if (!Block) return ExpHandleAllocationFailure(PoolType, NumberOfBytes, Tag);
    return Block;
}

PVOID
NTAPI
ExAllocatePool(
    _In_ POOL_TYPE PoolType,
    _In_ SIZE_T NumberOfBytes)
{
    return ExAllocatePoolWithTag(PoolType, NumberOfBytes, TAG_NONE);
}

PVOID
NTAPI
ExAllocatePoolWithTagPriority(
    _In_ POOL_TYPE PoolType,
    _In_ SIZE_T NumberOfBytes,
    _In_ ULONG Tag,
    _In_ EX_POOL_PRIORITY Priority)
{
    PFN_NUMBER Needed;

    //
    // Low priority requests fail early when memory is tight; normal ones
    // only when it is critical. High priority ones always try.
    //
    if ((Priority < HighPoolPriority) && (MiPhase >= 1))
    {
        Needed = (Priority < NormalPoolPriority) ? MmPlentyFreePages : MmMinimumFreePages;
        if (MmAvailablePages < Needed) return NULL;
    }

    return ExpAllocatePool(PoolType, NumberOfBytes, Tag, NULL);
}

PVOID
NTAPI
ExAllocatePoolWithQuotaTag(
    _In_ POOL_TYPE PoolType,
    _In_ SIZE_T NumberOfBytes,
    _In_ ULONG Tag)
{
    PEPROCESS Process = PsGetCurrentProcess();
    BOOLEAN Raise = !(PoolType & POOL_QUOTA_FAIL_INSTEAD_OF_RAISE);
    POOL_TYPE BaseType = PoolType & BASE_POOL_TYPE_MASK;
    SIZE_T Charge;
    NTSTATUS Status;
    PVOID Block;

    PoolType &= ~POOL_QUOTA_FAIL_INSTEAD_OF_RAISE;

    //
    // The system process does not pay quota
    //
    if ((Process == PsInitialSystemProcess) || (Process == PsIdleProcess) || !Process)
    {
        Block = ExpAllocatePool(PoolType, NumberOfBytes, Tag, NULL);
        if (!Block && Raise) ExRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);
        return Block;
    }

    if ((NumberOfBytes > POOL_MAX_ALLOC) || (PoolType & CACHE_ALIGNED_POOL_MASK))
    {
        Charge = ROUND_TO_PAGES(max(NumberOfBytes, 1));
    }
    else
    {
        Charge = ALIGN_UP_BY(max(NumberOfBytes, 1) + sizeof(POOL_HEADER), POOL_BLOCK_SIZE);
    }

    Status = PsChargeProcessPoolQuota(Process, BaseType, Charge);
    if (!NT_SUCCESS(Status))
    {
        if (Raise) ExRaiseStatus(Status);
        return NULL;
    }

    ObReferenceObject(Process);

    Block = ExpAllocatePool(PoolType, NumberOfBytes, Tag, Process);
    if (!Block)
    {
        PsReturnPoolQuota(Process, BaseType, Charge);
        ObDereferenceObject(Process);
        if (Raise) ExRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);
        return NULL;
    }

    return Block;
}

PVOID
NTAPI
ExAllocatePoolWithQuota(
    _In_ POOL_TYPE PoolType,
    _In_ SIZE_T NumberOfBytes)
{
    return ExAllocatePoolWithQuotaTag(PoolType, NumberOfBytes, TAG_NONE);
}

/* FREEING *******************************************************************/

static
VOID
ExpReturnBlockQuota(
    _In_ PPOOL_HEADER Entry)
{
    PEPROCESS Process;

    if (!(Entry->PoolType & POOL_HEADER_QUOTA)) return;

    Process = Entry->ProcessBilled;
    Entry->PoolType &= ~POOL_HEADER_QUOTA;
    Entry->ProcessBilled = NULL;

    if (!Process) return;

    if (((ULONG_PTR)Process < (ULONG_PTR)MmSystemRangeStart) ||
        (Process->Pcb.Header.Type != ProcessObject))
    {
        KeBugCheckEx(BAD_POOL_CALLER,
                     POOL_BILLED_PROCESS_INVALID,
                     (ULONG_PTR)(Entry + 1),
                     Entry->PoolTag,
                     (ULONG_PTR)Process);
    }

    PsReturnPoolQuota(Process,
                      (Entry->PoolType & POOL_HEADER_TYPE_MASK) - 1,
                      (SIZE_T)Entry->BlockSize * POOL_BLOCK_SIZE);
    ObDereferenceObject(Process);
}

VOID
NTAPI
ExFreePoolWithTag(
    _In_ PVOID P,
    _In_ ULONG TagToFree)
{
    PPOOL_HEADER Entry;
    POOL_TYPE BaseType;
    PPOOL_DESCRIPTOR Descriptor;
    ULONG_PTR Pages;
    ULONG Tag;
    PEPROCESS Process;

    if (!P) KeBugCheckEx(BAD_POOL_CALLER, POOL_ENTRY_NOT_ALLOCATED, 0, 0, 0);

    TagToFree &= ~PROTECTED_POOL;

    //
    // Page aligned: a big allocation
    //
    if (PAGE_ALIGN(P) == P)
    {
        BaseType = MmDeterminePoolType(P) & BASE_POOL_TYPE_MASK;
        ExpCheckPoolIrql(BaseType, 0, P);

        Tag = ExpFindAndRemoveTagBigPages(P, &Pages, BaseType, (PVOID *)&Process);
        if (!Tag)
        {
            Tag = TAG_BIG;
            Pages = 0;
            Process = NULL;
        }

        if (TagToFree && (Tag != TAG_BIG) && (Tag != TagToFree))
        {
            KeBugCheckEx(BAD_POOL_CALLER, 0x0A, (ULONG_PTR)P, Tag, TagToFree);
        }

        Pages = MiFreePoolPages(P);

        if (Process)
        {
            PsReturnPoolQuota(Process, BaseType, Pages << PAGE_SHIFT);
            ObDereferenceObject(Process);
        }

        Descriptor = (BaseType == PagedPool) ? ExpPagedPoolDescriptor[0] : &NonPagedPoolDescriptor;
        InterlockedIncrement(&Descriptor->RunningDeAllocs);
        InterlockedExchangeAdd(&Descriptor->TotalBigPages, -(LONG)Pages);
        InterlockedExchangeAddSizeT(&Descriptor->TotalBytes, (SIZE_T)0 - (Pages << PAGE_SHIFT));

        ExpRemovePoolTracker(Tag, Pages << PAGE_SHIFT, BaseType);
        return;
    }

    Entry = POOL_ENTRY(P);

    if ((Entry->PoolType & POOL_HEADER_TYPE_MASK) == 0)
    {
        KeBugCheckEx(BAD_POOL_CALLER, POOL_ENTRY_ALREADY_FREE, (ULONG_PTR)P, Entry->Ulong1, Entry->PoolTag);
    }

    BaseType = (Entry->PoolType & POOL_HEADER_TYPE_MASK) - 1;
    ExpCheckPoolIrql(BaseType, 0, P);
    ExpCheckPoolHeader(Entry);

    Tag = Entry->PoolTag;
    if (TagToFree && (Tag != TagToFree))
    {
        KeBugCheckEx(BAD_POOL_CALLER, 0x0A, (ULONG_PTR)P, Tag, TagToFree);
    }

    ExpRemovePoolTracker(Tag, (SIZE_T)Entry->BlockSize * POOL_BLOCK_SIZE, BaseType);
    ExpReturnBlockQuota(Entry);

    if ((Entry->BlockSize <= POOL_SMALL_LISTS) && ExpFreeToLookaside(BaseType, Entry)) return;

    if (BaseType == PagedPool)
    {
        if (Entry->PoolIndex >= ExpNumberOfPagedPools)
        {
            KeBugCheckEx(BAD_POOL_HEADER, POOL_SIZE_OR_INDEX_MISMATCH, (ULONG_PTR)Entry, Entry->Ulong1, 0);
        }
        Descriptor = ExpPagedPoolDescriptor[Entry->PoolIndex];
    }
    else
    {
        Descriptor = &NonPagedPoolDescriptor;
    }

    ExpFreeSmallBlock(Descriptor, Entry);
}

VOID
NTAPI
ExFreePool(
    _In_ PVOID P)
{
    ExFreePoolWithTag(P, 0);
}

/* QUOTA AND QUERIES *********************************************************/

VOID
NTAPI
ExReturnPoolQuota(
    _In_ PVOID P)
{
    PEPROCESS Process;
    POOL_TYPE BaseType;
    SIZE_T Size;

    if (PAGE_ALIGN(P) == P)
    {
        Process = ExpGetBigPageQuotaObject(P, TRUE);
        if (Process)
        {
            BaseType = MmDeterminePoolType(P) & BASE_POOL_TYPE_MASK;
            Size = MiGetPoolAllocationSize(P);
            PsReturnPoolQuota(Process, BaseType, Size);
            ObDereferenceObject(Process);
        }
        return;
    }

    ExpReturnBlockQuota(POOL_ENTRY(P));
}

SIZE_T
NTAPI
ExQueryPoolBlockSize(
    _In_ PVOID PoolBlock,
    _Out_ PBOOLEAN QuotaCharged)
{
    PPOOL_HEADER Entry;

    if (PAGE_ALIGN(PoolBlock) == PoolBlock)
    {
        *QuotaCharged = (ExpGetBigPageQuotaObject(PoolBlock, FALSE) != NULL);
        return MiGetPoolAllocationSize(PoolBlock);
    }

    Entry = POOL_ENTRY(PoolBlock);
    *QuotaCharged = (Entry->PoolType & POOL_HEADER_QUOTA) ? TRUE : FALSE;
    return ((SIZE_T)Entry->BlockSize * POOL_BLOCK_SIZE) - sizeof(POOL_HEADER);
}

VOID
NTAPI
ExQueryPoolUsage(
    _Out_ PULONG PagedPoolPages,
    _Out_ PULONG NonPagedPoolPages,
    _Out_ PULONG PagedPoolAllocs,
    _Out_ PULONG PagedPoolFrees,
    _Out_ PULONG PagedPoolLookasideHits,
    _Out_ PULONG NonPagedPoolAllocs,
    _Out_ PULONG NonPagedPoolFrees,
    _Out_ PULONG NonPagedPoolLookasideHits)
{
    PPOOL_DESCRIPTOR Descriptor;
    PLIST_ENTRY NextEntry;
    PGENERAL_LOOKASIDE Lookaside;
    ULONG i;

    *PagedPoolPages = 0;
    *PagedPoolAllocs = 0;
    *PagedPoolFrees = 0;
    *PagedPoolLookasideHits = 0;
    *NonPagedPoolLookasideHits = 0;

    for (i = 0; i < ExpNumberOfPagedPools; i++)
    {
        Descriptor = ExpPagedPoolDescriptor[i];
        *PagedPoolPages += Descriptor->TotalPages + Descriptor->TotalBigPages;
        *PagedPoolAllocs += Descriptor->RunningAllocs;
        *PagedPoolFrees += Descriptor->RunningDeAllocs;
    }

    *NonPagedPoolPages = NonPagedPoolDescriptor.TotalPages + NonPagedPoolDescriptor.TotalBigPages;
    *NonPagedPoolAllocs = NonPagedPoolDescriptor.RunningAllocs;
    *NonPagedPoolFrees = NonPagedPoolDescriptor.RunningDeAllocs;

    //
    // Per-processor pool lookasides are on the pool lookaside list; the
    // shared ones are per pool type in the first processor's PRCB
    //
    for (NextEntry = ExPoolLookasideListHead.Flink;
         NextEntry && (NextEntry != &ExPoolLookasideListHead);
         NextEntry = NextEntry->Flink)
    {
        Lookaside = CONTAINING_RECORD(NextEntry, GENERAL_LOOKASIDE, ListEntry);
        if ((Lookaside->Type & BASE_POOL_TYPE_MASK) == PagedPool)
        {
            *PagedPoolLookasideHits += Lookaside->AllocateHits;
        }
        else
        {
            *NonPagedPoolLookasideHits += Lookaside->AllocateHits;
        }
    }
}

/* EOF */
