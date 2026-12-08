/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Physical page lists and frame allocation
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * Zeroed and free pages live only on their per-color lists; the global
 * zeroed/free list heads just carry the totals. Standby pages are kept on
 * eight priority lists in FIFO order, the global standby head carries the
 * total. Modified, modified-no-write and bad pages are on their global lists.
 *
 * MmAvailablePages = zeroed + free + standby, always under the PFN lock.
 */

/* AVAILABLE PAGE NOTIFICATIONS **********************************************/

VOID
NTAPI
MiSignalAvailablePages(VOID)
{
    PFN_NUMBER Available = MmAvailablePages;

    if (Available > MmMinimumFreePages)
    {
        KeSetEvent(&MmAvailablePagesEvent, IO_NO_INCREMENT, FALSE);
    }
    else
    {
        KeClearEvent(&MmAvailablePagesEvent);
    }

    if (MiLowMemoryEvent)
    {
        if (Available <= MmLowMemoryThresholdPages) KeSetEvent(MiLowMemoryEvent, IO_NO_INCREMENT, FALSE);
        else KeClearEvent(MiLowMemoryEvent);
    }

    if (MiHighMemoryEvent)
    {
        if (Available >= MmHighMemoryThresholdPages) KeSetEvent(MiHighMemoryEvent, IO_NO_INCREMENT, FALSE);
        else KeClearEvent(MiHighMemoryEvent);
    }
}

FORCEINLINE
VOID
MiAvailablePagesIncreased(VOID)
{
    PFN_NUMBER Available = ++MmAvailablePages;

    //
    // Only threshold crossings are interesting
    //
    if ((Available == MmMinimumFreePages + 1) ||
        (Available == MmLowMemoryThresholdPages + 1) ||
        (Available == MmHighMemoryThresholdPages))
    {
        MiSignalAvailablePages();
    }
}

FORCEINLINE
VOID
MiAvailablePagesDecreased(VOID)
{
    PFN_NUMBER Available;

    ASSERT(MmAvailablePages != 0);
    Available = --MmAvailablePages;

    if ((Available == MmMinimumFreePages) ||
        (Available == MmLowMemoryThresholdPages) ||
        (Available == MmHighMemoryThresholdPages - 1))
    {
        MiSignalAvailablePages();
    }

    //
    // Running low: get the writers and the trimmer going
    //
    if (Available == MmPlentyFreePages)
    {
        KeSetEvent(&MmWorkingSetManagerEvent, IO_NO_INCREMENT, FALSE);
    }
}

/* COLORED LISTS *************************************************************/

FORCEINLINE
PMMPFNLIST
MiColoredListHead(_In_ MMLISTS ListName)
{
    return (ListName == ZeroedPageList) ? &MmZeroedPageListHead : &MmFreePageListHead;
}

static
VOID
MiInsertPageInColoredList(
    _In_ MMLISTS ListName,
    _In_ PFN_NUMBER PageFrameIndex)
{
    PMMPFN Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
    PMMCOLOR_TABLES ColorTable;

    MI_ASSERT_PFN_LOCK_HELD();
    ASSERT(Pfn1->u3.e2.ReferenceCount == 0);

    ColorTable = &MmFreePagesByColor[ListName][MI_GET_COLOR_FROM_PFN(PageFrameIndex)];

    //
    // Most recently freed pages go first: their cache lines are warm
    //
    Pfn1->u1.Flink = ColorTable->Flink;
    Pfn1->u2.Blink = MM_EMPTY_LIST;
    if (ColorTable->Flink != MM_EMPTY_LIST)
    {
        MI_PFN_ELEMENT(ColorTable->Flink)->u2.Blink = PageFrameIndex;
    }
    else
    {
        ColorTable->Blink = PageFrameIndex;
    }
    ColorTable->Flink = PageFrameIndex;
    ColorTable->Count++;

    Pfn1->u3.e1.PageLocation = ListName;
    Pfn1->u3.e1.Modified = 0;
    Pfn1->u3.e1.ReadInProgress = 0;
    Pfn1->u3.e1.WriteInProgress = 0;
    Pfn1->u3.e1.PrototypePte = 0;
    Pfn1->u3.e1.StartOfAllocation = 0;
    Pfn1->u3.e1.EndOfAllocation = 0;
    Pfn1->u3.e1.LockedDown = 0;
    Pfn1->u4.PoolFree = 0;

    MiColoredListHead(ListName)->Total++;
    MiAvailablePagesIncreased();
}

