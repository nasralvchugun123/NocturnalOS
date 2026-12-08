/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Core source file for SMP management
 * COPYRIGHT:   Copyright 2021 Victor Perevertkin <victor.perevertkin@reactos.org>
 *              Copyright 2021-2023 Justin Miller <justin.miller@reactos.org>
 */

/* INCLUDES ******************************************************************/

#include <hal.h>
#include <smp.h>

#define NDEBUG
#include <debug.h>

/* FUNCTIONS *****************************************************************/

VOID
HalpSetupProcessorsTable(
    _In_ UINT32 NTProcessorNumber)
{
    PKPRCB CurrentPrcb;

    /*
     * Link the Prcb of the current CPU to
     * the current CPUs entry in the global ProcessorIdentity
     */
    CurrentPrcb = KeGetCurrentPrcb();
    HalpProcessorIdentity[NTProcessorNumber].ProcessorPrcb = CurrentPrcb;
    HalpProcessorIdentity[NTProcessorNumber].ProcessorStarted = TRUE;

#ifdef _M_AMD64
    if (NTProcessorNumber != 0)
        HalpSynchronizeProcessorTsc();
#endif
}

/* Sleeping processors are left alone, the kernel accounts the ticks they slept
   through when they wake. Only the time keeping processor needs every tick */
VOID
FASTCALL
HalpBroadcastClockIpi(
    _In_ UCHAR Vector)
{
    PKPRCB Self = KeGetCurrentPrcb();
    KAFFINITY Targets = 0;
    PKPRCB Prcb;
    ULONG i;

    for (i = 0; i < (ULONG)KeNumberProcessors; i++)
    {
        Prcb = HalpProcessorIdentity[i].ProcessorPrcb;
        if (!Prcb || Prcb == Self || Prcb->Sleeping)
            continue;

        Targets |= AFFINITY_MASK(i);
    }

    if (Targets)
        HalRequestIpiSpecifyVector(Targets, Vector);
}
