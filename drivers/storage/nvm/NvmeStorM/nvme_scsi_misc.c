/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     REQUEST SENSE, READ CAPACITY (10/16) and REPORT LUNS
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

VOID NvmeScsiRequestSense(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb)
{
    UCHAR Buf[18];

    /* every command reports its own sense data, so there is never anything pending */
    NvmeZero(Buf, sizeof(Buf));
    Buf[0] = 0x70;
    Buf[7] = 10;

    NvmeScsiCopyOut(E, Srb, Buf, sizeof(Buf));
}

VOID NvmeScsiReadCapacity10(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, PNVME_NS_INFO Ns)
{
    UCHAR Buf[8];
    ULONGLONG Last = Ns->Blocks - 1;

    /* 0xFFFFFFFF tells the initiator to use READ CAPACITY(16) */
    PutBe32(Buf, (Last > 0xFFFFFFFFULL) ? 0xFFFFFFFF : (ULONG)Last);
    PutBe32(Buf + 4, Ns->BlockSize);

    NvmeScsiCopyOut(E, Srb, Buf, sizeof(Buf));
}

VOID NvmeScsiReadCapacity16(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, PNVME_NS_INFO Ns)
{
    UCHAR Buf[32];
    ULONG Alloc = Be32(Srb->Cdb + 10);

    NvmeZero(Buf, sizeof(Buf));
    PutBe64(Buf, Ns->Blocks - 1);
    PutBe32(Buf + 8, Ns->BlockSize);

    /* LBPME: thin provisioned, UNMAP goes to Dataset Management */
    if (E->Ctrl.HasDsm)
        Buf[14] = 0x80;

    if (Alloc > sizeof(Buf))
        Alloc = sizeof(Buf);

    NvmeScsiCopyOut(E, Srb, Buf, Alloc);
}

VOID NvmeScsiReportLuns(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb)
{
    UCHAR Buf[8 + 8 * NVME_MAX_NAMESPACES];
    ULONG Alloc = Be32(Srb->Cdb + 6);
    ULONG Len = 8 + 8 * E->NsCount;
    ULONG i;

    /* one entry per namespace, single level LUN addressing */
    NvmeZero(Buf, sizeof(Buf));
    PutBe32(Buf, 8 * E->NsCount);
    for (i = 0; i < E->NsCount; i++)
        Buf[8 + 8 * i + 1] = (UCHAR)i;

    if (Len > Alloc)
        Len = Alloc;

    NvmeScsiCopyOut(E, Srb, Buf, Len);
}
