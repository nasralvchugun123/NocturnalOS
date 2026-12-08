/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     System PTE allocator and system page table creation
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * System PTE space is a single region tracked by a bitmap. Page tables are
 * created the first time a range is reserved and never freed (they are
 * shared by every address space through the pre-created PML4 slots).
 *
 * Released ranges are not reusable until every processor has dropped its
 * translations. Releases are batched: the bits stay set until the batch is
 * flushed with one TB shootdown.
 */

/* GLOBALS *******************************************************************/

#define MI_DEFERRED_PTE_RANGES              64
#define MI_DEFERRED_PTE_PAGES               2048

typedef struct _MI_DEFERRED_PTE_RANGE
{
    ULONG StartIndex;
    ULONG NumberOfPtes;
} MI_DEFERRED_PTE_RANGE;

static RTL_BITMAP MiSystemPteBitMap;
static ULONG MiSystemPteHint;
static ULONG MiSystemPteFreeCount;
static MI_DEFERRED_PTE_RANGE MiDeferredPteRanges[MI_DEFERRED_PTE_RANGES];
static ULONG MiDeferredPteRangeCount;
static ULONG MiDeferredPteCount;

/* SYSTEM PAGE TABLES ********************************************************/

static
NTSTATUS
MiMakeSystemPageTableValid(
    _In_ PMMPTE PointerPde)
{
    PFN_NUMBER PageFrameIndex;
    PMMPFN ParentPfn;
    MMPTE TempPde;
    KIRQL OldIrql;

    if (PointerPde->u.Long & MM_PTE_VALID_MASK) return STATUS_SUCCESS;

    OldIrql = MiAcquirePfnLock();

    //
    // Somebody may have beaten us to it
    //
    if (PointerPde->u.Long & MM_PTE_VALID_MASK)
    {
        MiReleasePfnLock(OldIrql);
        return STATUS_SUCCESS;
    }

    if (MmAvailablePages == 0)
    {
        MiReleasePfnLock(OldIrql);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    PageFrameIndex = MiRemoveZeroPage(MI_GET_NEXT_COLOR());
    MI_MAKE_VALID_PDE(&TempPde, PageFrameIndex, FALSE);
    MiInitializePfnAndMakePteValid(PageFrameIndex, PointerPde, TempPde);
    MI_PFN_ELEMENT(PageFrameIndex)->u4.Usage = MiPfnUsagePageTable;

    ParentPfn = MiGetPfnEntry(MI_GET_PAGE_FRAME_FROM_PTE(MiGetPteAddress(PointerPde)));
    if (ParentPfn) ParentPfn->UsedPageTableEntries++;

    MiReleasePfnLock(OldIrql);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MiFillSystemPageDirectory(
    _In_ PVOID Base,
    _In_ SIZE_T NumberOfBytes)
{
    ULONG_PTR Va, LastVa;
    NTSTATUS Status;

    ASSERT(!MI_IS_USER_ADDRESS(Base));
    ASSERT(NumberOfBytes != 0);

    Va = (ULONG_PTR)Base & ~(PDE_MAPPED_VA - 1);
    LastVa = (ULONG_PTR)Base + NumberOfBytes - 1;

    while (Va <= LastVa)
    {
        //
        // PML4 entries of the shared system space were created at boot
        //
        ASSERT(MiGetPxeAddress((PVOID)Va)->u.Long & MM_PTE_VALID_MASK);

        Status = MiMakeSystemPageTableValid(MiGetPpeAddress((PVOID)Va));
        if (!NT_SUCCESS(Status)) return Status;

        Status = MiMakeSystemPageTableValid(MiGetPdeAddress((PVOID)Va));
        if (!NT_SUCCESS(Status)) return Status;

        if (Va + PDE_MAPPED_VA < Va) break;
        Va += PDE_MAPPED_VA;
    }

    return STATUS_SUCCESS;
}

/* INITIALIZATION ************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeSystemPtes(
    _In_ PMMPTE StartingPte,
    _In_ ULONG NumberOfPtes,
    _In_ MMSYSTEM_PTE_POOL_TYPE PoolType)
{
    PULONG Buffer;
    SIZE_T BitmapBytes;

    ASSERT(PoolType == SystemPteSpace);

    MiSystemPteBase = StartingPte;
    MmSystemPtesStart[SystemPteSpace] = StartingPte;
    MmSystemPtesEnd[SystemPteSpace] = StartingPte + NumberOfPtes - 1;

    //
    // Expansion PTEs come out of the same space
    //
    MmSystemPtesStart[NonPagedPoolExpansion] = StartingPte;
    MmSystemPtesEnd[NonPagedPoolExpansion] = StartingPte + NumberOfPtes - 1;

    BitmapBytes = ALIGN_UP_BY(NumberOfPtes, 32) / 8;
    Buffer = MiAllocatePoolPages(NonPagedPool, BitmapBytes);
    if (!Buffer)
    {
        KeBugCheckEx(INSTALL_MORE_MEMORY, MmNumberOfPhysicalPages, NumberOfPtes, 0, 1);
    }

    RtlInitializeBitMap(&MiSystemPteBitMap, Buffer, NumberOfPtes);
    RtlClearAllBits(&MiSystemPteBitMap);

    //
    // PTE 0 is kept reserved: a guard between the KSEG0 area and the first
    // mapping
    //
    RtlSetBit(&MiSystemPteBitMap, 0);

    MiSystemPteFreeCount = NumberOfPtes - 1;
    MiSystemPteHint = 1;
    MiDeferredPteRangeCount = 0;
    MiDeferredPteCount = 0;
}

/* DEFERRED RELEASE **********************************************************/

static
VOID
MiFlushDeferredSystemPtesLocked(VOID)
{
    ULONG i;

    if (MiDeferredPteRangeCount == 0) return;

    MiFlushEntireTb();

    for (i = 0; i < MiDeferredPteRangeCount; i++)
    {
        RtlClearBits(&MiSystemPteBitMap,
                     MiDeferredPteRanges[i].StartIndex,
                     MiDeferredPteRanges[i].NumberOfPtes);
        MiSystemPteFreeCount += MiDeferredPteRanges[i].NumberOfPtes;
    }

    MiDeferredPteRangeCount = 0;
    MiDeferredPteCount = 0;
}

VOID
NTAPI
MiFlushDeferredSystemPtes(
    _In_ MMSYSTEM_PTE_POOL_TYPE PoolType)
{
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(PoolType);

    OldIrql = KeAcquireQueuedSpinLock(LockQueueSystemSpaceLock);
    MiFlushDeferredSystemPtesLocked();
    KeReleaseQueuedSpinLock(LockQueueSystemSpaceLock, OldIrql);
}

/* RESERVATION ***************************************************************/

static
ULONG
MiFindAlignedClearBits(
    _In_ ULONG NumberOfPtes,
    _In_ ULONG Alignment)
{
    ULONG Index, Limit, Pass;

    Limit = MiSystemPteBitMap.SizeOfBitMap;

    //
    // Next fit from the hint, then from the start
    //
    for (Pass = 0; Pass < 2; Pass++)
    {
        Index = ALIGN_UP_BY(Pass ? 1 : MiSystemPteHint, Alignment);
        while (Index + NumberOfPtes <= Limit)
        {
            if (RtlAreBitsClear(&MiSystemPteBitMap, Index, NumberOfPtes))
            {
                RtlSetBits(&MiSystemPteBitMap, Index, NumberOfPtes);
                return Index;
            }
            Index += Alignment;
        }
    }

    return MAXULONG;
}

static
ULONG
MiAllocateSystemPteBits(
    _In_ ULONG NumberOfPtes,
    _In_ ULONG Alignment)
{
    ULONG Index;

    if (Alignment <= 1)
    {
        Index = RtlFindClearBitsAndSet(&MiSystemPteBitMap, NumberOfPtes, MiSystemPteHint);
    }
    else
    {
        Index = MiFindAlignedClearBits(NumberOfPtes, Alignment);
    }

    if (Index != MAXULONG)
    {
        MiSystemPteFreeCount -= NumberOfPtes;
        MiSystemPteHint = Index + NumberOfPtes;
        if (MiSystemPteHint >= MiSystemPteBitMap.SizeOfBitMap) MiSystemPteHint = 1;
    }

    return Index;
}

PMMPTE
NTAPI
MiReserveAlignedSystemPtes(
    _In_ ULONG NumberOfPtes,
    _In_ MMSYSTEM_PTE_POOL_TYPE PoolType,
    _In_ ULONG Alignment)
{
    ULONG Index, AlignmentInPtes;
    PMMPTE PointerPte;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(PoolType);

    if (NumberOfPtes == 0) return NULL;

    AlignmentInPtes = Alignment >> PAGE_SHIFT;
    if (AlignmentInPtes == 0) AlignmentInPtes = 1;

    OldIrql = KeAcquireQueuedSpinLock(LockQueueSystemSpaceLock);

    Index = MiAllocateSystemPteBits(NumberOfPtes, AlignmentInPtes);
    if ((Index == MAXULONG) && MiDeferredPteRangeCount)
    {
        MiFlushDeferredSystemPtesLocked();
        Index = MiAllocateSystemPteBits(NumberOfPtes, AlignmentInPtes);
    }

    KeReleaseQueuedSpinLock(LockQueueSystemSpaceLock, OldIrql);

    if (Index == MAXULONG)
    {
        DPRINT1("Mm: out of system PTEs (%lu wanted, %lu free)\n", NumberOfPtes, MiSystemPteFreeCount);
        return NULL;
    }

    PointerPte = MiSystemPteBase + Index;

    if (!NT_SUCCESS(MiFillSystemPageDirectory(MiGetVirtualAddressMappedByPte(PointerPte),
                                              (SIZE_T)NumberOfPtes << PAGE_SHIFT)))
    {
        OldIrql = KeAcquireQueuedSpinLock(LockQueueSystemSpaceLock);
        RtlClearBits(&MiSystemPteBitMap, Index, NumberOfPtes);
        MiSystemPteFreeCount += NumberOfPtes;
        KeReleaseQueuedSpinLock(LockQueueSystemSpaceLock, OldIrql);
        return NULL;
    }

    InterlockedExchangeAdd((PLONG)&MiSystemPteInUse[SystemPteSpace], (LONG)NumberOfPtes);
    return PointerPte;
}

PMMPTE
NTAPI
MiReserveSystemPtes(
    _In_ ULONG NumberOfPtes,
    _In_ MMSYSTEM_PTE_POOL_TYPE PoolType)
{
    return MiReserveAlignedSystemPtes(NumberOfPtes, PoolType, 0);
}

VOID
NTAPI
MiReleaseSystemPtes(
    _In_ PMMPTE StartingPte,
    _In_ ULONG NumberOfPtes,
    _In_ MMSYSTEM_PTE_POOL_TYPE PoolType)
{
    ULONG Index, i;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(PoolType);

    if (NumberOfPtes == 0) return;

    Index = (ULONG)(StartingPte - MiSystemPteBase);
    if ((StartingPte < MiSystemPteBase) ||
        (Index + NumberOfPtes > MiSystemPteBitMap.SizeOfBitMap) ||
        !RtlAreBitsSet(&MiSystemPteBitMap, Index, NumberOfPtes))
    {
        KeBugCheckEx(MEMORY_MANAGEMENT,
                     MI_BUGCHECK_SYSTEM_PTE_CORRUPT,
                     (ULONG_PTR)StartingPte,
                     NumberOfPtes,
                     MiSystemPteBitMap.SizeOfBitMap);
    }

    for (i = 0; i < NumberOfPtes; i++)
    {
        MI_ERASE_PTE(&StartingPte[i]);
    }

    InterlockedExchangeAdd((PLONG)&MiSystemPteInUse[SystemPteSpace], -(LONG)NumberOfPtes);

    OldIrql = KeAcquireQueuedSpinLock(LockQueueSystemSpaceLock);

    if ((MiDeferredPteRangeCount == MI_DEFERRED_PTE_RANGES) ||
        (MiDeferredPteCount + NumberOfPtes > MI_DEFERRED_PTE_PAGES))
    {
        MiFlushDeferredSystemPtesLocked();
    }

    MiDeferredPteRanges[MiDeferredPteRangeCount].StartIndex = Index;
    MiDeferredPteRanges[MiDeferredPteRangeCount].NumberOfPtes = NumberOfPtes;
    MiDeferredPteRangeCount++;
    MiDeferredPteCount += NumberOfPtes;

    KeReleaseQueuedSpinLock(LockQueueSystemSpaceLock, OldIrql);
}

ULONG
NTAPI
MiGetSystemPteFreeCount(
    _In_ MMSYSTEM_PTE_POOL_TYPE PoolType)
{
    UNREFERENCED_PARAMETER(PoolType);
    return MiSystemPteFreeCount + MiDeferredPteCount;
}

/* MAPPING HELPERS ***********************************************************/

PVOID
NTAPI
MiMapPagesToSystemPtes(
    _In_ PPFN_NUMBER PageArray,
    _In_ PFN_NUMBER NumberOfPages,
    _In_ ULONG Protection,
    _In_ MI_PFN_CACHE_ATTRIBUTE CacheAttribute)
{
    PMMPTE PointerPte;
    MMPTE TempPte;
    PFN_NUMBER i;

    PointerPte = MiReserveSystemPtes((ULONG)NumberOfPages, SystemPteSpace);
    if (!PointerPte) return NULL;

    Protection &= MM_PROTECT_ACCESS;
    if (CacheAttribute == MiNonCached) Protection |= MM_NOCACHE;
    else if (CacheAttribute == MiWriteCombined) Protection |= MM_WRITECOMBINE;

    for (i = 0; i < NumberOfPages; i++)
    {
        MI_MAKE_VALID_KERNEL_PTE(&TempPte, PageArray[i], Protection);
        MI_WRITE_VALID_PTE(&PointerPte[i], TempPte);
    }

    return MiGetVirtualAddressMappedByPte(PointerPte);
}

VOID
NTAPI
MiUnmapSystemPtes(
    _In_ PVOID BaseAddress,
    _In_ PFN_NUMBER NumberOfPages)
{
    MiReleaseSystemPtes(MiGetPteAddress(BaseAddress), (ULONG)NumberOfPages, SystemPteSpace);
}

/* EOF */