static
VOID
MiUnlinkPageFromColoredList(
    _In_ PMMPFN Pfn1)
{
    PFN_NUMBER PageFrameIndex = MI_PFN_INDEX(Pfn1);
    MMLISTS ListName = (MMLISTS)Pfn1->u3.e1.PageLocation;
    PMMCOLOR_TABLES ColorTable;
    PFN_NUMBER Flink, Blink;

    MI_ASSERT_PFN_LOCK_HELD();
    ASSERT((ListName == ZeroedPageList) || (ListName == FreePageList));

    ColorTable = &MmFreePagesByColor[ListName][MI_GET_COLOR_FROM_PFN(PageFrameIndex)];
    Flink = Pfn1->u1.Flink;
    Blink = Pfn1->u2.Blink;

    if (Blink != MM_EMPTY_LIST) MI_PFN_ELEMENT(Blink)->u1.Flink = Flink;
    else ColorTable->Flink = Flink;

    if (Flink != MM_EMPTY_LIST) MI_PFN_ELEMENT(Flink)->u2.Blink = Blink;
    else ColorTable->Blink = Blink;

    ASSERT(ColorTable->Count != 0);
    ColorTable->Count--;

    ASSERT(MiColoredListHead(ListName)->Total != 0);
    MiColoredListHead(ListName)->Total--;
    MiAvailablePagesDecreased();

    Pfn1->u1.Flink = 0;
    Pfn1->u2.ShareCount = 0;
}

/* LINKED LISTS **************************************************************/

static
VOID
MiInsertPageAtTail(
    _In_ PMMPFNLIST ListHead,
    _In_ PFN_NUMBER PageFrameIndex)
{
    PMMPFN Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

    Pfn1->u1.Flink = MM_EMPTY_LIST;
    Pfn1->u2.Blink = ListHead->Blink;
    if (ListHead->Blink != MM_EMPTY_LIST)
    {
        MI_PFN_ELEMENT(ListHead->Blink)->u1.Flink = PageFrameIndex;
    }
    else
    {
        ListHead->Flink = PageFrameIndex;
    }
    ListHead->Blink = PageFrameIndex;
    ListHead->Total++;
}

static
VOID
MiInsertPageAtHead(
    _In_ PMMPFNLIST ListHead,
    _In_ PFN_NUMBER PageFrameIndex)
{
    PMMPFN Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

    Pfn1->u2.Blink = MM_EMPTY_LIST;
    Pfn1->u1.Flink = ListHead->Flink;
    if (ListHead->Flink != MM_EMPTY_LIST)
    {
        MI_PFN_ELEMENT(ListHead->Flink)->u2.Blink = PageFrameIndex;
    }
    else
    {
        ListHead->Blink = PageFrameIndex;
    }
    ListHead->Flink = PageFrameIndex;
    ListHead->Total++;
}

static
VOID
MiUnlinkPageFromLinkedList(
    _In_ PMMPFNLIST ListHead,
    _In_ PMMPFN Pfn1)
{
    PFN_NUMBER Flink = Pfn1->u1.Flink;
    PFN_NUMBER Blink = Pfn1->u2.Blink;

    if (Blink != MM_EMPTY_LIST) MI_PFN_ELEMENT(Blink)->u1.Flink = Flink;
    else ListHead->Flink = Flink;

    if (Flink != MM_EMPTY_LIST) MI_PFN_ELEMENT(Flink)->u2.Blink = Blink;
    else ListHead->Blink = Blink;

    ASSERT(ListHead->Total != 0);
    ListHead->Total--;

    Pfn1->u1.Flink = 0;
    Pfn1->u2.ShareCount = 0;
}

/* LIST INSERTION ************************************************************/

