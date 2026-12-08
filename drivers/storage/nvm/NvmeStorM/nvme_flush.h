/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Cache flush and controller shutdown handling
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_FLUSH_H_
#define _NVME_FLUSH_H_

/*
 * SRB_FUNCTION_FLUSH and SYNCHRONIZE CACHE: send an NVMe Flush when the
 * controller has a volatile write cache, otherwise complete at once.
 */
VOID NvmeFlushSrb(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb);

/*
 * SRB_FUNCTION_SHUTDOWN: flush, wait for it and, once every LUN has been shut
 * down, ask the controller for a normal shutdown (CC.SHN).
 */
VOID NvmeShutdownSrb(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb);

#endif
