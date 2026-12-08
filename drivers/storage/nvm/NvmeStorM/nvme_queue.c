/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Submission/completion queue pair primitives
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

VOID NvmeQueueReset(PNVME_QUEUE Q)
{
    Q->SqTail = 0;
    Q->CqHead = 0;
    Q->Phase = 1;

    NvmeZero(Q->Sq, Q->Depth * sizeof(NVME_COMMAND));
    NvmeZero(Q->Cq, Q->Depth * sizeof(NVME_COMPLETION));
}

VOID NvmeQueueInit(PNVME_EXT E, PNVME_QUEUE Q, ULONG Qid, ULONG Depth, PVOID Sq, PVOID Cq)
{
    Q->Qid = Qid;
    Q->Depth = Depth;
    Q->Sq = (PNVME_COMMAND)Sq;
    Q->Cq = (PNVME_COMPLETION)Cq;
    Q->SqPhys = NvmeDmaPhys(E, Sq);
    Q->CqPhys = NvmeDmaPhys(E, Cq);
    Q->SqDoorbell = NvmeSqDoorbell(E, Qid);
    Q->CqDoorbell = NvmeCqDoorbell(E, Qid);

    NvmeQueueReset(Q);
}

VOID NvmeQueueSubmit(PNVME_EXT E, PNVME_QUEUE Q, const NVME_COMMAND *Cmd)
{
    NvmeCopy(&Q->Sq[Q->SqTail], Cmd, sizeof(NVME_COMMAND));

    Q->SqTail++;
    if (Q->SqTail == Q->Depth)
        Q->SqTail = 0;

    NvmeBarrier();
    NvmeWr(E, Q->SqDoorbell, Q->SqTail);
}

BOOLEAN NvmeQueueReap(PNVME_QUEUE Q, PNVME_COMPLETION Out)
{
    volatile NVME_COMPLETION *C = &Q->Cq[Q->CqHead];
    USHORT St = C->Status;

    if (NVME_CQE_PHASE(St) != Q->Phase)
        return FALSE;

    /* the phase bit is valid, so the rest of the entry is too */
    NvmeBarrier();

    Out->Dw0 = C->Dw0;
    Out->Dw1 = C->Dw1;
    Out->SqHead = C->SqHead;
    Out->SqId = C->SqId;
    Out->Cid = C->Cid;
    Out->Status = St;

    Q->CqHead++;
    if (Q->CqHead == Q->Depth)
    {
        Q->CqHead = 0;
        Q->Phase ^= 1;
    }

    return TRUE;
}

VOID NvmeQueueAck(PNVME_EXT E, PNVME_QUEUE Q)
{
    NvmeWr(E, Q->CqDoorbell, Q->CqHead);
}
