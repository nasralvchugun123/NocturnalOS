/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     I/O engine: command ids, submission, completion and flow control
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

VOID NvmeComplete(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, UCHAR Status)
{
    Srb->SrbStatus = Status;
    ScsiPortNotification(RequestComplete, E, Srb);
}

/* Command id = index into the slot table. Returns NVME_NO_CID when full. */
static ULONG NvmeIoAllocCid(PNVME_EXT E)
{
    ULONG n;

    for (n = 0; n < E->IoSlots; n++)
    {
        ULONG Cid = (E->NextCid + n) % E->IoSlots;

        if (E->Slot[Cid].Srb == NULL)
        {
            E->NextCid = Cid + 1;
            return Cid;
        }
    }

    return NVME_NO_CID;
}

static ULONG NvmeIoTimeoutTicks(PSCSI_REQUEST_BLOCK Srb)
{
    ULONG Sec = Srb->TimeOutValue;

    if (Sec == 0)
        Sec = NVME_IO_TIMEOUT_SEC;
    if (Sec < NVME_IO_TIMEOUT_MIN_SEC)
        Sec = NVME_IO_TIMEOUT_MIN_SEC;
    if (Sec > NVME_IO_TIMEOUT_MAX_SEC)
        Sec = NVME_IO_TIMEOUT_MAX_SEC;

    return (Sec * 1000000UL) / NVME_TIMER_US;
}

/* Register the SRB in its slot and hand the command to the controller. */
static VOID NvmeIoQueue(PNVME_EXT E, ULONG Cid, PSCSI_REQUEST_BLOCK Srb, PNVME_COMMAND Cmd)
{
    E->Slot[Cid].Srb = Srb;
    E->Slot[Cid].Opcode = Cmd->Opcode;
    E->Slot[Cid].Deadline = E->Ticks + NvmeIoTimeoutTicks(Srb);
    E->Active++;

    NvmeQueueSubmit(E, &E->IoQ, Cmd);
    NvmeTimerArm(E);
}

VOID NvmeIoSubmitRw(PNVME_EXT E,
                    PSCSI_REQUEST_BLOCK Srb,
                    PNVME_NS_INFO Ns,
                    UCHAR Opcode,
                    ULONGLONG Lba,
                    ULONG Blocks,
                    BOOLEAN Fua)
{
    NVME_COMMAND Cmd;
    ULONG Cid;

    Cid = NvmeIoAllocCid(E);
    if (Cid == NVME_NO_CID)
    {
        NvmeComplete(E, Srb, SRB_STATUS_BUSY);
        return;
    }

    NvmeZero(&Cmd, sizeof(Cmd));
    Cmd.Opcode = Opcode;
    Cmd.Cid = (USHORT)Cid;
    Cmd.Nsid = Ns->Nsid;

    if (!NvmePrpBuild(E, Srb, Cid, Blocks * Ns->BlockSize, &Cmd))
    {
        NVME_ERR("cannot build PRPs for %lu blocks\n", Blocks);
        NvmeComplete(E, Srb, SRB_STATUS_INVALID_REQUEST);
        return;
    }

    Cmd.Cdw10 = (ULONG)Lba;
    Cmd.Cdw11 = (ULONG)(Lba >> 32);
    Cmd.Cdw12 = Blocks - 1;

    if (Fua && Opcode == NVME_CMD_WRITE)
        Cmd.Cdw12 |= NVME_RW_FUA;

    if (Ns->PiType != 0)
    {
        /* let the controller generate/strip the 8 byte PI */
        Cmd.Cdw12 |= NVME_RW_PRACT;
        if (Ns->PiType != 3)
            Cmd.Cdw14 = (ULONG)Lba;     /* initial reference tag */
    }

    if (Opcode == NVME_CMD_WRITE)
        E->Stats.Writes++;
    else
        E->Stats.Reads++;

    NvmeIoQueue(E, Cid, Srb, &Cmd);
}

VOID NvmeIoSubmitFlush(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, PNVME_NS_INFO Ns)
{
    NVME_COMMAND Cmd;
    ULONG Cid;

    Cid = NvmeIoAllocCid(E);
    if (Cid == NVME_NO_CID)
    {
        NvmeComplete(E, Srb, SRB_STATUS_BUSY);
        return;
    }

    NvmeZero(&Cmd, sizeof(Cmd));
    Cmd.Opcode = NVME_CMD_FLUSH;
    Cmd.Cid = (USHORT)Cid;
    Cmd.Nsid = Ns->Nsid;

    E->Stats.Flushes++;
    NvmeIoQueue(E, Cid, Srb, &Cmd);
}

