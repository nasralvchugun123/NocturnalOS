/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Synchronous admin command submission
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

BOOLEAN NvmeAdminCommand(PNVME_EXT E, PNVME_COMMAND Cmd, PNVME_COMPLETION Out)
{
    NVME_COMPLETION C;
    ULONG i;
    ULONG Limit = (NVME_ADMIN_TIMEOUT_MS * 1000) / NVME_ADMIN_POLL_US;

    E->AdminCid++;
    Cmd->Cid = (USHORT)E->AdminCid;

    NvmeQueueSubmit(E, &E->AdminQ, Cmd);

    for (i = 0; i < Limit; i++)
    {
        if (NvmeQueueReap(&E->AdminQ, &C))
        {
            NvmeQueueAck(E, &E->AdminQ);

            if (Out != NULL)
                *Out = C;

            if (C.Cid != Cmd->Cid)
            {
                NVME_ERR("admin cid mismatch (got %u, want %u)\n", (ULONG)C.Cid, (ULONG)Cmd->Cid);
                return FALSE;
            }

            if (!NVME_CQE_OK(C.Status))
            {
                NVME_ERR("admin opcode 0x%02X failed: sct=%lu sc=0x%02lX\n",
                         (ULONG)Cmd->Opcode, NVME_CQE_SCT(C.Status), NVME_CQE_SC(C.Status));
                return FALSE;
            }

            return TRUE;
        }

        /* every ~3 ms check that the controller is still alive */
        if ((i & 0x3F) == 0x3F && NvmeCtrlIsFatal(E))
        {
            NVME_ERR("controller fatal status during admin opcode 0x%02X\n", (ULONG)Cmd->Opcode);
            return FALSE;
        }

        ScsiPortStallExecution(NVME_ADMIN_POLL_US);
    }

    NVME_ERR("admin opcode 0x%02X timed out\n", (ULONG)Cmd->Opcode);
    return FALSE;
}

BOOLEAN NvmeAdminIdentify(PNVME_EXT E, ULONG Cns, ULONG Nsid)
{
    NVME_COMMAND Cmd;

    NvmeZero(E->Dma.Ident, NVME_PAGE_SIZE);
    NvmeZero(&Cmd, sizeof(Cmd));
    Cmd.Opcode = NVME_ADMIN_IDENTIFY;
    Cmd.Nsid = Nsid;
    Cmd.Prp1 = NvmeDmaPhys(E, E->Dma.Ident);
    Cmd.Cdw10 = Cns;

    return NvmeAdminCommand(E, &Cmd, NULL);
}

BOOLEAN NvmeAdminSetQueueCount(PNVME_EXT E, ULONG Nsq, ULONG Ncq, PULONG Granted)
{
    NVME_COMMAND Cmd;
    NVME_COMPLETION C;

    NvmeZero(&Cmd, sizeof(Cmd));
    Cmd.Opcode = NVME_ADMIN_SET_FEATURES;
    Cmd.Cdw10 = NVME_FEAT_NUM_QUEUES;
    Cmd.Cdw11 = ((Ncq - 1) << 16) | (Nsq - 1);

    if (!NvmeAdminCommand(E, &Cmd, &C))
        return FALSE;

    if (Granted != NULL)
        *Granted = C.Dw0;

    return TRUE;
}

BOOLEAN NvmeAdminCreateIoQueues(PNVME_EXT E)
{
    NVME_COMMAND Cmd;
    PNVME_QUEUE Q = &E->IoQ;

    NvmeZero(&Cmd, sizeof(Cmd));
    Cmd.Opcode = NVME_ADMIN_CREATE_CQ;
    Cmd.Prp1 = Q->CqPhys;
    Cmd.Cdw10 = Q->Qid | ((Q->Depth - 1) << 16);
    Cmd.Cdw11 = NVME_QUEUE_PHYS_CONTIG | NVME_CQ_IRQ_ENABLED;       /* vector 0 */
    if (!NvmeAdminCommand(E, &Cmd, NULL))
        return FALSE;

    NvmeZero(&Cmd, sizeof(Cmd));
    Cmd.Opcode = NVME_ADMIN_CREATE_SQ;
    Cmd.Prp1 = Q->SqPhys;
    Cmd.Cdw10 = Q->Qid | ((Q->Depth - 1) << 16);
    Cmd.Cdw11 = NVME_QUEUE_PHYS_CONTIG | (Q->Qid << 16);            /* CQID = our CQ */
    if (!NvmeAdminCommand(E, &Cmd, NULL))
        return FALSE;

    return TRUE;
}
