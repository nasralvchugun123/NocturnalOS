/*
* PROJECT:         ReactOS Kernel
* LICENSE:         GPL - See COPYING in the top level directory
* FILE:            ntoskrnl/ex/lookas.c
* PURPOSE:         Lookaside Lists
* PROGRAMMERS:     Alex Ionescu (alex.ionescu@reactos.org)
*/

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS *******************************************************************/

LIST_ENTRY ExpNonPagedLookasideListHead;
KSPIN_LOCK ExpNonPagedLookasideListLock;
LIST_ENTRY ExpPagedLookasideListHead;
KSPIN_LOCK ExpPagedLookasideListLock;
LIST_ENTRY ExSystemLookasideListHead;
LIST_ENTRY ExPoolLookasideListHead;
GENERAL_LOOKASIDE ExpSmallNPagedPoolLookasideLists[NUMBER_POOL_LOOKASIDE_LISTS];
GENERAL_LOOKASIDE ExpSmallPagedPoolLookasideLists[NUMBER_POOL_LOOKASIDE_LISTS];

/* Pool lists of the processors after the first, set up before they start */
static PGENERAL_LOOKASIDE ExpProcessorPoolLookaside[MAXIMUM_PROCESSORS];

#define MINIMUM_LOOKASIDE_DEPTH 4

/* PRIVATE FUNCTIONS *********************************************************/

CODE_SEG("INIT")
VOID
NTAPI
ExInitializeSystemLookasideList(IN PGENERAL_LOOKASIDE List,
                                IN POOL_TYPE Type,
                                IN ULONG Size,
                                IN ULONG Tag,
                                IN USHORT MaximumDepth,
                                IN PLIST_ENTRY ListHead)
{
    /* Initialize the list */
    List->Tag = Tag;
    List->Type = Type;
    List->Size = Size;
    InsertHeadList(ListHead, &List->ListEntry);
    List->MaximumDepth = MaximumDepth;
    List->Depth = 2;
    List->Allocate = ExAllocatePoolWithTag;
    List->Free = ExFreePool;
    InitializeSListHead(&List->ListHead);
    List->TotalAllocates = 0;
    List->AllocateHits = 0;
    List->TotalFrees = 0;
    List->FreeHits = 0;
    List->LastTotalAllocates = 0;
    List->LastAllocateHits = 0;
}

/* Runs on the boot processor at PASSIVE_LEVEL, the new one cannot allocate yet */
CODE_SEG("INIT")
VOID
NTAPI
ExInitProcessorPoolLookaside(
    _In_ ULONG Number)
{
    PGENERAL_LOOKASIDE Lists;
    ULONG i;

    ASSERT(Number != 0 && Number < MAXIMUM_PROCESSORS);

    Lists = ExAllocatePoolWithTag(NonPagedPool,
                                  2 * NUMBER_POOL_LOOKASIDE_LISTS * sizeof(GENERAL_LOOKASIDE),
                                  'looP');
    if (!Lists)
        return;

    for (i = 0; i < NUMBER_POOL_LOOKASIDE_LISTS; i++)
    {
        ExInitializeSystemLookasideList(&Lists[i],
                                        NonPagedPool,
                                        (i + 1) * POOL_BLOCK_SIZE,
                                        'looP',
                                        256,
                                        &ExPoolLookasideListHead);
        ExInitializeSystemLookasideList(&Lists[NUMBER_POOL_LOOKASIDE_LISTS + i],
                                        PagedPool,
                                        (i + 1) * POOL_BLOCK_SIZE,
                                        'looP',
                                        256,
                                        &ExPoolLookasideListHead);
    }

    ExpProcessorPoolLookaside[Number] = Lists;
}

