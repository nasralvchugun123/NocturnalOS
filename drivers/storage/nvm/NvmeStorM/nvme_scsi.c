/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     SCSI command translation layer (dispatcher and handlers)
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

VOID NvmeScsiCopyOut(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, const UCHAR *Src, ULONG Len)
{
    ULONG N = Len;

    if (N > Srb->DataTransferLength)
        N = Srb->DataTransferLength;

    if (N != 0)
        NvmeCopy(Srb->DataBuffer, Src, N);

    Srb->DataTransferLength = N;
    Srb->ScsiStatus = SCSISTAT_GOOD;
    NvmeComplete(E, Srb, SRB_STATUS_SUCCESS);
}

VOID NvmeScsiExecute(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb)
{
    PUCHAR Cdb = Srb->Cdb;
    PNVME_NS_INFO Ns = NvmeNsFromSrb(E, Srb);

    /* only target 0, LUN 0..NsCount-1 exist */
    if (Ns == NULL)
    {
        NvmeComplete(E, Srb, SRB_STATUS_SELECTION_TIMEOUT);
        return;
    }

    Srb->ScsiStatus = SCSISTAT_GOOD;

    switch (Cdb[0])
    {
        case NVME_SOP_READ6:
        case NVME_SOP_WRITE6:
        case NVME_SOP_READ10:
        case NVME_SOP_WRITE10:
        case NVME_SOP_READ12:
        case NVME_SOP_WRITE12:
        case NVME_SOP_READ16:
        case NVME_SOP_WRITE16:
            NvmeScsiReadWrite(E, Srb, Ns);
            return;

        /* nothing to do for a flash device: report success */
        case NVME_SOP_TEST_UNIT_READY:
        case NVME_SOP_START_STOP_UNIT:
        case NVME_SOP_PREVENT_ALLOW_REMOVAL:
        case NVME_SOP_MODE_SELECT6:
        case NVME_SOP_MODE_SELECT10:
        case NVME_SOP_VERIFY10:
        case NVME_SOP_VERIFY16:
            NvmeComplete(E, Srb, SRB_STATUS_SUCCESS);
            return;

        case NVME_SOP_SYNC_CACHE10:
        case NVME_SOP_SYNC_CACHE16:
            NvmeFlushSrb(E, Srb);
            return;

        case NVME_SOP_REQUEST_SENSE:
            NvmeScsiRequestSense(E, Srb);
            return;

        case NVME_SOP_INQUIRY:
            NvmeScsiInquiry(E, Srb, Ns);
            return;

        case NVME_SOP_MODE_SENSE6:
        case NVME_SOP_MODE_SENSE10:
            NvmeScsiModeSense(E, Srb);
            return;

        case NVME_SOP_READ_CAPACITY10:
            NvmeScsiReadCapacity10(E, Srb, Ns);
            return;

        case NVME_SOP_SERVICE_ACTION_IN16:
            if ((Cdb[1] & 0x1F) == NVME_SA_READ_CAPACITY16)
            {
                NvmeScsiReadCapacity16(E, Srb, Ns);
                return;
            }
            break;

        case NVME_SOP_REPORT_LUNS:
            NvmeScsiReportLuns(E, Srb);
            return;

        case NVME_SOP_UNMAP:
            NvmeScsiUnmap(E, Srb, Ns);
            return;
    }

    /* ILLEGAL REQUEST, INVALID COMMAND OPERATION CODE */
    NvmeCompleteSense(E, Srb, 0x05, 0x20, 0x00);
}
