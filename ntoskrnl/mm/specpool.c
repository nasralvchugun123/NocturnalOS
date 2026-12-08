/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Special pool (verifier allocations)
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * Special pool is not provided: every query reports ordinary pool and
 * allocations fall back to the regular allocator.
 */

/* SPECIAL POOL **************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeSpecialPool(VOID)
{
    MiSpecialPoolStart = NULL;
    MiSpecialPoolEnd = NULL;
}

BOOLEAN
NTAPI
MmUseSpecialPool(
    _In_ SIZE_T NumberOfBytes,
    _In_ ULONG Tag)
{
    UNREFERENCED_PARAMETER(NumberOfBytes);
    UNREFERENCED_PARAMETER(Tag);
    return FALSE;
}

PVOID
NTAPI
MmAllocateSpecialPool(
    _In_ SIZE_T NumberOfBytes,
    _In_ ULONG Tag,
    _In_ POOL_TYPE PoolType,
    _In_ ULONG SpecialType)
{
    UNREFERENCED_PARAMETER(NumberOfBytes);
    UNREFERENCED_PARAMETER(Tag);
    UNREFERENCED_PARAMETER(PoolType);
    UNREFERENCED_PARAMETER(SpecialType);
    return NULL;
}

VOID
NTAPI
MmFreeSpecialPool(
    _In_ PVOID P)
{
    KeBugCheckEx(BAD_POOL_CALLER, 0x40, (ULONG_PTR)P, 0, 0);
}

BOOLEAN
NTAPI
MmIsSpecialPoolAddress(
    _In_ PVOID P)
{
    UNREFERENCED_PARAMETER(P);
    return FALSE;
}

BOOLEAN
NTAPI
MmIsSpecialPoolAddressFree(
    _In_ PVOID P)
{
    UNREFERENCED_PARAMETER(P);
    return FALSE;
}

/* EOF */
