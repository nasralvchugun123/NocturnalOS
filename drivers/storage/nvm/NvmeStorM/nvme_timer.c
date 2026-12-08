/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Completion/watchdog timer (also the only completion path in polled mode)
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

/* After this many completions found by the timer alone we suspect a dead IRQ. */
#define NVME_IRQ_SUSPECT_COUNT  32

static VOID NTAPI NvmeTimerRoutine(PVOID Context)
{
    PNVME_EXT E = (PNVME_EXT)Context;
    ULONG Reaped;

    E->TimerArmed = FALSE;

    if (!E->Started)
        return;

    E->Ticks++;

    /* completions the interrupt did not pick up (or all of them when polled) */
    Reaped = NvmeIoProcess(E);
    if (Reaped != 0)
    {
        ULONG Before = E->Stats.TimerReaped;

        E->Stats.TimerReaped += Reaped;

        if (!E->Polled && E->Stats.IsrReaped == 0 &&
            Before < NVME_IRQ_SUSPECT_COUNT && E->Stats.TimerReaped >= NVME_IRQ_SUSPECT_COUNT)
        {
            NVME_ERR("no interrupts seen, polling from now on\n");
            E->Polled = TRUE;
        }
    }

    if ((E->Ticks & NVME_WATCHDOG_MASK) == 0)
    {
        if (NvmeCtrlIsFatal(E))
        {
            NVME_ERR("controller fatal status, resetting\n");
            NvmeResetController(E, SRB_STATUS_ERROR, TRUE);
        }
        else if (NvmeIoExpired(E))
        {
            NVME_ERR("command timeout, resetting controller\n");
            E->Stats.Timeouts++;
            NvmeResetController(E, SRB_STATUS_TIMEOUT, TRUE);
        }
    }

    if (E->Started && E->Active != 0)
        NvmeTimerArm(E);
}

VOID NvmeTimerArm(PNVME_EXT E)
{
    if (!E->TimerArmed)
    {
        E->TimerArmed = TRUE;
        ScsiPortNotification(RequestTimerCall, E, NvmeTimerRoutine, NVME_TIMER_US);
    }
}
