/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Synchronous admin command submission
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_ADMIN_H_
#define _NVME_ADMIN_H_

/*
 * Submit one admin command and poll for its completion. Out (optional)
 * receives the completion entry. Returns TRUE only for a successful status.
 * Only valid while the controller interrupt is masked.
 */
BOOLEAN NvmeAdminCommand(PNVME_EXT E, PNVME_COMMAND Cmd, PNVME_COMPLETION Out);

/* Identify into Dma.Ident (the page is zeroed first). */
BOOLEAN NvmeAdminIdentify(PNVME_EXT E, ULONG Cns, ULONG Nsid);

/* Ask for Nsq submission and Ncq completion queues; Granted gets CDW0. */
BOOLEAN NvmeAdminSetQueueCount(PNVME_EXT E, ULONG Nsq, ULONG Ncq, PULONG Granted);

/* Create I/O completion queue 1 and then submission queue 1. */
BOOLEAN NvmeAdminCreateIoQueues(PNVME_EXT E);

#endif
