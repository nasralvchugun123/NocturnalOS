/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Controller-visible memory: allocation, layout and address translation
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

static ULONG NvmeRingBytes(ULONG Depth, ULONG EntrySize)
{
    return NVME_ALIGN_UP(Depth * EntrySize, NVME_PAGE_SIZE);
}

/* Fill the offsets of every region and return the total size. */
static ULONG NvmeDmaLayout(PNVME_DMA D, ULONG AdminDepth, ULONG IoDepth)
{
    ULONG Off = 0;

    D->OffAdminSq = Off;
    Off += NvmeRingBytes(AdminDepth, sizeof(NVME_COMMAND));

    D->OffAdminCq = Off;
    Off += NvmeRingBytes(AdminDepth, sizeof(NVME_COMPLETION));

    D->OffIoSq = Off;
    Off += NvmeRingBytes(IoDepth, sizeof(NVME_COMMAND));

    D->OffIoCq = Off;
    Off += NvmeRingBytes(IoDepth, sizeof(NVME_COMPLETION));

    D->OffIdent = Off;
    Off += NVME_PAGE_SIZE;

    D->OffPrp = Off;
    Off += NVME_ALIGN_UP(IoDepth * NVME_PRP_SLOT_SIZE, NVME_PAGE_SIZE);

    return Off;
}

BOOLEAN NvmeDmaAttach(PNVME_EXT E, PPORT_CONFIGURATION_INFORMATION Config)
{
    PNVME_DMA D = &E->Dma;
    SCSI_PHYSICAL_ADDRESS Phys;
    PUCHAR Mem;
    ULONG Len = 0;
    ULONG Offset;

    D->Size = NvmeDmaLayout(D, E->Caps.AdminDepth, E->Caps.IoDepth);

    /* one extra page so the block can be aligned to a page boundary */
    Mem = (PUCHAR)ScsiPortGetUncachedExtension(E, Config, D->Size + NVME_PAGE_SIZE);
    if (Mem == NULL)
    {
        NVME_ERR("cannot allocate %lu bytes of DMA memory\n", (ULONG)(D->Size + NVME_PAGE_SIZE));
        return FALSE;
    }

    Phys = ScsiPortGetPhysicalAddress(E, NULL, Mem, &Len);
    Offset = (NVME_PAGE_SIZE - (ULONG)(Phys.QuadPart & (NVME_PAGE_SIZE - 1))) & (NVME_PAGE_SIZE - 1);
    if (Len < Offset + D->Size)
    {
        NVME_ERR("DMA memory is not physically contiguous\n");
        return FALSE;
    }

    D->Base = Mem + Offset;
    D->BasePhys = (ULONGLONG)Phys.QuadPart + Offset;
    D->Ident = D->Base + D->OffIdent;
    D->PrpBase = D->Base + D->OffPrp;

    NvmeQueueInit(E, &E->AdminQ, 0, E->Caps.AdminDepth,
                  D->Base + D->OffAdminSq, D->Base + D->OffAdminCq);
    NvmeQueueInit(E, &E->IoQ, 1, E->Caps.IoDepth,
                  D->Base + D->OffIoSq, D->Base + D->OffIoCq);

    return TRUE;
}

ULONGLONG NvmeDmaPhys(PNVME_EXT E, PVOID Ptr)
{
    return E->Dma.BasePhys + (ULONGLONG)((PUCHAR)Ptr - E->Dma.Base);
}

PULONGLONG NvmeDmaPrpSlot(PNVME_EXT E, ULONG Cid)
{
    return (PULONGLONG)(E->Dma.PrpBase + Cid * NVME_PRP_SLOT_SIZE);
}
