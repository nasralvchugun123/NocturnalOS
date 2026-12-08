/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Cache flush and controller shutdown handling
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

VOID NvmeFlushSrb(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb)
{
    PNVME_NS_INFO Ns = NvmeNsFromSrb(E, Srb);

    if (Ns == NULL)
    {
        NvmeComplete(E, Srb, SRB_STATUS_SELECTION_TIMEOUT);
        return;
    }

    Srb->ScsiStatus = SCSISTAT_GOOD;

    if (!E->Ctrl.HasVwc)
    {
        NvmeComplete(E, Srb, SRB_STATUS_SUCCESS);
        return;
    }

    NvmeIoSubmitFlush(E, Srb, Ns);
}

VOID NvmeShutdownSrb(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb)
{
    ULONG AllLuns = (1UL << E->NsCount) - 1;
    ULONG Lun = Srb->Lun;

    NvmeFlushSrb(E, Srb);

    /* the flush has to reach the media before anything else happens */
    NvmeIoWaitIdle(E, NVME_FLUSH_WAIT_MS);

#if NVME_SHUTDOWN_NOTIFY
    if (Lun < E->NsCount)
        E->ShutdownMask |= 1UL << Lun;

    if ((E->ShutdownMask & AllLuns) == AllLuns && E->Active == 0)
    {
        E->Started = FALSE;
        NvmeCtrlShutdown(E);
        E->ShutdownDone = TRUE;
        NVME_INFO("controller shut down (%lu reads, %lu writes, %lu flushes, %lu errors)\n",
                  E->Stats.Reads, E->Stats.Writes, E->Stats.Flushes, E->Stats.Errors);
    }
#else
    UNREFERENCED_PARAMETER(AllLuns);
    UNREFERENCED_PARAMETER(Lun);
#endif
}
