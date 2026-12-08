/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ScsiPort HwXxx entry points
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

/* What this miniport needs from the port driver. Must precede the DMA allocation. */
static VOID NvmeConfigurePort(PPORT_CONFIGURATION_INFORMATION Config)
{
    Config->Master = TRUE;
    Config->ScatterGather = TRUE;
    Config->Dma32BitAddresses = TRUE;
    Config->Dma64BitAddresses = SCSI_DMA64_MINIPORT_SUPPORTED;
    Config->MapBuffers = TRUE;
    Config->NeedPhysicalAddresses = TRUE;
    Config->TaggedQueuing = TRUE;
    Config->AutoRequestSense = TRUE;
    Config->MultipleRequestPerLu = TRUE;
    Config->AlignmentMask = 3;
    Config->NumberOfBuses = 1;
    Config->MaximumNumberOfTargets = 1;
    Config->InitiatorBusId[0] = (CCHAR)~0;
}

static VOID NvmeLogSummary(PNVME_EXT E)
{
    ULONG i;

    NVME_INFO("%.24s fw %.4s v%lu.%lu %s xfer %lu KiB qd %lu\n",
              E->Ctrl.Model, E->Ctrl.Revision,
              E->Caps.Version >> 16, (E->Caps.Version >> 8) & 0xFF,
              E->Polled ? "polled" : "irq",
              E->Ctrl.MaxTransfer / 1024, E->IoSlots);

    for (i = 0; i < E->NsCount; i++)
    {
        PNVME_NS_INFO Ns = &E->Ns[i];

        NVME_INFO("LUN %lu = namespace %lu, %lu MiB, %lu byte blocks\n",
                  i, Ns->Nsid,
                  (ULONG)(Ns->Blocks / (0x100000UL / Ns->BlockSize)), Ns->BlockSize);
    }
}

ULONG NTAPI NvmeHwFindAdapter(PVOID Context,
                              PVOID HwContext,
                              PVOID BusInformation,
                              PCHAR ArgumentString,
                              PPORT_CONFIGURATION_INFORMATION Config,
                              PBOOLEAN Again)
{
    PNVME_EXT E = (PNVME_EXT)Context;
    ULONG Status;

    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(BusInformation);
    UNREFERENCED_PARAMETER(ArgumentString);

    *Again = FALSE;

    NvmeZero(E, sizeof(NVME_EXT));

    Status = NvmePciMap(E, Config);
    if (Status != SP_RETURN_FOUND)
        return Status;

    if (!NvmeCtrlReadCaps(E))
        goto Fail;

    NvmeConfigurePort(Config);

    /* the port driver sizes its DMA adapter from these, so they must be valid before the
     * uncached extension is requested; they are narrowed once Identify has run */
    Config->MaximumTransferLength = NVME_MAX_XFER;
    Config->NumberOfPhysicalBreaks = (NVME_MAX_XFER / NVME_PAGE_SIZE) + 1;

    if (!NvmeDmaAttach(E, Config))
        goto Fail;

    if (!NvmeCtrlStart(E, TRUE))
        goto Fail;

    Config->MaximumTransferLength = E->Ctrl.MaxTransfer;
    Config->NumberOfPhysicalBreaks = (E->Ctrl.MaxTransfer / NVME_PAGE_SIZE) + 1;
    Config->CachesData = E->Ctrl.HasVwc;

    /* one LUN per namespace; the port scans LUNs below this limit */
    Config->MaximumNumberOfLogicalUnits =
        (UCHAR)((E->NsCount < SCSI_MAXIMUM_LOGICAL_UNITS) ? E->NsCount : SCSI_MAXIMUM_LOGICAL_UNITS);

    E->Polled = (Config->BusInterruptVector == 0 || NVME_FORCE_POLLED) ? TRUE : FALSE;
    E->Started = TRUE;

    NvmeLogSummary(E);
    return SP_RETURN_FOUND;

Fail:
    NvmeCtrlStop(E);
    NvmePciUnmap(E);
    return SP_RETURN_ERROR;
}

BOOLEAN NTAPI NvmeHwInitialize(PVOID Context)
{
    PNVME_EXT E = (PNVME_EXT)Context;

    if (!E->Started)
        return FALSE;

    NvmePciCheckMessageInterrupt(E);

    if (!E->Polled && !E->MsiX)
        NvmeWr(E, NVME_REG_INTMC, 1);

    return TRUE;
}

BOOLEAN NTAPI NvmeHwStartIo(PVOID Context, PSCSI_REQUEST_BLOCK Srb)
{
    PNVME_EXT E = (PNVME_EXT)Context;
    UCHAR Lun = Srb->Lun;

    if (!E->Started)
    {
        /* after a controller shutdown, flushing has nothing left to do */
        if (E->ShutdownDone &&
            (Srb->Function == SRB_FUNCTION_FLUSH || Srb->Function == SRB_FUNCTION_SHUTDOWN))
        {
            Srb->ScsiStatus = SCSISTAT_GOOD;
            NvmeComplete(E, Srb, SRB_STATUS_SUCCESS);
        }
        else
        {
            Srb->DataTransferLength = 0;
            NvmeComplete(E, Srb, SRB_STATUS_ERROR);
        }

        ScsiPortNotification(NextLuRequest, E, 0, 0, Lun);
        return TRUE;
    }

    switch (Srb->Function)
    {
        case SRB_FUNCTION_EXECUTE_SCSI:
            NvmeScsiExecute(E, Srb);
            break;

        case SRB_FUNCTION_FLUSH:
            NvmeFlushSrb(E, Srb);
            break;

        case SRB_FUNCTION_SHUTDOWN:
            NvmeShutdownSrb(E, Srb);
            break;

        case SRB_FUNCTION_ABORT_COMMAND:
            NvmeComplete(E, Srb, SRB_STATUS_ABORT_FAILED);
            break;

        case SRB_FUNCTION_RESET_DEVICE:
            NvmeComplete(E, Srb, SRB_STATUS_SUCCESS);
            break;

        default:
            NvmeComplete(E, Srb, SRB_STATUS_INVALID_REQUEST);
            break;
    }

    if (E->Polled)
        NvmeIoSpinPoll(E);

    NvmeIoNotifyNext(E, Lun);
    return TRUE;
}

BOOLEAN NTAPI NvmeHwInterrupt(PVOID Context)
{
    PNVME_EXT E = (PNVME_EXT)Context;
    ULONG Count;

    if (!E->Started)
        return FALSE;

    /* keep the line quiet while the queue is drained, a message needs no mask */
    if (E->MsiX)
    {
        Count = NvmeIoProcess(E);
    }
    else
    {
        NvmeWr(E, NVME_REG_INTMS, 1);
        Count = NvmeIoProcess(E);
        NvmeWr(E, NVME_REG_INTMC, 1);
    }

    E->Stats.IsrReaped += Count;

    return (Count != 0) ? TRUE : FALSE;
}

BOOLEAN NTAPI NvmeHwResetBus(PVOID Context, ULONG PathId)
{
    PNVME_EXT E = (PNVME_EXT)Context;

    UNREFERENCED_PARAMETER(PathId);

    return NvmeResetController(E, SRB_STATUS_BUS_RESET, FALSE);
}
