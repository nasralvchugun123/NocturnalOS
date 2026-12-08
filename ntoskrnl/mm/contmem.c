/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Physically contiguous and non-cached memory
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* GLOBALS *******************************************************************/

typedef struct _MI_CONTIGUOUS_ALLOCATION
{
    LIST_ENTRY Links;
    PVOID BaseAddress;
    PFN_NUMBER BasePage;
    PFN_NUMBER NumberOfPages;
} MI_CONTIGUOUS_ALLOCATION, *PMI_CONTIGUOUS_ALLOCATION;

static LIST_ENTRY MiContiguousAllocations = { &MiContiguousAllocations, &MiContiguousAllocations };
static KSPIN_LOCK MiContiguousLock;

/* PHYSICAL RUNS *************************************************************/

FORCEINLINE
BOOLEAN
MiIsFrameFree(_In_ PFN_NUMBER PageFrameIndex)
{
    PMMPFN Pfn1 = MiGetPfnEntry(PageFrameIndex);

    return Pfn1 && !Pfn1->u3.e2.ReferenceCount &&
           ((Pfn1->u3.e1.PageLocation == FreePageList) || (Pfn1->u3.e1.PageLocation == ZeroedPageList));
}

PFN_NUMBER
NTAPI
MiFindContiguousPages(
    _In_ PFN_NUMBER LowestPfn,
    _In_ PFN_NUMBER HighestPfn,
    _In_ PFN_NUMBER BoundaryPfn,
    _In_ PFN_NUMBER SizeInPages,
    _In_ MEMORY_CACHING_TYPE CacheType)
{
    PFN_NUMBER Start, Run, Page, i;
    PMMPFN Pfn1;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(CacheType);

    if (!SizeInPages) return 0;
    if (LowestPfn < MiLowestPageForContiguous) LowestPfn = MiLowestPageForContiguous;
    if (!LowestPfn) LowestPfn = 1;
    if (HighestPfn > MmHighestPhysicalPage) HighestPfn = MmHighestPhysicalPage;
    if ((HighestPfn < LowestPfn) || (HighestPfn - LowestPfn + 1 < SizeInPages)) return 0;

    if (!MiChargeResidentAvailable(SizeInPages, FALSE)) return 0;

    OldIrql = MiAcquirePfnLock();

    Start = LowestPfn;
    Run = 0;
    for (Page = LowestPfn; Page <= HighestPfn; Page++)
    {
        if (!MiIsFrameFree(Page))
        {
            Run = 0;
            Start = Page + 1;
            continue;
        }

        //
        // A run may not cross a boundary multiple
        //
        if (BoundaryPfn && Run && ((Start / BoundaryPfn) != (Page / BoundaryPfn)))
        {
            Run = 0;
            Start = Page;
        }

        if (++Run < SizeInPages) continue;

        //
        // Take the whole run
        //
        for (i = 0; i < SizeInPages; i++)
        {
            Pfn1 = MI_PFN_ELEMENT(Start + i);
            MiUnlinkFreeOrZeroedPage(Pfn1);

            Pfn1->u3.e2.ShortFlags = 0;
            Pfn1->u3.e2.ReferenceCount = 1;
            Pfn1->u2.ShareCount = 0;
            Pfn1->u1.Flink = 0;
            Pfn1->PteAddress = NULL;
            Pfn1->u4.EntireFrame = 0;
            Pfn1->u4.Priority = MI_PFN_PRIORITY_DEFAULT;
            Pfn1->u4.Usage = MiPfnUsageContiguous;
            Pfn1->OriginalPte.u.Long = 0;
            Pfn1->u3.e1.PageLocation = ActiveAndValid;
            Pfn1->u3.e1.CacheAttribute = MiCached;
            Pfn1->u3.e1.StartOfAllocation = (i == 0);
            Pfn1->u3.e1.EndOfAllocation = (i == SizeInPages - 1);
        }

        MiReleasePfnLock(OldIrql);
        return Start;
    }

    MiReleasePfnLock(OldIrql);
    MiReturnResidentAvailable(SizeInPages);
    return 0;
}

VOID
NTAPI
MiFreeContiguousPages(
    _In_ PFN_NUMBER BasePage,
    _In_ PFN_NUMBER NumberOfPages)
{
    PFN_NUMBER i;
    PMMPFN Pfn1;
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();
    for (i = 0; i < NumberOfPages; i++)
    {
        Pfn1 = MI_PFN_ELEMENT(BasePage + i);
        ASSERT(Pfn1->u3.e2.ReferenceCount == 1);
        Pfn1->u3.e1.StartOfAllocation = 0;
        Pfn1->u3.e1.EndOfAllocation = 0;
        MI_SET_PFN_DELETED(Pfn1);
        Pfn1->u3.e1.PageLocation = TransitionPage;
        MiDecrementReferenceCount(Pfn1, BasePage + i);
    }
    MiReleasePfnLock(OldIrql);

    MiReturnResidentAvailable(NumberOfPages);
}

/* MAPPED ALLOCATIONS ********************************************************/

