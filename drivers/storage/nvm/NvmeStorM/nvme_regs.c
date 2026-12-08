/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Controller register access and doorbell addressing
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

ULONG NvmeRd(PNVME_EXT E, ULONG Off)
{
    return ScsiPortReadRegisterUlong((PULONG)(E->Regs + Off));
}

VOID NvmeWr(PNVME_EXT E, ULONG Off, ULONG Value)
{
    ScsiPortWriteRegisterUlong((PULONG)(E->Regs + Off), Value);
}

ULONGLONG NvmeRd64(PNVME_EXT E, ULONG Off)
{
    ULONG Lo = NvmeRd(E, Off);
    ULONG Hi = NvmeRd(E, Off + 4);

    return ((ULONGLONG)Hi << 32) | (ULONGLONG)Lo;
}

VOID NvmeWr64(PNVME_EXT E, ULONG Off, ULONGLONG Value)
{
    NvmeWr(E, Off, (ULONG)Value);
    NvmeWr(E, Off + 4, (ULONG)(Value >> 32));
}

ULONG NvmeSqDoorbell(PNVME_EXT E, ULONG Qid)
{
    return NVME_REG_DOORBELL + (2 * Qid) * E->Caps.DbStride;
}

ULONG NvmeCqDoorbell(PNVME_EXT E, ULONG Qid)
{
    return NVME_REG_DOORBELL + (2 * Qid + 1) * E->Caps.DbStride;
}

BOOLEAN NvmeWaitCsts(PNVME_EXT E, ULONG Mask, ULONG Value, ULONG TimeoutMs, BOOLEAN FailOnFatal)
{
    ULONG i;
    ULONG Limit = TimeoutMs * 10;

    for (i = 0; i < Limit; i++)
    {
        ULONG Csts = NvmeRd(E, NVME_REG_CSTS);

        if (Csts == 0xFFFFFFFF)
            return FALSE;

        if (FailOnFatal && (Csts & NVME_CSTS_CFS))
            return FALSE;

        if ((Csts & Mask) == Value)
            return TRUE;

        ScsiPortStallExecution(100);
    }

    return FALSE;
}
