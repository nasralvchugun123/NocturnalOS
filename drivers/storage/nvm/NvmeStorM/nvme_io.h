/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     I/O engine: command ids, submission, completion and flow control
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_IO_H_
#define _NVME_IO_H_

/* Complete an SRB with the given SRB_STATUS_xxx value. */
VOID NvmeComplete(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, UCHAR Status);

/*
 * Queue a read or write. The caller has validated range, length and buffer
 * size. On failure to queue the SRB is completed here, so there is no result.
 */
VOID NvmeIoSubmitRw(PNVME_EXT E,
                    PSCSI_REQUEST_BLOCK Srb,
                    PNVME_NS_INFO Ns,
                    UCHAR Opcode,
                    ULONGLONG Lba,
                    ULONG Blocks,
                    BOOLEAN Fua);

/* Queue a Flush for one namespace. */
VOID NvmeIoSubmitFlush(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, PNVME_NS_INFO Ns);

/* Queue a Dataset Management deallocate for up to NVME_DSM_MAX_RANGES UNMAP descriptors. */
VOID NvmeIoSubmitDsm(PNVME_EXT E,
                     PSCSI_REQUEST_BLOCK Srb,
                     PNVME_NS_INFO Ns,
                     const UCHAR *Desc,
                     ULONG Count);

/* Reap the I/O completion queue and finish the matching SRBs. Returns the count. */
ULONG NvmeIoProcess(PNVME_EXT E);

/* Poll until nothing is outstanding or the timeout (ms) expires. */
VOID NvmeIoSpinPoll(PNVME_EXT E);
BOOLEAN NvmeIoWaitIdle(PNVME_EXT E, ULONG TimeoutMs);

/* Some outstanding command passed its deadline. */
BOOLEAN NvmeIoExpired(PNVME_EXT E);

/* Complete every outstanding SRB with SrbStatus and forget the commands. */
VOID NvmeIoAbortAll(PNVME_EXT E, UCHAR SrbStatus);

/* Let the port driver send the next request for this LUN (now or when a slot frees up). */
VOID NvmeIoNotifyNext(PNVME_EXT E, ULONG Lun);

#endif
