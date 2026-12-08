/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Submission/completion queue pair primitives
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_QUEUE_H_
#define _NVME_QUEUE_H_

/* Bind a queue pair to its memory and doorbells and reset it. */
VOID NvmeQueueInit(PNVME_EXT E, PNVME_QUEUE Q, ULONG Qid, ULONG Depth, PVOID Sq, PVOID Cq);

/* Zero the rings and restart at slot 0 / phase 1 (controller must be disabled). */
VOID NvmeQueueReset(PNVME_QUEUE Q);

/* Copy a command into the next SQ slot and ring the SQ doorbell. */
VOID NvmeQueueSubmit(PNVME_EXT E, PNVME_QUEUE Q, const NVME_COMMAND *Cmd);

/* Take one completion if available. The CQ doorbell is NOT rung here. */
BOOLEAN NvmeQueueReap(PNVME_QUEUE Q, PNVME_COMPLETION Out);

/* Tell the controller how far the CQ has been consumed. */
VOID NvmeQueueAck(PNVME_EXT E, PNVME_QUEUE Q);

#endif
