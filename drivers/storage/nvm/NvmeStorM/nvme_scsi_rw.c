/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     READ/WRITE (6/10/12/16) CDB decoding and validation
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

static BOOLEAN NvmeDecodeRw(const UCHAR *Cdb, PUCHAR Op, PULONGLONG Lba, PULONG Blocks, PBOOLEAN Fua)
{
    *Fua = FALSE;

    switch (Cdb[0])
    {
        case NVME_SOP_READ6:
        case NVME_SOP_WRITE6:
            *Op = (Cdb[0] == NVME_SOP_READ6) ? NVME_CMD_READ : NVME_CMD_WRITE;
            *Lba = ((ULONG)(Cdb[1] & 0x1F) << 16) | ((ULONG)Cdb[2] << 8) | (ULONG)Cdb[3];
            *Blocks = Cdb[4] ? Cdb[4] : 256;            /* 0 means 256 blocks */
            return TRUE;

        case NVME_SOP_READ10:
        case NVME_SOP_WRITE10:
            *Op = (Cdb[0] == NVME_SOP_READ10) ? NVME_CMD_READ : NVME_CMD_WRITE;
            *Lba = Be32(Cdb + 2);
            *Blocks = ((ULONG)Cdb[7] << 8) | (ULONG)Cdb[8];
            *Fua = (Cdb[1] & 0x08) ? TRUE : FALSE;
            return TRUE;

        case NVME_SOP_READ12:
        case NVME_SOP_WRITE12:
            *Op = (Cdb[0] == NVME_SOP_READ12) ? NVME_CMD_READ : NVME_CMD_WRITE;
            *Lba = Be32(Cdb + 2);
            *Blocks = Be32(Cdb + 6);
            *Fua = (Cdb[1] & 0x08) ? TRUE : FALSE;
            return TRUE;

        case NVME_SOP_READ16:
        case NVME_SOP_WRITE16:
            *Op = (Cdb[0] == NVME_SOP_READ16) ? NVME_CMD_READ : NVME_CMD_WRITE;
            *Lba = Be64(Cdb + 2);
            *Blocks = Be32(Cdb + 10);
            *Fua = (Cdb[1] & 0x08) ? TRUE : FALSE;
            return TRUE;
    }

    return FALSE;
}

VOID NvmeScsiReadWrite(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, PNVME_NS_INFO Ns)
{
    UCHAR Op;
    ULONGLONG Lba;
    ULONG Blocks;
    ULONG Bytes;
    BOOLEAN Fua;

    if (!NvmeDecodeRw(Srb->Cdb, &Op, &Lba, &Blocks, &Fua))
    {
        NvmeCompleteSense(E, Srb, 0x05, 0x20, 0x00);
        return;
    }

    if (Blocks == 0)
    {
        Srb->DataTransferLength = 0;
        NvmeComplete(E, Srb, SRB_STATUS_SUCCESS);
        return;
    }

    /* LBA OUT OF RANGE */
    if (Lba >= Ns->Blocks || (ULONGLONG)Blocks > Ns->Blocks - Lba)
    {
        NvmeCompleteSense(E, Srb, 0x05, 0x21, 0x00);
        return;
    }

    /* the port driver splits at MaximumTransferLength, so this is a safety net */
    if (Blocks > E->Ctrl.MaxTransfer / Ns->BlockSize)
    {
        NvmeComplete(E, Srb, SRB_STATUS_INVALID_REQUEST);
        return;
    }

    Bytes = Blocks * Ns->BlockSize;
    if (Bytes > Srb->DataTransferLength)
    {
        NvmeComplete(E, Srb, SRB_STATUS_INVALID_REQUEST);
        return;
    }

    NvmeIoSubmitRw(E, Srb, Ns, Op, Lba, Blocks, Fua);
}
