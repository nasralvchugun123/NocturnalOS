/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Device memory mappings and caching attributes
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * RAM is always mapped cached: the PFN database's own KSEG0 mapping is
 * write-back, and mixing memory types for one frame is undefined on x64.
 * Device memory takes whatever the driver asks for.
 */

/* CACHE ATTRIBUTES **********************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeIoSpaceTracking(VOID)
{
    NOTHING;
}

BOOLEAN
NTAPI
MiIsFrameIoSpace(
    _In_ PFN_NUMBER PageFrameIndex)
{
    return !MiIsPfnRam(PageFrameIndex);
}

MI_PFN_CACHE_ATTRIBUTE
NTAPI
MiTranslateCacheType(
    _In_ MEMORY_CACHING_TYPE CacheType,
    _In_ BOOLEAN IoSpace)
{
    if (!IoSpace) return MiCached;

    switch (CacheType)
    {
        case MmNonCached:
            return MiNonCached;

        case MmCached:
            return MiCached;

        case MmWriteCombined:
            return MiPatSupported ? MiWriteCombined : MiNonCached;

        case MmHardwareCoherentCached:
            return MiCached;

        case MmNonCachedUnordered:
            return MiNonCached;

        case MmUSWCCached:
            return MiPatSupported ? MiWriteCombined : MiNonCached;

        default:
            return MiNonCached;
    }
}

ULONG
NTAPI
MiCacheAttributeToProtection(
    _In_ MI_PFN_CACHE_ATTRIBUTE CacheAttribute,
    _In_ ULONG Protection)
{
    Protection &= MM_PROTECT_ACCESS;
    if (CacheAttribute == MiNonCached) Protection |= MM_NOCACHE;
    else if (CacheAttribute == MiWriteCombined) Protection |= MM_WRITECOMBINE;
    return Protection;
}

/* DEVICE MAPPINGS ***********************************************************/

PVOID
NTAPI
MmMapIoSpace(
    _In_ PHYSICAL_ADDRESS PhysicalAddress,
    _In_ SIZE_T NumberOfBytes,
    _In_ MEMORY_CACHING_TYPE CacheType)
{
    MI_PFN_CACHE_ATTRIBUTE CacheAttribute;
    PFN_NUMBER PageFrameIndex, Pages, i;
    PMMPTE PointerPte;
    MMPTE TempPte;
    ULONG Protection;

    if (!NumberOfBytes) return NULL;

    PageFrameIndex = (PFN_NUMBER)(PhysicalAddress.QuadPart >> PAGE_SHIFT);
    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(PhysicalAddress.LowPart, NumberOfBytes);

    CacheAttribute = MiTranslateCacheType(CacheType, MiIsFrameIoSpace(PageFrameIndex));
    Protection = MiCacheAttributeToProtection(CacheAttribute, MM_READWRITE);

    PointerPte = MiReserveSystemPtes((ULONG)Pages, SystemPteSpace);
    if (!PointerPte) return NULL;

    for (i = 0; i < Pages; i++)
    {
        MI_MAKE_VALID_KERNEL_PTE(&TempPte, PageFrameIndex + i, Protection);
        MI_WRITE_VALID_PTE(&PointerPte[i], TempPte);
    }

    return (PVOID)((ULONG_PTR)MiGetVirtualAddressMappedByPte(PointerPte) + BYTE_OFFSET(PhysicalAddress.LowPart));
}

VOID
NTAPI
MmUnmapIoSpace(
    _In_ PVOID BaseAddress,
    _In_ SIZE_T NumberOfBytes)
{
    PFN_NUMBER Pages;

    if (!BaseAddress) return;

    //
    // Some callers hand back KSEG0 addresses they never mapped
    //
    if (MI_IS_KSEG0_ADDRESS(BaseAddress)) return;

    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(BaseAddress, NumberOfBytes);
    MiUnmapSystemPtes(PAGE_ALIGN(BaseAddress), Pages);
}

PVOID
NTAPI
MmMapVideoDisplay(
    _In_ PHYSICAL_ADDRESS PhysicalAddress,
    _In_ SIZE_T NumberOfBytes,
    _In_ MEMORY_CACHING_TYPE CacheType)
{
    return MmMapIoSpace(PhysicalAddress, NumberOfBytes, CacheType);
}

VOID
NTAPI
MmUnmapVideoDisplay(
    _In_ PVOID BaseAddress,
    _In_ SIZE_T NumberOfBytes)
{
    MmUnmapIoSpace(BaseAddress, NumberOfBytes);
}

LOGICAL
NTAPI
MmIsIoSpaceActive(
    _In_ PHYSICAL_ADDRESS StartAddress,
    _In_ SIZE_T NumberOfBytes)
{
    UNREFERENCED_PARAMETER(StartAddress);
    UNREFERENCED_PARAMETER(NumberOfBytes);
    return FALSE;
}

/* EOF */
