/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Controller reset and recovery
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

BOOLEAN NvmeResetController(PNVME_EXT E, UCHAR SrbStatus, BOOLEAN NotifyPort)
{
    E->Started = FALSE;

    /* a timer call issued before the reset may have been dropped by the port */
    E->TimerArmed = FALSE;

    NvmeIoAbortAll(E, SrbStatus);
    E->Stats.Resets++;

    if (!NvmeCtrlStart(E, FALSE))
    {
        NVME_ERR("controller did not recover from reset\n");
        NvmeCtrlStop(E);
        return FALSE;
    }

    E->Started = TRUE;

    if (!E->Polled && !E->MsiX)
        NvmeWr(E, NVME_REG_INTMC, 1);

    if (NotifyPort)
        ScsiPortNotification(ResetDetected, E);

    return TRUE;
}