VOID
FASTCALL
MiInsertPageInFreeList(
    _In_ PFN_NUMBER PageFrameIndex)
{
    PMMPFN Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

    ASSERT(Pfn1->u2.ShareCount == 0);
    ASSERT(!Pfn1->u3.e1.RemovalRequested);

    Pfn1->u3.e1.CacheAttribute = MiNotMapped;
    Pfn1->u4.Usage = MiPfnUsageUnknown;
    MiInsertPageInColoredList(FreePageList, PageFrameIndex);

    //
    // Enough dirty free pages: wake the zero page thread
    //
    if ((MmFreePageListHead.Total >= MmMinimumFreePagesToZero) && !MmZeroingPageThreadActive)
    {
        MmZeroingPageThreadActive = TRUE;
        KeSetEvent(&MmZeroingPageEvent, IO_NO_INCREMENT, FALSE);
    }
}

VOID
FASTCALL
MiInsertPageInZeroedList(
    _In_ PFN_NUMBER PageFrameIndex)
{
    PMMPFN Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

    ASSERT(Pfn1->u2.ShareCount == 0);

    Pfn1->u3.e1.CacheAttribute = MiNotMapped;
    Pfn1->u4.Usage = MiPfnUsageUnknown;
    MiInsertPageInColoredList(ZeroedPageList, PageFrameIndex);
}

static
VOID
MiInsertStandbyPage(
    _In_ PFN_NUMBER PageFrameIndex,
    _In_ BOOLEAN AtFront)
{
    PMMPFN Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
    PMMPFNLIST ListHead;

    MI_ASSERT_PFN_LOCK_HELD();
    ASSERT(Pfn1->u3.e2.ReferenceCount == 0);
    ASSERT(!Pfn1->u3.e1.Modified);
    ASSERT(!MI_PFN_IS_DELETED(Pfn1));

    ListHead = &MmStandbyPageListByPriority[Pfn1->u4.Priority];
    if (AtFront) MiInsertPageAtHead(ListHead, PageFrameIndex);
    else MiInsertPageAtTail(ListHead, PageFrameIndex);

    Pfn1->u3.e1.PageLocation = StandbyPageList;
    MmStandbyPageListHead.Total++;
    MiAvailablePagesIncreased();
}

VOID
FASTCALL
MiInsertStandbyListAtFront(
    _In_ PFN_NUMBER PageFrameIndex)
{
    MiInsertStandbyPage(PageFrameIndex, TRUE);
}

VOID
FASTCALL
MiInsertPageInList(
    _In_ PMMPFNLIST ListHead,
    _In_ PFN_NUMBER PageFrameIndex)
{
    PMMPFN Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

    MI_ASSERT_PFN_LOCK_HELD();
    ASSERT(MiGetPfnEntry(PageFrameIndex) != NULL);
    ASSERT(Pfn1->u3.e2.ReferenceCount == 0);

    switch (ListHead->ListName)
    {
        case ZeroedPageList:
            MiInsertPageInZeroedList(PageFrameIndex);
            return;

        case FreePageList:
            MiInsertPageInFreeList(PageFrameIndex);
            return;

        case StandbyPageList:
            MiInsertStandbyPage(PageFrameIndex, FALSE);
            return;

        case ModifiedPageList:
            MiInsertPageAtTail(ListHead, PageFrameIndex);
            Pfn1->u3.e1.PageLocation = ModifiedPageList;

            //
            // Enough dirty pages: write them out
            //
            if ((ListHead->Total >= MmModifiedPageMaximum) && MiModifiedWriterActive)
            {
                MiSignalModifiedWriter();
            }
            return;

        case ModifiedNoWritePageList:
        case BadPageList:
            MiInsertPageAtTail(ListHead, PageFrameIndex);
            Pfn1->u3.e1.PageLocation = ListHead->ListName;
            return;

        default:
            KeBugCheckEx(MEMORY_MANAGEMENT,
                         MI_BUGCHECK_PFN_LIST_CORRUPT,
                         PageFrameIndex,
                         ListHead->ListName,
                         0);
    }
}

/* LIST REMOVAL **************************************************************/