CODE_SEG("INIT")
VOID
NTAPI
ExInitPoolLookasidePointers(VOID)
{
    ULONG i;
    PKPRCB Prcb = KeGetCurrentPrcb();
    PGENERAL_LOOKASIDE Entry, Own;

    /* The shared lists back up the per processor ones */
    Own = ExpProcessorPoolLookaside[Prcb->Number];

    for (i = 0; i < NUMBER_POOL_LOOKASIDE_LISTS; i++)
    {
        Entry = &ExpSmallNPagedPoolLookasideLists[i];
        if (Prcb->Number == 0) InitializeSListHead(&Entry->ListHead);
        Prcb->PPNPagedLookasideList[i].L = Entry;
        Prcb->PPNPagedLookasideList[i].P = Own ? &Own[i] : Entry;

        Entry = &ExpSmallPagedPoolLookasideLists[i];
        if (Prcb->Number == 0) InitializeSListHead(&Entry->ListHead);
        Prcb->PPPagedLookasideList[i].L = Entry;
        Prcb->PPPagedLookasideList[i].P = Own ? &Own[NUMBER_POOL_LOOKASIDE_LISTS + i] : Entry;
    }
}

static
USHORT
ExpComputeLookasideDepth(
    _In_ ULONG Allocates,
    _In_ ULONG Misses,
    _In_ USHORT MaximumDepth,
    _In_ USHORT Depth)
{
    ULONG Ratio, Target = Depth;

    if (Misses > Allocates)
        Misses = Allocates;

    /* Rarely used lists give memory back fast, a low miss rate slowly */
    if (Allocates < 75)
        return (USHORT)((Target > MINIMUM_LOOKASIDE_DEPTH + 10) ? Target - 10 : MINIMUM_LOOKASIDE_DEPTH);

    Ratio = Misses * 1000 / Allocates;
    if (Ratio < 5)
        return (USHORT)((Target > MINIMUM_LOOKASIDE_DEPTH + 1) ? Target - 1 : MINIMUM_LOOKASIDE_DEPTH);

    Target += (Ratio * MaximumDepth) / 2000 + 5;
    return (USHORT)min(Target, MaximumDepth);
}

/* Pool lists count hits, all the others count misses */
static
VOID
ExpScanLookasideList(
    _In_ PLIST_ENTRY ListHead,
    _In_ BOOLEAN CountsHits)
{
    PLIST_ENTRY Entry;
    PGENERAL_LOOKASIDE Lookaside;
    ULONG Allocates, Misses;

    for (Entry = ListHead->Flink; Entry != ListHead; Entry = Entry->Flink)
    {
        Lookaside = CONTAINING_RECORD(Entry, GENERAL_LOOKASIDE, ListEntry);

        Allocates = Lookaside->TotalAllocates - Lookaside->LastTotalAllocates;
        Lookaside->LastTotalAllocates = Lookaside->TotalAllocates;

        Misses = Lookaside->AllocateMisses - Lookaside->LastAllocateMisses;
        Lookaside->LastAllocateMisses = Lookaside->AllocateMisses;
        if (CountsHits)
            Misses = (Misses < Allocates) ? Allocates - Misses : 0;

        Lookaside->Depth = ExpComputeLookasideDepth(Allocates,
                                                    Misses,
                                                    Lookaside->MaximumDepth,
                                                    Lookaside->Depth);
    }
}

/* Called once a second by the balance set manager */
VOID
NTAPI
ExAdjustLookasideDepth(VOID)
{
    KIRQL OldIrql;

    /* These two only change while the system starts, without a lock */
    if (ExpInitializationPhase < 2)
        return;

    ExpScanLookasideList(&ExPoolLookasideListHead, TRUE);
    ExpScanLookasideList(&ExSystemLookasideListHead, FALSE);

    KeAcquireSpinLock(&ExpNonPagedLookasideListLock, &OldIrql);
    ExpScanLookasideList(&ExpNonPagedLookasideListHead, FALSE);
    KeReleaseSpinLock(&ExpNonPagedLookasideListLock, OldIrql);

    KeAcquireSpinLock(&ExpPagedLookasideListLock, &OldIrql);
    ExpScanLookasideList(&ExpPagedLookasideListHead, FALSE);
    KeReleaseSpinLock(&ExpPagedLookasideListLock, OldIrql);
}

