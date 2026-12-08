/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Controller register access and doorbell addressing
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_REGS_H_
#define _NVME_REGS_H_

ULONG NvmeRd(PNVME_EXT E, ULONG Off);
VOID NvmeWr(PNVME_EXT E, ULONG Off, ULONG Value);
ULONGLONG NvmeRd64(PNVME_EXT E, ULONG Off);
VOID NvmeWr64(PNVME_EXT E, ULONG Off, ULONGLONG Value);

ULONG NvmeSqDoorbell(PNVME_EXT E, ULONG Qid);
ULONG NvmeCqDoorbell(PNVME_EXT E, ULONG Qid);

/*
 * Poll CSTS until (CSTS & Mask) == Value. Fails on timeout, when the device
 * reads back all ones (removed) and, if FailOnFatal is set, on CSTS.CFS.
 */
BOOLEAN NvmeWaitCsts(PNVME_EXT E, ULONG Mask, ULONG Value, ULONG TimeoutMs, BOOLEAN FailOnFatal);

#endif