VOID
FASTCALL
MiUnlinkFreeOrZeroedPage(
    _In_ PMMPFN Pfn1)
{
    MiUnlinkPageFromColoredList(Pfn1);
}

VOID
FASTCALL
MiUnlinkPageFromList(
    _In_ PMMPFN Pfn1)
{
    MI_ASSERT_PFN_LOCK_HELD();

    switch (Pfn1->u3.e1.PageLocation)
    {
        case ZeroedPageList:
        case FreePageList:
            MiUnlinkPageFromColoredList(Pfn1);
            break;

        case StandbyPageList:
            MiUnlinkPageFromLinkedList(&MmStandbyPageListByPriority[Pfn1->u4.Priority], Pfn1);
            ASSERT(MmStandbyPageListHead.Total != 0);
            MmStandbyPageListHead.Total--;
            MiAvailablePagesDecreased();
            break;

        case ModifiedPageList:
            MiUnlinkPageFromLinkedList(&MmModifiedPageListHead, Pfn1);
            break;

        case ModifiedNoWritePageList:
            MiUnlinkPageFromLinkedList(&MmModifiedNoWritePageListHead, Pfn1);
            break;

        case BadPageList:
            MiUnlinkPageFromLinkedList(&MmBadPageListHead, Pfn1);
            break;

        default:
            KeBugCheckEx(MEMORY_MANAGEMENT,
                         MI_BUGCHECK_BAD_PAGE_LOCATION,
                         MI_PFN_INDEX(Pfn1),
                         Pfn1->u3.e1.PageLocation,
                         0);
    }
}

static
PFN_NUMBER
MiRemoveHeadOfColoredList(
    _In_ MMLISTS ListName,
    _In_ ULONG Color)
{
    PMMCOLOR_TABLES ColorTable = &MmFreePagesByColor[ListName][Color];
    PFN_NUMBER PageFrameIndex = ColorTable->Flink;

    if (PageFrameIndex == MM_EMPTY_LIST) return 0;

    MiUnlinkPageFromColoredList(MI_PFN_ELEMENT(PageFrameIndex));
    return PageFrameIndex;
}

static
PFN_NUMBER
MiRemovePageFromColoredLists(
    _In_ MMLISTS ListName,
    _In_ ULONG Color)
{
    PFN_NUMBER PageFrameIndex;
    ULONG i;

    if (MiColoredListHead(ListName)->Total == 0) return 0;

    PageFrameIndex = MiRemoveHeadOfColoredList(ListName, Color);
    if (PageFrameIndex) return PageFrameIndex;

    for (i = 1; i < MmSecondaryColors; i++)
    {
        PageFrameIndex = MiRemoveHeadOfColoredList(ListName, (Color + i) & MmSecondaryColorMask);
        if (PageFrameIndex) return PageFrameIndex;
    }

    return 0;
}

//
// Frame 0 is never on a list (the loader keeps it), so 0 means "none"
//
C_ASSERT(MM_EMPTY_LIST != 0);

/* TRANSITION PTE RESTORE ****************************************************/