CODE_SEG("INIT")
VOID
NTAPI
ExpInitLookasideLists(VOID)
{
    ULONG i;

    /* Initialize locks and lists */
    InitializeListHead(&ExpNonPagedLookasideListHead);
    InitializeListHead(&ExpPagedLookasideListHead);
    InitializeListHead(&ExSystemLookasideListHead);
    InitializeListHead(&ExPoolLookasideListHead);
    KeInitializeSpinLock(&ExpNonPagedLookasideListLock);
    KeInitializeSpinLock(&ExpPagedLookasideListLock);

    /* Initialize the system lookaside lists */
    for (i = 0; i < NUMBER_POOL_LOOKASIDE_LISTS; i++)
    {
        /* Initialize the non-paged list */
        ExInitializeSystemLookasideList(&ExpSmallNPagedPoolLookasideLists[i],
                                        NonPagedPool,
                                        (i + 1) * POOL_BLOCK_SIZE,
                                        'looP',
                                        256,
                                        &ExPoolLookasideListHead);

        /* Initialize the paged list */
        ExInitializeSystemLookasideList(&ExpSmallPagedPoolLookasideLists[i],
                                        PagedPool,
                                        (i + 1) * POOL_BLOCK_SIZE,
                                        'looP',
                                        256,
                                        &ExPoolLookasideListHead);
    }
}

/* PUBLIC FUNCTIONS **********************************************************/

/*
 * @implemented
 */
PVOID
NTAPI
ExiAllocateFromPagedLookasideList(IN PPAGED_LOOKASIDE_LIST Lookaside)
{
    PVOID Entry;

    Lookaside->L.TotalAllocates++;
    Entry = InterlockedPopEntrySList(&Lookaside->L.ListHead);
    if (!Entry)
    {
        Lookaside->L.AllocateMisses++;
        Entry = (Lookaside->L.Allocate)(Lookaside->L.Type,
                                        Lookaside->L.Size,
                                        Lookaside->L.Tag);
    }
    return Entry;
}

/*
 * @implemented
 */
VOID
NTAPI
ExiFreeToPagedLookasideList(IN PPAGED_LOOKASIDE_LIST  Lookaside,
                            IN PVOID  Entry)
{
    Lookaside->L.TotalFrees++;
    if (ExQueryDepthSList(&Lookaside->L.ListHead) >= Lookaside->L.Depth)
    {
        Lookaside->L.FreeMisses++;
        (Lookaside->L.Free)(Entry);
    }
    else
    {
        InterlockedPushEntrySList(&Lookaside->L.ListHead, (PSLIST_ENTRY)Entry);
    }
}

/*
 * @implemented
 */
VOID
NTAPI
ExDeleteNPagedLookasideList(IN PNPAGED_LOOKASIDE_LIST Lookaside)
{
    KIRQL OldIrql;
    PVOID Entry;

    /* Pop all entries off the stack and release their resources */
    for (;;)
    {
        Entry = InterlockedPopEntrySList(&Lookaside->L.ListHead);
        if (!Entry) break;
        (*Lookaside->L.Free)(Entry);
    }

    /* Remove from list */
    KeAcquireSpinLock(&ExpNonPagedLookasideListLock, &OldIrql);
    RemoveEntryList(&Lookaside->L.ListEntry);
    KeReleaseSpinLock(&ExpNonPagedLookasideListLock, OldIrql);
}

/*
 * @implemented
 */
