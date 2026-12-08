/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Controller bring-up, shutdown and health checks
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_CTRL_H_
#define _NVME_CTRL_H_

/* Parse CAP/VS, validate them and choose queue depths. */
BOOLEAN NvmeCtrlReadCaps(PNVME_EXT E);

/* CC.EN = 0 and wait for CSTS.RDY = 0. */
BOOLEAN NvmeCtrlDisable(PNVME_EXT E);

/* Reset, program the admin queue, CC.EN = 1 and wait for CSTS.RDY = 1. */
BOOLEAN NvmeCtrlEnable(PNVME_EXT E);

/*
 * Full bring-up: enable, (optionally) Identify, set queue count, create the
 * I/O queues. FirstTime is TRUE from FindAdapter and FALSE for later resets,
 * where the discovered namespaces are kept as they are.
 */
BOOLEAN NvmeCtrlStart(PNVME_EXT E, BOOLEAN FirstTime);

/* Disable the controller without waiting (error paths). */
VOID NvmeCtrlStop(PNVME_EXT E);

/* CC.SHN = normal shutdown; waits for CSTS.SHST = complete. */
VOID NvmeCtrlShutdown(PNVME_EXT E);

/* CSTS.CFS is set or the device is gone (register reads all ones). */
BOOLEAN NvmeCtrlIsFatal(PNVME_EXT E);

#endif
