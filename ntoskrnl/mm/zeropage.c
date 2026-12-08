/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Zero page thread
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* GLOBALS *******************************************************************/

//
// Pages taken off the free list per PFN lock hold
//
#define MI_ZERO_BATCH                       16

/* FUNCTIONS *****************************************************************/

static
ULONG
MiZeroPageBatch(
    _Inout_ PULONG Color)
{
    PFN_NUMBER Pages[MI_ZERO_BATCH];
    ULONG Count, i;
    KIRQL OldIrql;
    PVOID Va;

    //
    // Take a batch of dirty free pages. Stop early when the zeroed list has
    // what it needs and memory is not plentiful: zeroing then only burns
    // cycles that a fault would spend anyway.
    //
    OldIrql = MiAcquirePfnLock();
    for (Count = 0; Count < MI_ZERO_BATCH; Count++)
    {
        Pages[Count] = MiRemoveFreePageForZeroing(*Color);
        if (!Pages[Count]) break;

        //
        // Keep the frame out of everyone's way while it is being zeroed
        //
        MI_PFN_ELEMENT(Pages[Count])->u3.e1.PageLocation = TransitionPage;
        *Color = (*Color + 1) & MmSecondaryColorMask;
    }

    if (Count == 0) MmZeroingPageThreadActive = FALSE;
    MiReleasePfnLock(OldIrql);

    if (Count == 0) return 0;

    for (i = 0; i < Count; i++)
    {
        KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
        Va = MiMapPageInHyperSpaceAtDpc(NULL, Pages[i]);
        RtlZeroMemory(Va, PAGE_SIZE);
        MiUnmapPageInHyperSpaceFromDpc(NULL, Va);
        KeLowerIrql(OldIrql);
    }

    OldIrql = MiAcquirePfnLock();
    for (i = 0; i < Count; i++)
    {
        MiInsertPageInZeroedList(Pages[i]);
    }
    MiReleasePfnLock(OldIrql);

    return Count;
}

DECLSPEC_NORETURN
VOID
NTAPI
MmZeroPageThread(VOID)
{
    PKTHREAD Thread = KeGetCurrentThread();
    ULONG Color = 0;

    //
    // Lowest priority in the system: zeroing only happens on idle cycles
    //
    Thread->BasePriority = 0;
    KeSetPriorityThread(Thread, 0);

    for (;;)
    {
        KeWaitForSingleObject(&MmZeroingPageEvent, WrFreePage, KernelMode, FALSE, NULL);

        while (MiZeroPageBatch(&Color))
        {
            //
            // Let anything that became ready run between batches
            //
            if (KeGetCurrentPrcb()->NextThread) YieldProcessor();
        }
    }
}

VOID
NTAPI
MiZeroInParallel(VOID)
{
    //
    // Boot-time zeroing is left to the zero page thread
    //
    KeSetEvent(&MmZeroingPageEvent, IO_NO_INCREMENT, FALSE);
}

/* EOF */