PVOID
NTAPI
MiAllocateContiguousMemory(
    _In_ SIZE_T NumberOfBytes,
    _In_ PFN_NUMBER LowestAcceptablePfn,
    _In_ PFN_NUMBER HighestAcceptablePfn,
    _In_ PFN_NUMBER BoundaryPfn,
    _In_ MEMORY_CACHING_TYPE CacheType)
{
    PMI_CONTIGUOUS_ALLOCATION Allocation;
    PFN_NUMBER BasePage, Pages, i;
    PMMPTE PointerPte;
    MMPTE TempPte;
    KIRQL OldIrql;

    Pages = BYTES_TO_PAGES(NumberOfBytes);
    if (!Pages) return NULL;

    Allocation = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Allocation), TAG_MM);
    if (!Allocation) return NULL;

    BasePage = MiFindContiguousPages(LowestAcceptablePfn, HighestAcceptablePfn, BoundaryPfn, Pages, CacheType);
    if (!BasePage)
    {
        ExFreePoolWithTag(Allocation, TAG_MM);
        return NULL;
    }

    PointerPte = MiReserveSystemPtes((ULONG)Pages, SystemPteSpace);
    if (!PointerPte)
    {
        MiFreeContiguousPages(BasePage, Pages);
        ExFreePoolWithTag(Allocation, TAG_MM);
        return NULL;
    }

    for (i = 0; i < Pages; i++)
    {
        MiZeroPhysicalPage(BasePage + i);
        MI_MAKE_VALID_KERNEL_PTE(&TempPte, BasePage + i, MM_READWRITE);
        MI_WRITE_VALID_PTE(&PointerPte[i], TempPte);
    }

    Allocation->BaseAddress = MiGetVirtualAddressMappedByPte(PointerPte);
    Allocation->BasePage = BasePage;
    Allocation->NumberOfPages = Pages;

    KeAcquireSpinLock(&MiContiguousLock, &OldIrql);
    InsertTailList(&MiContiguousAllocations, &Allocation->Links);
    KeReleaseSpinLock(&MiContiguousLock, OldIrql);

    return Allocation->BaseAddress;
}

static
BOOLEAN
MiFreeContiguousAllocation(
    _In_ PVOID BaseAddress)
{
    PMI_CONTIGUOUS_ALLOCATION Allocation = NULL;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    KeAcquireSpinLock(&MiContiguousLock, &OldIrql);
    for (Entry = MiContiguousAllocations.Flink; Entry != &MiContiguousAllocations; Entry = Entry->Flink)
    {
        PMI_CONTIGUOUS_ALLOCATION Current = CONTAINING_RECORD(Entry, MI_CONTIGUOUS_ALLOCATION, Links);
        if (Current->BaseAddress == BaseAddress)
        {
            RemoveEntryList(Entry);
            Allocation = Current;
            break;
        }
    }
    KeReleaseSpinLock(&MiContiguousLock, OldIrql);

    if (!Allocation) return FALSE;

    MiUnmapSystemPtes(BaseAddress, Allocation->NumberOfPages);
    MiFlushTbRange(BaseAddress, Allocation->NumberOfPages, FALSE);
    MiFreeContiguousPages(Allocation->BasePage, Allocation->NumberOfPages);
    ExFreePoolWithTag(Allocation, TAG_MM);
    return TRUE;
}

/* EXPORTS *******************************************************************/

PVOID
NTAPI
MmAllocateContiguousMemorySpecifyCache(
    _In_ SIZE_T NumberOfBytes,
    _In_ PHYSICAL_ADDRESS LowestAcceptableAddress,
    _In_ PHYSICAL_ADDRESS HighestAcceptableAddress,
    _In_opt_ PHYSICAL_ADDRESS BoundaryAddressMultiple,
    _In_ MEMORY_CACHING_TYPE CacheType)
{
    return MiAllocateContiguousMemory(NumberOfBytes,
                                      (PFN_NUMBER)(LowestAcceptableAddress.QuadPart >> PAGE_SHIFT),
                                      (PFN_NUMBER)(HighestAcceptableAddress.QuadPart >> PAGE_SHIFT),
                                      (PFN_NUMBER)(BoundaryAddressMultiple.QuadPart >> PAGE_SHIFT),
                                      CacheType);
}

PVOID
NTAPI
MmAllocateContiguousMemory(
    _In_ SIZE_T NumberOfBytes,
    _In_ PHYSICAL_ADDRESS HighestAcceptableAddress)
{
    return MiAllocateContiguousMemory(NumberOfBytes,
                                      0,
                                      (PFN_NUMBER)(HighestAcceptableAddress.QuadPart >> PAGE_SHIFT),
                                      0,
                                      MmCached);
}

VOID
NTAPI
MmFreeContiguousMemory(
    _In_ PVOID BaseAddress)
{
    if (!BaseAddress) return;

    if (!MiFreeContiguousAllocation(BaseAddress))
    {
        KeBugCheckEx(BAD_POOL_CALLER, 0x60, (ULONG_PTR)BaseAddress, 0, 0);
    }
}

VOID
NTAPI
MmFreeContiguousMemorySpecifyCache(
    _In_ PVOID BaseAddress,
    _In_ SIZE_T NumberOfBytes,
    _In_ MEMORY_CACHING_TYPE CacheType)
{
    UNREFERENCED_PARAMETER(NumberOfBytes);
    UNREFERENCED_PARAMETER(CacheType);
    MmFreeContiguousMemory(BaseAddress);
}

PVOID
NTAPI
MmAllocateNonCachedMemory(
    _In_ SIZE_T NumberOfBytes)
{
    return MiAllocateContiguousMemory(NumberOfBytes, 0, MmHighestPhysicalPage, 0, MmNonCached);
}

VOID
NTAPI
MmFreeNonCachedMemory(
    _In_ PVOID BaseAddress,
    _In_ SIZE_T NumberOfBytes)
{
    UNREFERENCED_PARAMETER(NumberOfBytes);
    MmFreeContiguousMemory(BaseAddress);
}

/* EOF */