VOID
FASTCALL
MiRestoreTransitionPte(
    _In_ PMMPFN Pfn1)
{
    PMMPTE PointerPte, MappedPte;
    PMMPFN PtePfn;
    PFN_NUMBER PteFrame;
    MMPTE NewPte;
    PVOID MappedVa = NULL;
    PVOID Va;

    MI_ASSERT_PFN_LOCK_HELD();
    ASSERT(!MI_PFN_IS_DELETED(Pfn1));

    PointerPte = Pfn1->PteAddress;
    PteFrame = Pfn1->u4.PteFrame;
    NewPte = Pfn1->OriginalPte;
    ASSERT(!MI_IS_PTE_VALID(NewPte));

    //
    // Prototype PTEs live in system space. Hardware PTEs of a process or a
    // session are only reachable through the self map of their own address
    // space; go through hyperspace with the page table's frame instead.
    //
    MappedPte = PointerPte;
    if (!Pfn1->u3.e1.PrototypePte)
    {
        Va = MiGetVirtualAddressMappedByPte(PointerPte);
        if (MI_IS_USER_ADDRESS(Va) || MI_IS_SESSION_ADDRESS(Va) || MI_IS_HYPERSPACE_ADDRESS(Va))
        {
            MappedVa = MiMapPageInHyperSpaceAtDpc(PsGetCurrentProcess(), PteFrame);
            MappedPte = (PMMPTE)((ULONG_PTR)MappedVa + BYTE_OFFSET(PointerPte));
        }
    }

    ASSERT(MI_IS_PTE_TRANSITION(*MappedPte));
    ASSERT(MI_GET_PAGE_FRAME_FROM_TRANSITION_PTE(MappedPte) == MI_PFN_INDEX(Pfn1));

    MI_WRITE_INVALID_PTE(MappedPte, NewPte);

    if (MappedVa) MiUnmapPageInHyperSpaceFromDpc(PsGetCurrentProcess(), MappedVa);

    //
    // The frame no longer has a PTE: drop its reference on the page table
    //
    PtePfn = MiGetPfnEntry(PteFrame);
    if (PtePfn)
    {
        if (!Pfn1->u3.e1.PrototypePte && (NewPte.u.Long == 0))
        {
            ASSERT(PtePfn->UsedPageTableEntries != 0);
            PtePfn->UsedPageTableEntries--;
        }
        MiDecrementShareCount(PtePfn, PteFrame);
    }

    MI_SET_PFN_DELETED(Pfn1);
}

static
PFN_NUMBER
MiRemoveStandbyPage(VOID)
{
    PMMPFNLIST ListHead;
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;
    ULONG Priority;

    if (MmStandbyPageListHead.Total == 0) return 0;

    for (Priority = 0; Priority < MI_STANDBY_PRIORITIES; Priority++)
    {
        ListHead = &MmStandbyPageListByPriority[Priority];
        if (ListHead->Flink == MM_EMPTY_LIST) continue;

        PageFrameIndex = ListHead->Flink;
        Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

        MiUnlinkPageFromList(Pfn1);
        MiRestoreTransitionPte(Pfn1);
        return PageFrameIndex;
    }

    KeBugCheckEx(MEMORY_MANAGEMENT, MI_BUGCHECK_PFN_LIST_CORRUPT, StandbyPageList,
                 MmStandbyPageListHead.Total, 0);
}

static
VOID
MiPrepareRemovedPage(
    _In_ PFN_NUMBER PageFrameIndex)
{
    PMMPFN Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

    //
    // Caller initializes the entry for its use; leave nothing stale behind
    //
    Pfn1->u3.e2.ShortFlags = 0;
    Pfn1->u3.e1.CacheAttribute = MiNotMapped;
    Pfn1->u3.e2.ReferenceCount = 0;
    Pfn1->u2.ShareCount = 0;
    Pfn1->u1.Flink = 0;
    Pfn1->PteAddress = NULL;
    Pfn1->u4.EntireFrame = 0;
    Pfn1->u4.Priority = MI_PFN_PRIORITY_DEFAULT;
    Pfn1->UsedPageTableEntries = 0;
    Pfn1->OriginalPte.u.Long = 0;
}

PFN_NUMBER
FASTCALL
MiRemoveAnyPage(
    _In_ ULONG Color)
{
    PFN_NUMBER PageFrameIndex;

    MI_ASSERT_PFN_LOCK_HELD();
    Color &= MmSecondaryColorMask;

    //
    // Dirty free pages first: zeroed pages are for callers that need them
    //
    PageFrameIndex = MiRemoveHeadOfColoredList(FreePageList, Color);
    if (!PageFrameIndex) PageFrameIndex = MiRemoveHeadOfColoredList(ZeroedPageList, Color);
    if (!PageFrameIndex) PageFrameIndex = MiRemovePageFromColoredLists(FreePageList, Color);
    if (!PageFrameIndex) PageFrameIndex = MiRemovePageFromColoredLists(ZeroedPageList, Color);
    if (!PageFrameIndex) PageFrameIndex = MiRemoveStandbyPage();

    if (!PageFrameIndex)
    {
        KeBugCheckEx(NO_PAGES_AVAILABLE,
                     MmAvailablePages,
                     MmModifiedPageListHead.Total,
                     MmTotalCommittedPages,
                     MmTotalCommitLimit);
    }

    MiPrepareRemovedPage(PageFrameIndex);
    return PageFrameIndex;
}

