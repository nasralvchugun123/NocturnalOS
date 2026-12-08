/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     INQUIRY: standard data and VPD pages 0x00, 0x80, 0x83, 0xB0, 0xB2
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

/* Size of the T10 vendor specific identifier: vendor + model + serial + "_" + NSID */
#define NVME_T10_ID_LEN     (8 + 40 + 20 + 1 + 8)

static ULONG NvmeVpdSupportedPages(PNVME_EXT E, PUCHAR Buf)
{
    ULONG n = 4;

    Buf[1] = 0x00;
    Buf[n++] = 0x00;
    Buf[n++] = 0x80;
    Buf[n++] = 0x83;
    Buf[n++] = 0xB0;
    if (E->Ctrl.HasDsm)
        Buf[n++] = 0xB2;
    Buf[3] = (UCHAR)(n - 4);

    return n;
}

/* Block limits: transfer size and what one UNMAP may carry */
static ULONG NvmeVpdBlockLimits(PNVME_EXT E, PNVME_NS_INFO Ns, PUCHAR Buf)
{
    Buf[1] = 0xB0;
    Buf[3] = 0x3C;
    PutBe32(Buf + 8, E->Ctrl.MaxTransfer / Ns->BlockSize);

    if (E->Ctrl.HasDsm)
    {
        PutBe32(Buf + 20, 0xFFFFFFFF);
        PutBe32(Buf + 24, NVME_DSM_MAX_RANGES);
        PutBe32(Buf + 28, 1);
    }

    return 4 + 0x3C;
}

/* Logical block provisioning: LBPU, thin */
static ULONG NvmeVpdProvisioning(PUCHAR Buf)
{
    Buf[1] = 0xB2;
    Buf[3] = 4;
    Buf[5] = 0x80;
    Buf[6] = 0x02;

    return 8;
}

static ULONG NvmeVpdSerial(PNVME_EXT E, PUCHAR Buf)
{
    Buf[1] = 0x80;
    Buf[3] = sizeof(E->Ctrl.Serial);
    NvmeCopy(Buf + 4, E->Ctrl.Serial, sizeof(E->Ctrl.Serial));

    return 4 + sizeof(E->Ctrl.Serial);
}

/* Device identification: a T10 vendor id plus, when known, the NGUID/EUI-64. */
static ULONG NvmeVpdDeviceId(PNVME_EXT E, PNVME_NS_INFO Ns, PUCHAR Buf)
{
    PUCHAR P = Buf + 4;
    PUCHAR Id;

    Buf[1] = 0x83;

    /* designator 1: ASCII code set, association LUN, type 1 (T10 vendor id) */
    P[0] = 0x02;
    P[1] = 0x01;
    P[3] = NVME_T10_ID_LEN;
    Id = P + 4;
    NvmeCopy(Id, E->Ctrl.Vendor, sizeof(E->Ctrl.Vendor));
    NvmeCopy(Id + 8, E->Ctrl.Model, sizeof(E->Ctrl.Model));
    NvmeCopy(Id + 48, E->Ctrl.Serial, sizeof(E->Ctrl.Serial));
    Id[68] = '_';
    NvmeHex32(Id + 69, Ns->Nsid);
    P += 4 + NVME_T10_ID_LEN;

    /* designator 2: binary code set, association LUN, type 2 (EUI-64 family) */
    if (Ns->HasNguid)
    {
        P[0] = 0x01;
        P[1] = 0x02;
        P[3] = sizeof(Ns->Nguid);
        NvmeCopy(P + 4, Ns->Nguid, sizeof(Ns->Nguid));
        P += 4 + sizeof(Ns->Nguid);
    }
    else if (Ns->HasEui64)
    {
        P[0] = 0x01;
        P[1] = 0x02;
        P[3] = sizeof(Ns->Eui64);
        NvmeCopy(P + 4, Ns->Eui64, sizeof(Ns->Eui64));
        P += 4 + sizeof(Ns->Eui64);
    }

    PutBe16(Buf + 2, (ULONG)(P - Buf) - 4);
    return (ULONG)(P - Buf);
}

VOID NvmeScsiInquiry(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, PNVME_NS_INFO Ns)
{
    PUCHAR Cdb = Srb->Cdb;
    UCHAR Buf[160];
    ULONG Len;
    ULONG Alloc = ((ULONG)Cdb[3] << 8) | (ULONG)Cdb[4];

    NvmeZero(Buf, sizeof(Buf));

    if (Cdb[1] & 1)
    {
        switch (Cdb[2])
        {
            case 0x00:
                Len = NvmeVpdSupportedPages(E, Buf);
                break;

            case 0x80:
                Len = NvmeVpdSerial(E, Buf);
                break;

            case 0x83:
                Len = NvmeVpdDeviceId(E, Ns, Buf);
                break;

            case 0xB0:
                Len = NvmeVpdBlockLimits(E, Ns, Buf);
                break;

            case 0xB2:
                if (!E->Ctrl.HasDsm)
                {
                    NvmeCompleteSense(E, Srb, 0x05, 0x24, 0x00);
                    return;
                }
                Len = NvmeVpdProvisioning(Buf);
                break;

            default:
                /* ILLEGAL REQUEST, INVALID FIELD IN CDB */
                NvmeCompleteSense(E, Srb, 0x05, 0x24, 0x00);
                return;
        }
    }
    else
    {
        Buf[0] = 0;                 /* direct access block device, connected */
        Buf[2] = 5;                 /* SPC-3 */
        Buf[3] = 2;                 /* response data format */
        Buf[4] = 31;                /* additional length */
        Buf[7] = 0x02;              /* CmdQue */
        NvmeCopy(Buf + 8, E->Ctrl.Vendor, sizeof(E->Ctrl.Vendor));
        NvmeCopy(Buf + 16, E->Ctrl.Product, sizeof(E->Ctrl.Product));
        NvmeCopy(Buf + 32, E->Ctrl.Revision, sizeof(E->Ctrl.Revision));
        Len = 36;
    }

    if (Len > Alloc)
        Len = Alloc;

    NvmeScsiCopyOut(E, Srb, Buf, Len);
}
