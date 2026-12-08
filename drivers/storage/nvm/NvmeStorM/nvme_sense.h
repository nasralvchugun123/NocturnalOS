/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     SCSI sense data and NVMe status translation
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_SENSE_H_
#define _NVME_SENSE_H_

/* Fill CHECK CONDITION + fixed format sense data (when the SRB allows it). */
VOID NvmeSetSense(PSCSI_REQUEST_BLOCK Srb, UCHAR Key, UCHAR Asc, UCHAR Ascq);

/* NvmeSetSense followed by NvmeComplete. */
VOID NvmeCompleteSense(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, UCHAR Key, UCHAR Asc, UCHAR Ascq);

/* Translate an NVMe completion status of a failed command into sense data. */
VOID NvmeMapStatus(PSCSI_REQUEST_BLOCK Srb, ULONG Sct, ULONG Sc, UCHAR Opcode);

#endif