PFN_NUMBER
FASTCALL
MiRemoveZeroPage(
    _In_ ULONG Color)
{
    PFN_NUMBER PageFrameIndex;
    BOOLEAN Zero = FALSE;

    MI_ASSERT_PFN_LOCK_HELD();
    Color &= MmSecondaryColorMask;

    PageFrameIndex = MiRemovePageFromColoredLists(ZeroedPageList, Color);
    if (!PageFrameIndex)
    {
        Zero = TRUE;
        PageFrameIndex = MiRemovePageFromColoredLists(FreePageList, Color);
        if (!PageFrameIndex) PageFrameIndex = MiRemoveStandbyPage();
    }

    if (!PageFrameIndex)
    {
        KeBugCheckEx(NO_PAGES_AVAILABLE,
                     MmAvailablePages,
                     MmModifiedPageListHead.Total,
                     MmTotalCommittedPages,
                     MmTotalCommitLimit);
    }

    MiPrepareRemovedPage(PageFrameIndex);

    //
    // Zeroing under the PFN lock costs about a microsecond per page and is
    // only needed when the zero page thread fell behind
    //
    if (Zero) MiZeroPhysicalPage(PageFrameIndex);

    return PageFrameIndex;
}

PFN_NUMBER
FASTCALL
MiRemoveZeroPageIfAny(
    _In_ ULONG Color)
{
    PFN_NUMBER PageFrameIndex;

    MI_ASSERT_PFN_LOCK_HELD();

    PageFrameIndex = MiRemovePageFromColoredLists(ZeroedPageList, Color & MmSecondaryColorMask);
    if (PageFrameIndex) MiPrepareRemovedPage(PageFrameIndex);
    return PageFrameIndex;
}

PFN_NUMBER
FASTCALL
MiRemoveFreePageForZeroing(
    _In_ ULONG Color)
{
    PFN_NUMBER PageFrameIndex;

    MI_ASSERT_PFN_LOCK_HELD();

    PageFrameIndex = MiRemovePageFromColoredLists(FreePageList, Color & MmSecondaryColorMask);
    if (PageFrameIndex) MiPrepareRemovedPage(PageFrameIndex);
    return PageFrameIndex;
}

/* PFN ENTRY INITIALIZATION **************************************************/

FORCEINLINE
VOID
MiReferencePageTable(
    _In_ PFN_NUMBER PteFrame)
{
    PMMPFN PtePfn = MiGetPfnEntry(PteFrame);

    if (PtePfn)
    {
        ASSERT(PtePfn->u2.ShareCount != 0);
        PtePfn->u2.ShareCount++;
    }
}

FORCEINLINE
BOOLEAN
MiIsHardwarePte(
    _In_ PMMPTE PointerPte)
{
    return (((ULONG_PTR)PointerPte >= PTE_BASE) && ((ULONG_PTR)PointerPte <= PTE_TOP));
}

VOID
NTAPI
MiInitializePfn(
    _In_ PFN_NUMBER PageFrameIndex,
    _In_ PMMPTE PointerPte,
    _In_ BOOLEAN Modified)
{
    PMMPFN Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
    PFN_NUMBER PteFrame;

    MI_ASSERT_PFN_LOCK_HELD();

    Pfn1->PteAddress = PointerPte;
    Pfn1->OriginalPte = *PointerPte;
    ASSERT(!MI_IS_PTE_VALID(Pfn1->OriginalPte));

    //
    // A hardware PTE that pointed at a prototype gets a private page (copy on
    // write): it comes back as demand zero with the same protection. Prototype
    // PTEs keep their subsection format so the page can be read again.
    //
    if (MiIsHardwarePte(PointerPte) && MI_IS_PTE_PROTOTYPE(Pfn1->OriginalPte))
    {
        MI_MAKE_DEMAND_ZERO_PTE(&Pfn1->OriginalPte, MI_GET_PROTECTION_FROM_PROTO_PTE(PointerPte));
    }

    Pfn1->u3.e2.ReferenceCount = 1;
    Pfn1->u2.ShareCount = 1;
    Pfn1->u3.e1.PageLocation = ActiveAndValid;
    Pfn1->u3.e1.Modified = Modified;
    Pfn1->u3.e1.CacheAttribute = MiCached;
    Pfn1->u3.e1.PrototypePte = !MiIsHardwarePte(PointerPte);

    PteFrame = MI_GET_PAGE_FRAME_FROM_PTE(MiGetPteAddress(PointerPte));
    Pfn1->u4.PteFrame = PteFrame;
    MiReferencePageTable(PteFrame);
}

