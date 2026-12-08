/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Frame share and reference count release
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * ShareCount counts the valid (or transition, for page tables) PTEs that
 * refer to a frame. ReferenceCount holds one reference for "ShareCount is
 * non-zero" plus one per lock and per I/O in flight. When ShareCount drops
 * to zero the frame enters transition; when ReferenceCount drops to zero it
 * goes to a list.
 */

/* SHARE COUNT ***************************************************************/

VOID
NTAPI
MiDecrementShareCount(
    _In_ PMMPFN Pfn1,
    _In_ PFN_NUMBER PageFrameIndex)
{
    PMMPTE ProtoPte;
    MMPTE TempPte;
    ULONG Protection;

    MI_ASSERT_PFN_LOCK_HELD();
    ASSERT(Pfn1 == MI_PFN_ELEMENT(PageFrameIndex));

    if (Pfn1->u2.ShareCount == 0)
    {
        KeBugCheckEx(MEMORY_MANAGEMENT,
                     MI_BUGCHECK_BAD_SHARE_COUNT,
                     PageFrameIndex,
                     (ULONG_PTR)Pfn1->PteAddress,
                     Pfn1->u3.EntireField);
    }

    if (--Pfn1->u2.ShareCount != 0) return;

    //
    // Last mapping gone. A prototype PTE in a live segment goes to transition
    // so the next fault on the section finds the page; private PTEs were
    // already changed by the caller.
    //
    if (Pfn1->u3.e1.PrototypePte && !MI_PFN_IS_DELETED(Pfn1))
    {
        ProtoPte = Pfn1->PteAddress;
        if (MI_IS_PTE_VALID(*ProtoPte))
        {
            Protection = MI_GET_PROTECTION_FROM_SOFT_PTE(&Pfn1->OriginalPte);
            if (Protection == MM_ZERO_ACCESS) Protection = MM_READWRITE;

            //
            // Hardware dirty bit on the prototype is folded into the PFN
            //
            if (ProtoPte->u.Long & MM_PTE_DIRTY_MASK) Pfn1->u3.e1.Modified = 1;

            MI_MAKE_TRANSITION_PTE(&TempPte, PageFrameIndex, Protection);
            MI_WRITE_INVALID_PTE(ProtoPte, TempPte);
        }
    }

    Pfn1->u3.e1.PageLocation = TransitionPage;

    MiDecrementReferenceCount(Pfn1, PageFrameIndex);
}

/* REFERENCE COUNT ***********************************************************/

VOID
NTAPI
MiDecrementReferenceCount(
    _In_ PMMPFN Pfn1,
    _In_ PFN_NUMBER PageFrameIndex)
{
    MI_ASSERT_PFN_LOCK_HELD();
    ASSERT(Pfn1 == MI_PFN_ELEMENT(PageFrameIndex));

    if (Pfn1->u3.e2.ReferenceCount == 0)
    {
        KeBugCheckEx(MEMORY_MANAGEMENT,
                     MI_BUGCHECK_BAD_REFERENCE_COUNT,
                     PageFrameIndex,
                     (ULONG_PTR)Pfn1->PteAddress,
                     Pfn1->u3.EntireField);
    }

    if (--Pfn1->u3.e2.ReferenceCount != 0) return;

    //
    // Still mapped: someone dropped a lock reference on an active page
    //
    if (Pfn1->u2.ShareCount != 0)
    {
        KeBugCheckEx(PFN_LIST_CORRUPT,
                     7,
                     PageFrameIndex,
                     Pfn1->u2.ShareCount,
                     Pfn1->u3.EntireField);
    }

    //
    // ROM is never freed
    //
    if (Pfn1->u3.e1.Rom)
    {
        Pfn1->u3.e1.PageLocation = ActiveAndValid;
        Pfn1->u3.e2.ReferenceCount = 1;
        return;
    }

    if (MI_PFN_IS_DELETED(Pfn1))
    {
        //
        // Nobody can fault this page back: its backing store goes too
        //
        MiReleasePageFileSpace(Pfn1->OriginalPte);

        if (Pfn1->u3.e1.RemovalRequested)
        {
            MiInsertPageInList(&MmBadPageListHead, PageFrameIndex);
        }
        else
        {
            MiInsertPageInFreeList(PageFrameIndex);
        }
        return;
    }

    if (Pfn1->u3.e1.RemovalRequested)
    {
        //
        // The PTE gets its backing store back; only the frame is retired
        //
        MiRestoreTransitionPte(Pfn1);
        Pfn1->OriginalPte.u.Long = 0;
        MiInsertPageInList(&MmBadPageListHead, PageFrameIndex);
        return;
    }

    if (Pfn1->u3.e1.Modified)
    {
        MiInsertPageInList(&MmModifiedPageListHead, PageFrameIndex);
    }
    else
    {
        MiInsertPageInList(&MmStandbyPageListHead, PageFrameIndex);
    }
}

VOID
NTAPI
MiReleaseFrame(
    _In_ PMMPFN Pfn1,
    _In_ PFN_NUMBER PageFrameIndex)
{
    PMMPFN PtePfn;
    PFN_NUMBER PteFrame;

    MI_ASSERT_PFN_LOCK_HELD();

    //
    // The caller erased the only PTE mapping this system page. Release the
    // page table's reference and the page's own mapping.
    //
    PteFrame = Pfn1->u4.PteFrame;
    MI_SET_PFN_DELETED(Pfn1);

    PtePfn = MiGetPfnEntry(PteFrame);
    if (PtePfn && (PtePfn != Pfn1)) MiDecrementShareCount(PtePfn, PteFrame);

    MiDecrementShareCount(Pfn1, PageFrameIndex);
}

