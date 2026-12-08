/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     PRP (physical region page) construction for data transfers
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

/* Physical address of one virtual address inside the SRB data buffer. */
static BOOLEAN NvmePrpResolve(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, PUCHAR Va, PULONGLONG Phys)
{
    SCSI_PHYSICAL_ADDRESS P;
    ULONG Len = 0;

    P = ScsiPortGetPhysicalAddress(E, Srb, Va, &Len);
    if (P.QuadPart == 0)
        return FALSE;

    *Phys = (ULONGLONG)P.QuadPart;
    return TRUE;
}

BOOLEAN NvmePrpBuild(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, ULONG Cid, ULONG Bytes, PNVME_COMMAND Cmd)
{
    PUCHAR Va = (PUCHAR)Srb->DataBuffer;
    PULONGLONG List = NvmeDmaPrpSlot(E, Cid);
    ULONGLONG Phys;
    ULONG Chunk;
    ULONG N = 0;

    if (Bytes == 0 || Va == NULL)
        return FALSE;

    if (!NvmePrpResolve(E, Srb, Va, &Phys))
        return FALSE;

    /* PRP1 may start inside a page but must be dword aligned */
    if (Phys & 3)
        return FALSE;

    Cmd->Prp1 = Phys;
    Cmd->Prp2 = 0;

    Chunk = NVME_PAGE_SIZE - (ULONG)(Phys & (NVME_PAGE_SIZE - 1));
    if (Chunk > Bytes)
        Chunk = Bytes;
    Va += Chunk;
    Bytes -= Chunk;

    if (Bytes == 0)
        return TRUE;

    /* everything after the first chunk starts on a page boundary */
    if (Bytes <= NVME_PAGE_SIZE)
    {
        if (!NvmePrpResolve(E, Srb, Va, &Phys))
            return FALSE;

        Cmd->Prp2 = Phys;
        return TRUE;
    }

    while (Bytes != 0)
    {
        if (N >= NVME_PRP_SLOT_ENTRIES)
            return FALSE;

        if (!NvmePrpResolve(E, Srb, Va, &Phys))
            return FALSE;

        List[N++] = Phys;

        Chunk = (Bytes > NVME_PAGE_SIZE) ? NVME_PAGE_SIZE : Bytes;
        Va += Chunk;
        Bytes -= Chunk;
    }

    Cmd->Prp2 = NvmeDmaPhys(E, List);
    return TRUE;
}
