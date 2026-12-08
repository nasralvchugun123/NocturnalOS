/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     SCSI command translation layer (dispatcher and handlers)
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_SCSI_H_
#define _NVME_SCSI_H_

/* ---- SCSI operation codes handled by the translation layer ---------------- */

#define NVME_SOP_TEST_UNIT_READY        0x00
#define NVME_SOP_REQUEST_SENSE          0x03
#define NVME_SOP_READ6                  0x08
#define NVME_SOP_WRITE6                 0x0A
#define NVME_SOP_INQUIRY                0x12
#define NVME_SOP_MODE_SELECT6           0x15
#define NVME_SOP_MODE_SENSE6            0x1A
#define NVME_SOP_START_STOP_UNIT        0x1B
#define NVME_SOP_PREVENT_ALLOW_REMOVAL  0x1E
#define NVME_SOP_READ_CAPACITY10        0x25
#define NVME_SOP_READ10                 0x28
#define NVME_SOP_WRITE10                0x2A
#define NVME_SOP_VERIFY10               0x2F
#define NVME_SOP_SYNC_CACHE10           0x35
#define NVME_SOP_UNMAP                  0x42
#define NVME_SOP_MODE_SELECT10          0x55
#define NVME_SOP_MODE_SENSE10           0x5A
#define NVME_SOP_READ16                 0x88
#define NVME_SOP_WRITE16                0x8A
#define NVME_SOP_VERIFY16               0x8F
#define NVME_SOP_SYNC_CACHE16           0x91
#define NVME_SOP_SERVICE_ACTION_IN16    0x9E
#define NVME_SOP_REPORT_LUNS            0xA0
#define NVME_SOP_READ12                 0xA8
#define NVME_SOP_WRITE12                0xAA

#define NVME_SA_READ_CAPACITY16         0x10

/* ---- scsi.c: dispatcher ---------------------------------------------------- */

/* Translate and execute one SRB_FUNCTION_EXECUTE_SCSI request. */
VOID NvmeScsiExecute(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb);

/*
 * Copy a response into the SRB data buffer (clipped to the buffer size),
 * set DataTransferLength and complete the SRB with SRB_STATUS_SUCCESS.
 */
VOID NvmeScsiCopyOut(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, const UCHAR *Src, ULONG Len);

/* ---- scsi_rw.c ------------------------------------------------------------- */

VOID NvmeScsiReadWrite(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, PNVME_NS_INFO Ns);

/* ---- scsi_inquiry.c -------------------------------------------------------- */

VOID NvmeScsiInquiry(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, PNVME_NS_INFO Ns);

/* ---- scsi_mode.c ----------------------------------------------------------- */

VOID NvmeScsiModeSense(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb);

/* ---- scsi_misc.c ----------------------------------------------------------- */

VOID NvmeScsiRequestSense(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb);
VOID NvmeScsiReadCapacity10(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, PNVME_NS_INFO Ns);
VOID NvmeScsiReadCapacity16(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, PNVME_NS_INFO Ns);
VOID NvmeScsiReportLuns(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb);

/* ---- scsi_unmap.c ---------------------------------------------------------- */

VOID NvmeScsiUnmap(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, PNVME_NS_INFO Ns);

#endif