/* PAGE TABLE USAGE **********************************************************/

VOID
NTAPI
MiIncrementPageTableReferences(
    _In_ PVOID VirtualAddress)
{
    PMMPFN Pfn1;

    //
    // Caller holds the working set lock of the address space
    //
    Pfn1 = MiGetPfnEntry(MI_GET_PAGE_FRAME_FROM_PTE(MiGetPdeAddress(VirtualAddress)));
    ASSERT(Pfn1 != NULL);
    Pfn1->UsedPageTableEntries++;
    ASSERT(Pfn1->UsedPageTableEntries <= PTE_PER_PAGE);
}

static
VOID
MiDeletePageTablePage(
    _In_ PMMPTE PointerPde)
{
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;
    KIRQL OldIrql;

    PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(PointerPde);
    Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
    ASSERT(Pfn1->UsedPageTableEntries == 0);

    OldIrql = MiAcquirePfnLock();
    MI_ERASE_PTE(PointerPde);
    MiReleaseFrame(Pfn1, PageFrameIndex);
    MiReleasePfnLock(OldIrql);

    //
    // INVLPG also drops the paging-structure cache entries
    //
    MiFlushTbEntry(MiGetVirtualAddressMappedByPte(PointerPde));
}

VOID
NTAPI
MiDecrementPageTableReferences(
    _In_ PVOID VirtualAddress,
    _In_ PEPROCESS Process)
{
    PMMPTE PointerPde, PointerPpe, PointerPxe;
    PMMPFN Pfn1;

    //
    // Caller holds the working set lock of the address space
    //
    PointerPde = MiGetPdeAddress(VirtualAddress);
    Pfn1 = MI_PFN_ELEMENT(MI_GET_PAGE_FRAME_FROM_PTE(PointerPde));
    ASSERT(Pfn1->UsedPageTableEntries != 0);

    if (--Pfn1->UsedPageTableEntries != 0) return;

    //
    // Only user page tables are ever released; system page tables are shared
    // by every address space
    //
    if (!MI_IS_USER_ADDRESS(VirtualAddress) || !Process) return;

    MiDeletePageTablePage(PointerPde);

    PointerPpe = MiGetPpeAddress(VirtualAddress);
    Pfn1 = MI_PFN_ELEMENT(MI_GET_PAGE_FRAME_FROM_PTE(PointerPpe));
    ASSERT(Pfn1->UsedPageTableEntries != 0);
    if (--Pfn1->UsedPageTableEntries != 0) goto Done;

    MiDeletePageTablePage(PointerPpe);

    PointerPxe = MiGetPxeAddress(VirtualAddress);
    Pfn1 = MI_PFN_ELEMENT(MI_GET_PAGE_FRAME_FROM_PTE(PointerPxe));
    ASSERT(Pfn1->UsedPageTableEntries != 0);
    if (--Pfn1->UsedPageTableEntries != 0) goto Done;

    MiDeletePageTablePage(PointerPxe);

    //
    // One more entry gone from the top level table
    //
    Pfn1 = MI_PFN_ELEMENT(MI_GET_PAGE_FRAME_FROM_PTE(MiGetPteAddress(PointerPxe)));
    ASSERT(Pfn1->UsedPageTableEntries != 0);
    Pfn1->UsedPageTableEntries--;

Done:
    //
    // Page tables are charged as commitment against their process
    //
    MiReturnProcessCommitment(Process, 1, MmCommitPageTables);
}

/* BACKING STORE *************************************************************/

VOID
NTAPI
MiReleasePageFileSpace(
    _In_ MMPTE PteContents)
{
    if (!MI_IS_PTE_IN_PAGEFILE(PteContents)) return;

    MiFreePageFileSpace(MI_GET_PAGEFILE_INDEX(PteContents),
                        MI_GET_PAGEFILE_OFFSET(PteContents),
                        1);
}

/* PHYSICAL PAGE RELEASE *****************************************************/

VOID
NTAPI
MiFreePhysicalPages(
    _In_ PPFN_NUMBER PageArray,
    _In_ PFN_NUMBER NumberOfPages)
{
    PFN_NUMBER i, PageFrameIndex;
    PMMPFN Pfn1;
    KIRQL OldIrql;

    //
    // Pages handed out without a mapping (MDL allocations): one reference,
    // no share count
    //
    OldIrql = MiAcquirePfnLock();
    for (i = 0; i < NumberOfPages; i++)
    {
        PageFrameIndex = PageArray[i];
        Pfn1 = MiGetPfnEntry(PageFrameIndex);
        if (!Pfn1) continue;

        ASSERT(Pfn1->u2.ShareCount == 0);
        ASSERT(Pfn1->u3.e2.ReferenceCount == 1);

        MI_SET_PFN_DELETED(Pfn1);
        Pfn1->u3.e1.PageLocation = TransitionPage;
        MiDecrementReferenceCount(Pfn1, PageFrameIndex);
    }
    MiReleasePfnLock(OldIrql);
}

/* EOF */
