/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     MODE SENSE (6/10) with the caching mode page
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

#define NVME_MODE_PAGE_CACHING  0x08
#define NVME_MODE_PAGE_ALL      0x3F

VOID NvmeScsiModeSense(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb)
{
    PUCHAR Cdb = Srb->Cdb;
    UCHAR Buf[24];
    BOOLEAN Ten = (Cdb[0] == NVME_SOP_MODE_SENSE10) ? TRUE : FALSE;
    ULONG Hdr = Ten ? 8 : 4;
    ULONG Total = Hdr;
    ULONG Page = Cdb[2] & 0x3F;
    ULONG Alloc = Ten ? (((ULONG)Cdb[7] << 8) | (ULONG)Cdb[8]) : (ULONG)Cdb[4];

    NvmeZero(Buf, sizeof(Buf));

    /* no block descriptors; only the caching page is implemented */
    if (Page == NVME_MODE_PAGE_CACHING || Page == NVME_MODE_PAGE_ALL)
    {
        PUCHAR P = Buf + Hdr;

        P[0] = NVME_MODE_PAGE_CACHING;
        P[1] = 0x0A;
        P[2] = E->Ctrl.HasVwc ? 0x04 : 0x00;        /* WCE */
        Total += 12;
    }

    if (!Ten)
    {
        Buf[0] = (UCHAR)(Total - 1);                /* mode data length */
        Buf[2] = 0x10;                              /* DPOFUA */
    }
    else
    {
        PutBe16(Buf, Total - 2);
        Buf[3] = 0x10;                              /* DPOFUA */
    }

    if (Total > Alloc)
        Total = Alloc;

    NvmeScsiCopyOut(E, Srb, Buf, Total);
}
