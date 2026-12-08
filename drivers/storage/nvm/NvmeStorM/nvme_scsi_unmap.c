/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     UNMAP (TRIM) to Dataset Management
 * COPYRIGHT:   Copyright 2026 Nasral vchugun
 */

#include "nvmestorm.h"

VOID NvmeScsiUnmap(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, PNVME_NS_INFO Ns)
{
    PUCHAR Cdb = Srb->Cdb;
    PUCHAR List = (PUCHAR)Srb->DataBuffer;
    ULONG ParamLen = ((ULONG)Cdb[7] << 8) | Cdb[8];
    ULONG DescLen, Count, i;

    if (!E->Ctrl.HasDsm)
    {
        /* ILLEGAL REQUEST, INVALID COMMAND OPERATION CODE */
        NvmeCompleteSense(E, Srb, 0x05, 0x20, 0x00);
        return;
    }

    if (ParamLen > Srb->DataTransferLength)
        ParamLen = Srb->DataTransferLength;

    /* An empty list is fine */
    if (ParamLen < 8 || List == NULL)
    {
        NvmeComplete(E, Srb, SRB_STATUS_SUCCESS);
        return;
    }

    DescLen = ((ULONG)List[2] << 8) | List[3];
    if (DescLen > ParamLen - 8)
        DescLen = ParamLen - 8;
    Count = DescLen / 16;

    if (Count > NVME_DSM_MAX_RANGES)
    {
        /* ILLEGAL REQUEST, INVALID FIELD IN PARAMETER LIST */
        NvmeCompleteSense(E, Srb, 0x05, 0x26, 0x00);
        return;
    }

    for (i = 0; i < Count; i++)
    {
        ULONGLONG Lba = Be64(List + 8 + 16 * i);
        ULONG Blocks = Be32(List + 8 + 16 * i + 8);

        if (Lba > Ns->Blocks || Blocks > Ns->Blocks - Lba)
        {
            /* ILLEGAL REQUEST, LBA OUT OF RANGE */
            NvmeCompleteSense(E, Srb, 0x05, 0x21, 0x00);
            return;
        }
    }

    NvmeIoSubmitDsm(E, Srb, Ns, List + 8, Count);
}
