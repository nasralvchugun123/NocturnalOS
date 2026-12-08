/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     SCSI sense data and NVMe status translation
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

/* sense keys */
#define SK_NOT_READY        0x02
#define SK_MEDIUM_ERROR     0x03
#define SK_HARDWARE_ERROR   0x04
#define SK_ILLEGAL_REQUEST  0x05
#define SK_DATA_PROTECT     0x07
#define SK_ABORTED_COMMAND  0x0B
#define SK_MISCOMPARE       0x0E

VOID NvmeSetSense(PSCSI_REQUEST_BLOCK Srb, UCHAR Key, UCHAR Asc, UCHAR Ascq)
{
    PUCHAR S = (PUCHAR)Srb->SenseInfoBuffer;

    Srb->ScsiStatus = SCSISTAT_CHECK_CONDITION;
    Srb->SrbStatus = SRB_STATUS_ERROR;
    Srb->DataTransferLength = 0;

    if (S != NULL &&
        Srb->SenseInfoBufferLength >= 14 &&
        !(Srb->SrbFlags & SRB_FLAGS_DISABLE_AUTOSENSE))
    {
        ULONG Len = Srb->SenseInfoBufferLength;

        if (Len > 18)
            Len = 18;

        NvmeZero(S, Len);
        S[0] = 0x70;                    /* current error, fixed format */
        S[2] = Key;
        S[7] = (UCHAR)(Len - 8);        /* additional sense length */
        S[12] = Asc;
        S[13] = Ascq;

        Srb->SrbStatus |= SRB_STATUS_AUTOSENSE_VALID;
    }
}

VOID NvmeCompleteSense(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, UCHAR Key, UCHAR Asc, UCHAR Ascq)
{
    NvmeSetSense(Srb, Key, Asc, Ascq);
    NvmeComplete(E, Srb, Srb->SrbStatus);
}

VOID NvmeMapStatus(PSCSI_REQUEST_BLOCK Srb, ULONG Sct, ULONG Sc, UCHAR Opcode)
{
    if (Sct == NVME_SCT_GENERIC)
    {
        switch (Sc)
        {
            case NVME_SC_INVALID_OPCODE:
                NvmeSetSense(Srb, SK_ILLEGAL_REQUEST, 0x20, 0x00);
                return;

            case NVME_SC_INVALID_FIELD:
                NvmeSetSense(Srb, SK_ILLEGAL_REQUEST, 0x24, 0x00);
                return;

            case NVME_SC_LBA_RANGE:
            case NVME_SC_CAP_EXCEEDED:
                NvmeSetSense(Srb, SK_ILLEGAL_REQUEST, 0x21, 0x00);
                return;

            case NVME_SC_INVALID_NS:
                NvmeSetSense(Srb, SK_ILLEGAL_REQUEST, 0x25, 0x00);
                return;

            case NVME_SC_NS_NOT_READY:
                NvmeSetSense(Srb, SK_NOT_READY, 0x04, 0x01);
                return;

            case NVME_SC_ABORT_REQUESTED:
            case NVME_SC_ABORT_SQ_DELETED:
                NvmeSetSense(Srb, SK_ABORTED_COMMAND, 0x00, 0x00);
                return;

            case NVME_SC_INTERNAL:
                NvmeSetSense(Srb, SK_HARDWARE_ERROR, 0x44, 0x00);
                return;
        }
    }
    else if (Sct == NVME_SCT_MEDIA)
    {
        switch (Sc)
        {
            case NVME_SC_WRITE_FAULT:
                NvmeSetSense(Srb, SK_MEDIUM_ERROR, 0x03, 0x00);
                return;

            case NVME_SC_UNRECOVERED_READ:
                NvmeSetSense(Srb, SK_MEDIUM_ERROR, 0x11, 0x00);
                return;

            case NVME_SC_COMPARE_FAILED:
                NvmeSetSense(Srb, SK_MISCOMPARE, 0x1D, 0x00);
                return;

            case NVME_SC_ACCESS_DENIED:
                NvmeSetSense(Srb, SK_DATA_PROTECT, 0x27, 0x00);
                return;
        }
    }

    /* anything else: classify by what the command was doing */
    if (Opcode == NVME_CMD_WRITE)
        NvmeSetSense(Srb, SK_MEDIUM_ERROR, 0x0C, 0x00);         /* write error */
    else if (Opcode == NVME_CMD_READ)
        NvmeSetSense(Srb, SK_MEDIUM_ERROR, 0x11, 0x00);         /* unrecovered read error */
    else
        NvmeSetSense(Srb, SK_HARDWARE_ERROR, 0x44, 0x00);       /* internal target failure */
}
