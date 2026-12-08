/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Large page frames
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* GLOBALS *******************************************************************/

#define MI_LARGE_PAGE_FRAMES                (MI_LARGE_PAGE_SIZE >> PAGE_SHIFT)

/* INITIALIZATION ************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeLargePageSupport(VOID)
{
    //
    // Every x64 processor maps 2 MB pages
    //
    MmLargePagesSupported = TRUE;
    MmLargePageMinimum = (ULONG)MI_LARGE_PAGE_SIZE;
}

/* FRAMES ********************************************************************/

PFN_NUMBER
NTAPI
MiAllocateLargePage(
    _In_ ULONG Color,
    _In_ MI_PFN_CACHE_ATTRIBUTE CacheAttribute)
{
    PFN_NUMBER BasePage, i;

    UNREFERENCED_PARAMETER(Color);
    UNREFERENCED_PARAMETER(CacheAttribute);

    //
    // A boundary of the run's own size forces alignment
    //
    BasePage = MiFindContiguousPages(0, MmHighestPhysicalPage, MI_LARGE_PAGE_FRAMES, MI_LARGE_PAGE_FRAMES, MmCached);
    if (!BasePage) return 0;

    for (i = 0; i < MI_LARGE_PAGE_FRAMES; i++) MiZeroPhysicalPage(BasePage + i);
    return BasePage;
}

VOID
NTAPI
MiFreeLargePage(
    _In_ PFN_NUMBER BasePage)
{
    MiFreeContiguousPages(BasePage, MI_LARGE_PAGE_FRAMES);
}

/* EOF */
