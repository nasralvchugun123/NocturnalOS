/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Identify Controller/Namespace parsing
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

BOOLEAN NvmeIdentController(PNVME_EXT E)
{
    PUCHAR Id = E->Dma.Ident;
    PNVME_CTRL_INFO C = &E->Ctrl;
    ULONG Mdts;

    if (!NvmeAdminIdentify(E, NVME_CNS_CONTROLLER, 0))
        return FALSE;

    NvmeCopyText(C->Serial, Id + NVME_ID_CTRL_SN, sizeof(C->Serial));
    NvmeCopyText(C->Model, Id + NVME_ID_CTRL_MN, sizeof(C->Model));
    NvmeCopyText(C->Revision, Id + NVME_ID_CTRL_FR, sizeof(C->Revision));
    NvmeCopyText(C->Product, Id + NVME_ID_CTRL_MN, sizeof(C->Product));
    NvmeSetText(C->Vendor, sizeof(C->Vendor), "NVMe");

    C->NamespaceCount = Le32(Id + NVME_ID_CTRL_NN);
    C->HasVwc = (Id[NVME_ID_CTRL_VWC] & 1) ? TRUE : FALSE;
    C->HasDsm = (Id[NVME_ID_CTRL_ONCS] & NVME_ONCS_DSM) ? TRUE : FALSE;

    /* MDTS is a power of two in units of the minimum page size (4 KiB) */
    Mdts = Id[NVME_ID_CTRL_MDTS];
    C->MaxTransfer = NVME_MAX_XFER;
    if (Mdts != 0 && Mdts < 16)
    {
        ULONG Limit = NVME_PAGE_SIZE << Mdts;

        if (Limit < C->MaxTransfer)
            C->MaxTransfer = Limit;
    }

    return TRUE;
}

/* Identify one namespace; returns FALSE when it cannot be exposed. */
static BOOLEAN NvmeIdentNsOne(PNVME_EXT E, ULONG Nsid, PNVME_NS_INFO Ns)
{
    PUCHAR Id = E->Dma.Ident;
    ULONGLONG Blocks;
    ULONG Flbas;
    ULONG Format;
    ULONG Lbaf;
    ULONG Meta;
    ULONG Shift;
    ULONG Pi;

    if (!NvmeAdminIdentify(E, NVME_CNS_NAMESPACE, Nsid))
        return FALSE;

    Blocks = Le64(Id + NVME_ID_NS_NSZE);

    /* FLBAS bits 3:0 select the format, bits 6:5 extend it past 16 formats */
    Flbas = Id[NVME_ID_NS_FLBAS];
    Format = (Flbas & 0x0F) | (((Flbas >> 5) & 3) << 4);
    if (Format > Id[NVME_ID_NS_NLBAF])
        return FALSE;

    Lbaf = Le32(Id + NVME_ID_NS_LBAF + 4 * Format);
    Meta = Lbaf & 0xFFFF;
    Shift = (Lbaf >> 16) & 0xFF;
    if (Shift < 9 || Shift > 16 || Blocks == 0)
        return FALSE;

    /* metadata interleaved with the data (extended LBA) cannot be mapped to SCSI */
    if ((Flbas & 0x10) && Meta != 0)
    {
        NVME_ERR("nsid %lu uses extended LBAs, skipped\n", Nsid);
        return FALSE;
    }

    /* protection information is only handled in the "controller does it" form */
    Pi = Id[NVME_ID_NS_DPS] & 7;
    if (Pi != 0 && Meta != 8)
    {
        NVME_ERR("nsid %lu has unsupported protection information, skipped\n", Nsid);
        return FALSE;
    }

    if ((1UL << Shift) > E->Ctrl.MaxTransfer)
        return FALSE;

    NvmeZero(Ns, sizeof(*Ns));
    Ns->Nsid = Nsid;
    Ns->Blocks = Blocks;
    Ns->BlockSize = 1UL << Shift;
    Ns->PiType = (UCHAR)Pi;

    NvmeCopy(Ns->Nguid, Id + NVME_ID_NS_NGUID, sizeof(Ns->Nguid));
    NvmeCopy(Ns->Eui64, Id + NVME_ID_NS_EUI64, sizeof(Ns->Eui64));
    Ns->HasNguid = !NvmeIsZero(Ns->Nguid, sizeof(Ns->Nguid));
    Ns->HasEui64 = !NvmeIsZero(Ns->Eui64, sizeof(Ns->Eui64));

    return TRUE;
}

BOOLEAN NvmeIdentNamespaces(PNVME_EXT E)
{
    ULONG List[NVME_MAX_NAMESPACES];
    ULONG Count = 0;
    ULONG i;

    E->NsCount = 0;

    /* the active list needs NVMe 1.1; on failure fall back to NSID 1 */
    if (NvmeAdminIdentify(E, NVME_CNS_ACTIVE_NSLIST, 0))
    {
        for (i = 0; i < NVME_PAGE_SIZE / 4 && Count < NVME_MAX_NAMESPACES; i++)
        {
            ULONG Nsid = Le32(E->Dma.Ident + 4 * i);

            if (Nsid == 0)
                break;

            List[Count++] = Nsid;
        }
    }

    if (Count == 0)
    {
        List[0] = 1;
        Count = 1;
    }

    for (i = 0; i < Count; i++)
    {
        if (NvmeIdentNsOne(E, List[i], &E->Ns[E->NsCount]))
            E->NsCount++;
    }

    if (E->NsCount == 0)
    {
        NVME_ERR("no usable namespace\n");
        return FALSE;
    }

    return TRUE;
}

PNVME_NS_INFO NvmeNsFromSrb(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb)
{
    if (Srb->PathId != 0 || Srb->TargetId != 0 || Srb->Lun >= E->NsCount)
        return NULL;

    return &E->Ns[Srb->Lun];
}