VOID
NTAPI
MiInitializePfnForOtherProcess(
    _In_ PFN_NUMBER PageFrameIndex,
    _In_ PMMPTE PointerPte,
    _In_ PFN_NUMBER PteFramePage)
{
    PMMPFN Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

    MI_ASSERT_PFN_LOCK_HELD();

    //
    // The PTE belongs to an address space we are not in: never touch it
    //
    Pfn1->PteAddress = PointerPte;
    MI_MAKE_DEMAND_ZERO_PTE(&Pfn1->OriginalPte, MM_READWRITE);

    Pfn1->u3.e2.ReferenceCount = 1;
    Pfn1->u2.ShareCount = 1;
    Pfn1->u3.e1.PageLocation = ActiveAndValid;
    Pfn1->u3.e1.Modified = 1;
    Pfn1->u3.e1.CacheAttribute = MiCached;
    Pfn1->u3.e1.PrototypePte = 0;

    Pfn1->u4.PteFrame = PteFramePage;
    MiReferencePageTable(PteFramePage);
}

VOID
NTAPI
MiInitializePfnAndMakePteValid(
    _In_ PFN_NUMBER PageFrameIndex,
    _In_ PMMPTE PointerPte,
    _In_ MMPTE NewPteContents)
{
    PMMPFN Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
    PFN_NUMBER PteFrame;

    MI_ASSERT_PFN_LOCK_HELD();

    Pfn1->PteAddress = PointerPte;
    if (MI_IS_PTE_VALID(*PointerPte) || (PointerPte->u.Long == 0))
    {
        MI_MAKE_DEMAND_ZERO_PTE(&Pfn1->OriginalPte, MM_READWRITE);
    }
    else
    {
        Pfn1->OriginalPte = *PointerPte;
    }

    Pfn1->u3.e2.ReferenceCount = 1;
    Pfn1->u2.ShareCount = 1;
    Pfn1->u3.e1.PageLocation = ActiveAndValid;
    Pfn1->u3.e1.Modified = 1;
    Pfn1->u3.e1.CacheAttribute = MiCached;
    Pfn1->u3.e1.PrototypePte = !MiIsHardwarePte(PointerPte);

    PteFrame = MI_GET_PAGE_FRAME_FROM_PTE(MiGetPteAddress(PointerPte));
    Pfn1->u4.PteFrame = PteFrame;
    MiReferencePageTable(PteFrame);

    MI_WRITE_VALID_PTE(PointerPte, NewPteContents);
}

VOID
NTAPI
MiInitializeTransitionPfn(
    _In_ PFN_NUMBER PageFrameIndex,
    _In_ PMMPTE PointerPte)
{
    PMMPFN Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
    PFN_NUMBER PteFrame;
    MMPTE TempPte;
    ULONG Protection;

    MI_ASSERT_PFN_LOCK_HELD();

    //
    // The page is being read in: it is referenced by the I/O, not yet mapped
    //
    Pfn1->PteAddress = PointerPte;
    Pfn1->OriginalPte = *PointerPte;
    ASSERT(!MI_IS_PTE_VALID(Pfn1->OriginalPte));

    Pfn1->u3.e2.ReferenceCount = 1;
    Pfn1->u2.ShareCount = 0;
    Pfn1->u3.e1.PageLocation = TransitionPage;
    Pfn1->u3.e1.ReadInProgress = 1;
    Pfn1->u3.e1.CacheAttribute = MiCached;
    Pfn1->u3.e1.PrototypePte = !MiIsHardwarePte(PointerPte);

    PteFrame = MI_GET_PAGE_FRAME_FROM_PTE(MiGetPteAddress(PointerPte));
    Pfn1->u4.PteFrame = PteFrame;
    MiReferencePageTable(PteFrame);

    //
    // Software, paging file and subsection PTEs all keep the protection in
    // the software field
    //
    Protection = MI_GET_PROTECTION_FROM_SOFT_PTE(PointerPte);

    MI_MAKE_TRANSITION_PTE(&TempPte, PageFrameIndex, Protection);
    MI_WRITE_INVALID_PTE(PointerPte, TempPte);
}