VOID
NTAPI
ExDeletePagedLookasideList(IN PPAGED_LOOKASIDE_LIST Lookaside)
{
    KIRQL OldIrql;
    PVOID Entry;

    /* Pop all entries off the stack and release their resources */
    for (;;)
    {
        Entry = InterlockedPopEntrySList(&Lookaside->L.ListHead);
        if (!Entry) break;
        (*Lookaside->L.Free)(Entry);
    }

    /* Remove from list */
    KeAcquireSpinLock(&ExpPagedLookasideListLock, &OldIrql);
    RemoveEntryList(&Lookaside->L.ListEntry);
    KeReleaseSpinLock(&ExpPagedLookasideListLock, OldIrql);
}

/*
 * @implemented
 */
VOID
NTAPI
ExInitializeNPagedLookasideList(IN PNPAGED_LOOKASIDE_LIST Lookaside,
                                IN PALLOCATE_FUNCTION Allocate OPTIONAL,
                                IN PFREE_FUNCTION Free OPTIONAL,
                                IN ULONG Flags,
                                IN SIZE_T Size,
                                IN ULONG Tag,
                                IN USHORT Depth)
{
    /* Initialize the Header */
    ExInitializeSListHead(&Lookaside->L.ListHead);
    Lookaside->L.TotalAllocates = 0;
    Lookaside->L.AllocateMisses = 0;
    Lookaside->L.TotalFrees = 0;
    Lookaside->L.FreeMisses = 0;
    Lookaside->L.Type = NonPagedPool | Flags;
    Lookaside->L.Tag = Tag;
    Lookaside->L.Size = (ULONG)Size;
    Lookaside->L.Depth = 4;
    Lookaside->L.MaximumDepth = 256;
    Lookaside->L.LastTotalAllocates = 0;
    Lookaside->L.LastAllocateMisses = 0;

    /* Set the Allocate/Free Routines */
    if (Allocate)
    {
        Lookaside->L.Allocate = Allocate;
    }
    else
    {
        Lookaside->L.Allocate = ExAllocatePoolWithTag;
    }

    if (Free)
    {
        Lookaside->L.Free = Free;
    }
    else
    {
        Lookaside->L.Free = ExFreePool;
    }

    /* Insert it into the list */
    ExInterlockedInsertTailList(&ExpNonPagedLookasideListHead,
                                &Lookaside->L.ListEntry,
                                &ExpNonPagedLookasideListLock);
}

/*
 * @implemented
 */
VOID
NTAPI
ExInitializePagedLookasideList(IN PPAGED_LOOKASIDE_LIST Lookaside,
                               IN PALLOCATE_FUNCTION Allocate OPTIONAL,
                               IN PFREE_FUNCTION Free OPTIONAL,
                               IN ULONG Flags,
                               IN SIZE_T Size,
                               IN ULONG Tag,
                               IN USHORT Depth)
{
    /* Initialize the Header */
    ExInitializeSListHead(&Lookaside->L.ListHead);
    Lookaside->L.TotalAllocates = 0;
    Lookaside->L.AllocateMisses = 0;
    Lookaside->L.TotalFrees = 0;
    Lookaside->L.FreeMisses = 0;
    Lookaside->L.Type = PagedPool | Flags;
    Lookaside->L.Tag = Tag;
    Lookaside->L.Size = (ULONG)Size;
    Lookaside->L.Depth = 4;
    Lookaside->L.MaximumDepth = 256;
    Lookaside->L.LastTotalAllocates = 0;
    Lookaside->L.LastAllocateMisses = 0;

    /* Set the Allocate/Free Routines */
    if (Allocate)
    {
        Lookaside->L.Allocate = Allocate;
    }
    else
    {
        Lookaside->L.Allocate = ExAllocatePoolWithTag;
    }

    if (Free)
    {
        Lookaside->L.Free = Free;
    }
    else
    {
        Lookaside->L.Free = ExFreePool;
    }

    /* Insert it into the list */
    ExInterlockedInsertTailList(&ExpPagedLookasideListHead,
                                &Lookaside->L.ListEntry,
                                &ExpPagedLookasideListLock);
}

/* EOF */