/* Desc: SCSI UNMAP block descriptors (16 bytes, big endian), already range checked */
VOID NvmeIoSubmitDsm(PNVME_EXT E,
                     PSCSI_REQUEST_BLOCK Srb,
                     PNVME_NS_INFO Ns,
                     const UCHAR *Desc,
                     ULONG Count)
{
    NVME_COMMAND Cmd;
    PUCHAR Ranges;
    ULONG Cid;
    ULONG i, n = 0;

    Cid = NvmeIoAllocCid(E);
    if (Cid == NVME_NO_CID)
    {
        NvmeComplete(E, Srb, SRB_STATUS_BUSY);
        return;
    }

    /* NVMe range: context attributes, length, starting LBA (little endian) */
    Ranges = (PUCHAR)NvmeDmaPrpSlot(E, Cid);
    NvmeZero(Ranges, NVME_PRP_SLOT_SIZE);
    for (i = 0; i < Count; i++, Desc += 16)
    {
        ULONGLONG Lba = Be64(Desc);
        ULONG Blocks = Be32(Desc + 8);
        PUCHAR R = Ranges + n * NVME_DSM_RANGE_SIZE;

        if (Blocks == 0)
            continue;

        *(PULONG)(R + 4) = Blocks;
        *(PULONGLONG)(R + 8) = Lba;
        n++;
    }

    if (n == 0)
    {
        NvmeComplete(E, Srb, SRB_STATUS_SUCCESS);
        return;
    }

    NvmeZero(&Cmd, sizeof(Cmd));
    Cmd.Opcode = NVME_CMD_DSM;
    Cmd.Cid = (USHORT)Cid;
    Cmd.Nsid = Ns->Nsid;
    Cmd.Prp1 = NvmeDmaPhys(E, Ranges);
    Cmd.Cdw10 = n - 1;
    Cmd.Cdw11 = NVME_DSM_AD;

    E->Stats.Trims++;
    NvmeIoQueue(E, Cid, Srb, &Cmd);
}

static VOID NvmeIoFinish(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, UCHAR Opcode, USHORT Status)
{
    if (NVME_CQE_OK(Status))
    {
        Srb->ScsiStatus = SCSISTAT_GOOD;
        NvmeComplete(E, Srb, SRB_STATUS_SUCCESS);
        return;
    }

    E->Stats.Errors++;
    NVME_TRACE("opcode 0x%02X failed: sct=%lu sc=0x%02lX\n",
               (ULONG)Opcode, NVME_CQE_SCT(Status), NVME_CQE_SC(Status));

    NvmeMapStatus(Srb, NVME_CQE_SCT(Status), NVME_CQE_SC(Status), Opcode);
    NvmeComplete(E, Srb, Srb->SrbStatus);
}

ULONG NvmeIoProcess(PNVME_EXT E)
{
    NVME_COMPLETION C;
    ULONG Count = 0;

    while (NvmeQueueReap(&E->IoQ, &C))
    {
        ULONG Cid = C.Cid;

        Count++;

        if (Cid < E->IoSlots && E->Slot[Cid].Srb != NULL)
        {
            PSCSI_REQUEST_BLOCK Srb = E->Slot[Cid].Srb;
            UCHAR Opcode = E->Slot[Cid].Opcode;

            E->Slot[Cid].Srb = NULL;
            E->Active--;
            NvmeIoFinish(E, Srb, Opcode, C.Status);
        }
        else
        {
            NVME_ERR("completion for unknown cid %lu\n", Cid);
        }
    }

    if (Count != 0)
        NvmeQueueAck(E, &E->IoQ);

    if (E->NeedNextMask != 0 && E->Active < E->IoSlots)
    {
        ULONG Mask = E->NeedNextMask;
        ULONG Lun;

        E->NeedNextMask = 0;
        for (Lun = 0; Lun < 32; Lun++)
        {
            if (Mask & (1UL << Lun))
                ScsiPortNotification(NextLuRequest, E, 0, 0, (UCHAR)Lun);
        }
    }

    return Count;
}

/* Most commands finish well inside one timer tick, so catch them right here when polling */
VOID NvmeIoSpinPoll(PNVME_EXT E)
{
    ULONG i;

    for (i = 0; i < NVME_POLL_SPIN_ROUNDS && E->Active != 0; i++)
    {
        ScsiPortStallExecution(NVME_POLL_SPIN_US);
        E->Stats.TimerReaped += NvmeIoProcess(E);
    }
}

BOOLEAN NvmeIoWaitIdle(PNVME_EXT E, ULONG TimeoutMs)
{
    ULONG i;
    ULONG Limit = TimeoutMs * 10;

    for (i = 0; i < Limit; i++)
    {
        NvmeIoProcess(E);
        if (E->Active == 0)
            return TRUE;

        ScsiPortStallExecution(100);
    }

    return (E->Active == 0) ? TRUE : FALSE;
}

BOOLEAN NvmeIoExpired(PNVME_EXT E)
{
    ULONG i;

    for (i = 0; i < E->IoSlots; i++)
    {
        /* signed difference keeps working when the tick counter wraps */
        if (E->Slot[i].Srb != NULL && (LONG)(E->Ticks - E->Slot[i].Deadline) >= 0)
            return TRUE;
    }

    return FALSE;
}

VOID NvmeIoAbortAll(PNVME_EXT E, UCHAR SrbStatus)
{
    ULONG i;

    for (i = 0; i < NVME_IO_DEPTH_MAX; i++)
    {
        PSCSI_REQUEST_BLOCK Srb = E->Slot[i].Srb;

        if (Srb != NULL)
        {
            E->Slot[i].Srb = NULL;
            Srb->DataTransferLength = 0;
            NvmeComplete(E, Srb, SrbStatus);
        }
    }

    E->Active = 0;
    E->NextCid = 0;
    E->NeedNextMask = 0;
}

VOID NvmeIoNotifyNext(PNVME_EXT E, ULONG Lun)
{
    if (E->Active < E->IoSlots || Lun >= 32)
        ScsiPortNotification(NextLuRequest, E, 0, 0, (UCHAR)Lun);
    else
        E->NeedNextMask |= 1UL << Lun;
}