/* AVAILABLE PAGES AND RESIDENT CHARGES **************************************/

BOOLEAN
NTAPI
MiEnsureAvailablePageOrWait(
    _In_opt_ PEPROCESS Process,
    _In_ KIRQL OldIrql)
{
    LARGE_INTEGER Timeout;
    PFN_NUMBER Threshold;

    MI_ASSERT_PFN_LOCK_HELD();

    //
    // The system keeps a small reserve for itself; user faults stop at the
    // minimum
    //
    Threshold = Process ? MmMinimumFreePages : (MmMinimumFreePages / 2);
    if (MmAvailablePages > Threshold) return FALSE;

    //
    // Callers at DISPATCH_LEVEL cannot wait; they dip into the reserve
    //
    if (OldIrql >= DISPATCH_LEVEL)
    {
        if (MmAvailablePages) return FALSE;

        KeBugCheckEx(NO_PAGES_AVAILABLE,
                     MmAvailablePages,
                     MmModifiedPageListHead.Total,
                     MmTotalCommittedPages,
                     MmTotalCommitLimit);
    }

    KeClearEvent(&MmAvailablePagesEvent);
    MiReleasePfnLock(OldIrql);

    //
    // Make the writers and the trimmer produce pages, then wait a bit
    //
    if (MiModifiedWriterActive) MiSignalModifiedWriter();
    KeSetEvent(&MmWorkingSetManagerEvent, IO_NO_INCREMENT, FALSE);

    Timeout.QuadPart = -10 * 1000 * 1000;
    KeWaitForSingleObject(&MmAvailablePagesEvent, WrFreePage, KernelMode, FALSE, &Timeout);

    (VOID)MiAcquirePfnLock();
    return TRUE;
}

PFN_NUMBER
NTAPI
MiAllocatePfn(
    _In_ PMMPTE PointerPte,
    _In_ ULONG Protection)
{
    PFN_NUMBER PageFrameIndex;
    MMPTE TempPte;
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();

    while (MiEnsureAvailablePageOrWait(NULL, OldIrql))
    {
        NOTHING;
    }

    MI_MAKE_DEMAND_ZERO_PTE(&TempPte, Protection);
    MI_WRITE_INVALID_PTE(PointerPte, TempPte);

    PageFrameIndex = MiRemoveZeroPage(MI_GET_NEXT_COLOR());
    MiInitializePfn(PageFrameIndex, PointerPte, TRUE);

    MiReleasePfnLock(OldIrql);
    return PageFrameIndex;
}

BOOLEAN
NTAPI
MiChargeResidentAvailable(
    _In_ PFN_NUMBER NumberOfPages,
    _In_ BOOLEAN PfnLockHeld)
{
    KIRQL OldIrql = PASSIVE_LEVEL;
    BOOLEAN Result = FALSE;

    if (!PfnLockHeld) OldIrql = MiAcquirePfnLock();

    if (MmResidentAvailablePages > NumberOfPages + MI_MINIMUM_RESIDENT_AVAILABLE)
    {
        MmResidentAvailablePages -= NumberOfPages;
        Result = TRUE;
    }

    if (!PfnLockHeld) MiReleasePfnLock(OldIrql);
    return Result;
}

VOID
NTAPI
MiReturnResidentAvailable(
    _In_ PFN_NUMBER NumberOfPages)
{
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();
    MmResidentAvailablePages += NumberOfPages;
    MiReleasePfnLock(OldIrql);
}

/* EOF */
