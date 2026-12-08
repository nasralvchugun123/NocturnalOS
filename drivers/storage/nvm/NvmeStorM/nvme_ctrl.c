/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Controller bring-up, shutdown and health checks
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

BOOLEAN NvmeCtrlReadCaps(PNVME_EXT E)
{
    ULONGLONG Cap = NvmeRd64(E, NVME_REG_CAP);
    ULONG Depth;

    if (Cap == 0xFFFFFFFFFFFFFFFFULL)
    {
        NVME_ERR("CAP reads all ones, device is not responding\n");
        return FALSE;
    }

    if (!(NVME_CAP_CSS(Cap) & NVME_CAP_CSS_NVM))
    {
        NVME_ERR("controller does not support the NVM command set\n");
        return FALSE;
    }

    if (NVME_CAP_MPSMIN(Cap) != 0)
    {
        NVME_ERR("controller needs memory pages larger than 4 KiB\n");
        return FALSE;
    }

    E->Caps.Version = NvmeRd(E, NVME_REG_VS);
    E->Caps.Mqes = NVME_CAP_MQES(Cap);
    E->Caps.DbStride = 4UL << NVME_CAP_DSTRD(Cap);

    E->Caps.TimeoutMs = NVME_CAP_TO(Cap) * 500;
    if (E->Caps.TimeoutMs < NVME_MIN_TIMEOUT_MS)
        E->Caps.TimeoutMs = NVME_MIN_TIMEOUT_MS;

    Depth = E->Caps.Mqes + 1;

    E->Caps.AdminDepth = (Depth < NVME_ADMIN_DEPTH) ? Depth : NVME_ADMIN_DEPTH;
    E->Caps.IoDepth = (Depth < NVME_IO_DEPTH) ? Depth : NVME_IO_DEPTH;
    if (E->Caps.AdminDepth < 2 || E->Caps.IoDepth < 2)
    {
        NVME_ERR("queue size limit MQES=%lu is too small\n", E->Caps.Mqes);
        return FALSE;
    }

    E->IoSlots = E->Caps.IoDepth - 1;

    /* the doorbells of queue 0 and 1 must lie inside the mapped window */
    if (NvmeCqDoorbell(E, 1) + 4 > E->RegsLength)
    {
        NVME_ERR("register window of %lu bytes is too small\n", E->RegsLength);
        return FALSE;
    }

    return TRUE;
}

BOOLEAN NvmeCtrlDisable(PNVME_EXT E)
{
    ULONG Cc = NvmeRd(E, NVME_REG_CC);

    if (Cc == 0xFFFFFFFF)
        return FALSE;

    if ((Cc & NVME_CC_EN) || (NvmeRd(E, NVME_REG_CSTS) & NVME_CSTS_RDY))
    {
        NvmeWr(E, NVME_REG_CC, Cc & ~(NVME_CC_EN | NVME_CC_SHN_MASK));
        return NvmeWaitCsts(E, NVME_CSTS_RDY, 0, E->Caps.TimeoutMs, FALSE);
    }

    return TRUE;
}

BOOLEAN NvmeCtrlEnable(PNVME_EXT E)
{
    ULONG Cfg;

    if (!NvmeCtrlDisable(E))
        return FALSE;

    /* all interrupts stay masked while the admin queue is polled */
    if (!E->MsiX)
        NvmeWr(E, NVME_REG_INTMS, 0xFFFFFFFF);

    NvmeQueueReset(&E->AdminQ);
    NvmeQueueReset(&E->IoQ);
    E->AdminCid = 0;

    NvmeWr(E, NVME_REG_AQA, ((E->Caps.AdminDepth - 1) << 16) | (E->Caps.AdminDepth - 1));
    NvmeWr64(E, NVME_REG_ASQ, E->AdminQ.SqPhys);
    NvmeWr64(E, NVME_REG_ACQ, E->AdminQ.CqPhys);

    Cfg = NVME_CC_CSS_NVM | NVME_CC_MPS_4K | NVME_CC_AMS_RR | NVME_CC_IOSQES | NVME_CC_IOCQES;
    NvmeWr(E, NVME_REG_CC, Cfg);
    NvmeWr(E, NVME_REG_CC, Cfg | NVME_CC_EN);

    return NvmeWaitCsts(E, NVME_CSTS_RDY, NVME_CSTS_RDY, E->Caps.TimeoutMs, TRUE);
}

BOOLEAN NvmeCtrlStart(PNVME_EXT E, BOOLEAN FirstTime)
{
    ULONG Granted = 0;

    if (!NvmeCtrlEnable(E))
    {
        NVME_ERR("controller did not become ready\n");
        return FALSE;
    }

    if (FirstTime)
    {
        if (!NvmeIdentController(E))
            return FALSE;

        if (!NvmeIdentNamespaces(E))
            return FALSE;
    }

    /* a refusal is not fatal: queue creation below decides */
    if (!NvmeAdminSetQueueCount(E, 1, 1, &Granted))
        NVME_ERR("set queue count failed, trying anyway\n");

    return NvmeAdminCreateIoQueues(E);
}

VOID NvmeCtrlStop(PNVME_EXT E)
{
    if (!E->MsiX)
        NvmeWr(E, NVME_REG_INTMS, 0xFFFFFFFF);
    NvmeWr(E, NVME_REG_CC, 0);
}

VOID NvmeCtrlShutdown(PNVME_EXT E)
{
    ULONG Cc = NvmeRd(E, NVME_REG_CC);

    if (Cc == 0xFFFFFFFF)
        return;

    if (!E->MsiX)
        NvmeWr(E, NVME_REG_INTMS, 0xFFFFFFFF);
    NvmeWr(E, NVME_REG_CC, (Cc & ~NVME_CC_SHN_MASK) | NVME_CC_SHN_NORMAL);

    if (!NvmeWaitCsts(E, NVME_CSTS_SHST_MASK, NVME_CSTS_SHST_DONE, NVME_SHUTDOWN_WAIT_MS, FALSE))
        NVME_ERR("controller did not report shutdown complete\n");
}

BOOLEAN NvmeCtrlIsFatal(PNVME_EXT E)
{
    ULONG Csts = NvmeRd(E, NVME_REG_CSTS);

    return (Csts == 0xFFFFFFFF || (Csts & NVME_CSTS_CFS)) ? TRUE : FALSE;
}
