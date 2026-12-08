/*
 * PROJECT:     ReactOS Storport Driver
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     Storport FDO code
 * COPYRIGHT:   Copyright 2017 Eric Kohl (eric.kohl@reactos.org)
 */

/* INCLUDES *******************************************************************/

#include "precomp.h"
#include "inline.h"

#define NDEBUG
#include <debug.h>


/* FUNCTIONS ******************************************************************/

/* Starved request queue, a cancel safe queue over STARVED_REQUEST_QUEUE */

static
VOID
NTAPI
PortStarvedCsqInsertIrp(
    _In_ PIO_CSQ Csq,
    _In_ PIRP Irp)
{
    PSTARVED_REQUEST_QUEUE Queue = CONTAINING_RECORD(Csq, STARVED_REQUEST_QUEUE, Csq);

    InsertTailList(&Queue->ListHead, &Irp->Tail.Overlay.ListEntry);
}

static
VOID
NTAPI
PortStarvedCsqRemoveIrp(
    _In_ PIO_CSQ Csq,
    _In_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(Csq);

    RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
}

static
PIRP
NTAPI
PortStarvedCsqPeekNextIrp(
    _In_ PIO_CSQ Csq,
    _In_ PIRP Irp,
    _In_ PVOID PeekContext)
{
    PSTARVED_REQUEST_QUEUE Queue = CONTAINING_RECORD(Csq, STARVED_REQUEST_QUEUE, Csq);
    PLIST_ENTRY Entry;

    UNREFERENCED_PARAMETER(PeekContext);

    Entry = (Irp == NULL) ? Queue->ListHead.Flink : Irp->Tail.Overlay.ListEntry.Flink;

    if (Entry == &Queue->ListHead)
    {
        return NULL;
    }

    return CONTAINING_RECORD(Entry, IRP, Tail.Overlay.ListEntry);
}

static
VOID
NTAPI
PortStarvedCsqAcquireLock(
    _In_ PIO_CSQ Csq,
    _Out_ PKIRQL Irql)
{
    PSTARVED_REQUEST_QUEUE Queue = CONTAINING_RECORD(Csq, STARVED_REQUEST_QUEUE, Csq);

    KeAcquireSpinLock(&Queue->Lock, Irql);
}

static
VOID
NTAPI
PortStarvedCsqReleaseLock(
    _In_ PIO_CSQ Csq,
    _In_ KIRQL Irql)
{
    PSTARVED_REQUEST_QUEUE Queue = CONTAINING_RECORD(Csq, STARVED_REQUEST_QUEUE, Csq);

    KeReleaseSpinLock(&Queue->Lock, Irql);
}

static
VOID
NTAPI
PortStarvedCsqCompleteCanceledIrp(
    _In_ PIO_CSQ Csq,
    _In_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(Csq);

    StorpCompleteRequest(Irp, SRB_STATUS_ABORTED, STATUS_CANCELLED);
}

NTSTATUS
PortInitializeStarvedRequestQueue(
    _In_ PSTARVED_REQUEST_QUEUE Queue)
{
    KeInitializeSpinLock(&Queue->Lock);
    InitializeListHead(&Queue->ListHead);

    return IoCsqInitialize(&Queue->Csq,
                           PortStarvedCsqInsertIrp,
                           PortStarvedCsqRemoveIrp,
                           PortStarvedCsqPeekNextIrp,
                           PortStarvedCsqAcquireLock,
                           PortStarvedCsqReleaseLock,
                           PortStarvedCsqCompleteCanceledIrp);
}

/**
 * @brief Queues a request that could not allocate its private contexts.
 */
VOID
PortQueueStarvedRequest(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PIRP Irp)
{
    IoCsqInsertIrp(&FdoExtension->StarvedRequests.Csq, Irp, NULL);
}

/**
 * @brief Retries one queued request, so each completion lets exactly one through.
 */
VOID
PortRetryStarvedRequest(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    PIRP Irp;

    Irp = IoCsqRemoveNextIrp(&FdoExtension->StarvedRequests.Csq, NULL);
    if (Irp == NULL)
    {
        return;
    }

    PortPdoScsi(IoGetCurrentIrpStackLocation(Irp)->DeviceObject, Irp);
}

/**
 * @brief Fails every queued request, for when the adapter goes away.
 */
VOID
PortFlushStarvedRequests(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    PIRP Irp;

    while ((Irp = IoCsqRemoveNextIrp(&FdoExtension->StarvedRequests.Csq, NULL)) != NULL)
    {
        StorpCompleteRequest(Irp, SRB_STATUS_NO_DEVICE, STATUS_NO_SUCH_DEVICE);
    }
}

/**
 * @brief Reserves the memory a single request needs, so IO can still be issued out of pool.
 */
VOID
PortAllocateRequestReserve(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    ULONG SrbExtensionSize = FdoExtension->HwInitData->SrbExtensionSize;

    FdoExtension->ReservedRequestReference =
        ExAllocatePoolWithTag(NonPagedPool,
                              sizeof(*FdoExtension->ReservedRequestReference),
                              TAG_QUEUED_REQUEST);
    if (FdoExtension->ReservedRequestReference == NULL)
    {
        DPRINT1("Failed to reserve a request packet\n");
        return;
    }

    if (SrbExtensionSize == 0)
    {
        return;
    }

    FdoExtension->ReservedSrbExtension = ExAllocatePoolWithTag(NonPagedPool,
                                                               SrbExtensionSize,
                                                               TAG_SRB_EXTENSION);
    if (FdoExtension->ReservedSrbExtension == NULL)
    {
        DPRINT1("Failed to reserve an SRB extension\n");

        /* A packet alone is useless if the miniport wants an SRB extension */
        ExFreePoolWithTag(FdoExtension->ReservedRequestReference, TAG_QUEUED_REQUEST);
        FdoExtension->ReservedRequestReference = NULL;
    }
}

/**
 * @brief Releases the reserve. No request may be using it anymore.
 */
VOID
PortFreeRequestReserve(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    if (FdoExtension->ReservedSrbExtension != NULL)
    {
        ExFreePoolWithTag(FdoExtension->ReservedSrbExtension, TAG_SRB_EXTENSION);
        FdoExtension->ReservedSrbExtension = NULL;
    }

    if (FdoExtension->ReservedRequestReference != NULL)
    {
        ExFreePoolWithTag(FdoExtension->ReservedRequestReference, TAG_QUEUED_REQUEST);
        FdoExtension->ReservedRequestReference = NULL;
    }
}

static
BOOLEAN
NTAPI
PortFdoInterruptRoutine(
    _In_ PKINTERRUPT Interrupt,
    _In_ PVOID ServiceContext)
{
    PFDO_DEVICE_EXTENSION DeviceExtension;

    // DPRINT1("PortFdoInterruptRoutine(%p %p)\n",
    //         Interrupt, ServiceContext);

    DeviceExtension = (PFDO_DEVICE_EXTENSION)ServiceContext;

    return MiniportHwInterrupt(&DeviceExtension->Miniport);
}


static
NTSTATUS
PortFdoConnectInterrupt(
    _In_ PFDO_DEVICE_EXTENSION DeviceExtension)
{
    ULONG Vector;
    KIRQL Irql;
    KINTERRUPT_MODE InterruptMode;
    BOOLEAN ShareVector;
    KAFFINITY Affinity;
    NTSTATUS Status;

    DPRINT("PortFdoConnectInterrupt(%p)\n",
            DeviceExtension);

    /* No resources, no interrupt. Done! */
    if (DeviceExtension->AllocatedResources == NULL ||
        DeviceExtension->TranslatedResources == NULL)
    {
        DPRINT("Checkpoint\n");
        return STATUS_SUCCESS;
    }

    /* Get the interrupt data from the resource list */
    Status = GetResourceListInterrupt(DeviceExtension,
                                      &Vector,
                                      &Irql,
                                      &InterruptMode,
                                      &ShareVector,
                                      &Affinity);
    if (!NT_SUCCESS(Status))
    {
        DPRINT("GetResourceListInterrupt() failed (Status 0x%08lx)\n", Status);
        return Status;
    }

    DPRINT1("Vector: %lu\n", Vector);
    DPRINT1("Irql: %lu\n", Irql);

    DPRINT1("Affinity: 0x%08lx\n", Affinity);

    /* Connect the interrupt */
    Status = IoConnectInterrupt(&DeviceExtension->Interrupt,
                                PortFdoInterruptRoutine,
                                DeviceExtension,
                                NULL,
                                Vector,
                                Irql,
                                Irql,
                                InterruptMode,
                                ShareVector,
                                Affinity,
                                FALSE);
    if (NT_SUCCESS(Status))
    {
        DeviceExtension->InterruptIrql = Irql;
    }
    else
    {
        DPRINT1("IoConnectInterrupt() failed (Status 0x%08lx)\n", Status);
    }

    return Status;
}


static
NTSTATUS
PortFdoStartMiniport(
    _In_ PFDO_DEVICE_EXTENSION DeviceExtension)
{
    PHW_INITIALIZATION_DATA InitData;
    INTERFACE_TYPE InterfaceType;
    NTSTATUS Status;

    DPRINT1("PortFdoStartMiniport(%p)\n", DeviceExtension);

    /* Get the interface type of the lower device */
    InterfaceType = GetBusInterface(DeviceExtension->LowerDevice);
    if (InterfaceType == InterfaceTypeUndefined)
        return STATUS_NO_SUCH_DEVICE;

    /* Get the driver init data for the given interface type */
    InitData = PortGetDriverInitData(DeviceExtension->DriverExtension,
                                     InterfaceType);
    if (InitData == NULL)
        return STATUS_NO_SUCH_DEVICE;

    /* The miniport may ask for DMA memory from inside of FindAdapter, so this has to be known now */
    DeviceExtension->HwInitData = InitData;

    /* Initialize the miniport */
    Status = MiniportInitialize(&DeviceExtension->Miniport,
                                DeviceExtension,
                                InitData);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("MiniportInitialize() failed (Status 0x%08lx)\n", Status);
        return Status;
    }

    /* Call the miniports FindAdapter function */
    Status = MiniportFindAdapter(&DeviceExtension->Miniport);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("MiniportFindAdapter() failed (Status 0x%08lx)\n", Status);
        return Status;
    }

    /* A miniport that never asked for an uncached extension still needs a DMA adapter */
    Status = PortFdoCreateDmaAdapter(DeviceExtension);
    if (!NT_SUCCESS(Status))
        return Status;

    /* Connect the configured interrupt */
    Status = PortFdoConnectInterrupt(DeviceExtension);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("PortFdoConnectInterrupt() failed (Status 0x%08lx)\n", Status);
        return Status;
    }

    /* The adapter limit comes from the port configuration, 1000 is the documented default */
    DeviceExtension->OutstandingRequestMax = DeviceExtension->Miniport.PortConfig.MaxNumberOfIO;
    if (DeviceExtension->OutstandingRequestMax == 0)
        DeviceExtension->OutstandingRequestMax = 1000;

    /* Call the miniports HwInitialize function */
    Status = MiniportHwInitialize(&DeviceExtension->Miniport);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("MiniportHwInitialize() failed (Status 0x%08lx)\n", Status);
        return Status;
    }

    /* Call the HwPassiveInitRoutine function, if available */
    if (DeviceExtension->HwPassiveInitRoutine != NULL)
    {
        DPRINT1("Calling HwPassiveInitRoutine()\n");
        if (!DeviceExtension->HwPassiveInitRoutine(&DeviceExtension->Miniport.MiniportExtension->HwDeviceExtension))
        {
            DPRINT1("HwPassiveInitRoutine() failed\n");
            return STATUS_UNSUCCESSFUL;
        }
    }

    return STATUS_SUCCESS;
}


static
NTSTATUS
PortFdoStartDevice(
    _In_ PFDO_DEVICE_EXTENSION DeviceExtension,
    _In_ PIRP Irp)
{
    PCONFIGURATION_INFORMATION ConfigInfo;
    PIO_STACK_LOCATION Stack;
    NTSTATUS Status;

    DPRINT1("PortFdoStartDevice(%p %p)\n",
            DeviceExtension, Irp);

    ASSERT(DeviceExtension->ExtensionType == FdoExtension);

    /* Get the current stack location */
    Stack = IoGetCurrentIrpStackLocation(Irp);

    /* Start the lower device if the FDO is in 'stopped' state */
    if (DeviceExtension->PnpState == dsStopped)
    {
        if (IoForwardIrpSynchronously(DeviceExtension->LowerDevice, Irp))
        {
            Status = Irp->IoStatus.Status;
        }
        else
        {
            Status = STATUS_UNSUCCESSFUL;
        }

        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Lower device failed the IRP (Status 0x%08lx)\n", Status);
            return Status;
        }
    }

    /* Change to the 'started' state */
    DeviceExtension->PnpState = dsStarted;

    /* Copy the raw and translated resource lists into the device extension */
    if (Stack->Parameters.StartDevice.AllocatedResources != NULL &&
        Stack->Parameters.StartDevice.AllocatedResourcesTranslated != NULL)
    {
        DeviceExtension->AllocatedResources = CopyResourceList(NonPagedPool,
                                                               Stack->Parameters.StartDevice.AllocatedResources);
        if (DeviceExtension->AllocatedResources == NULL)
            return STATUS_NO_MEMORY;

        DeviceExtension->TranslatedResources = CopyResourceList(NonPagedPool,
                                                                Stack->Parameters.StartDevice.AllocatedResourcesTranslated);
        if (DeviceExtension->TranslatedResources == NULL)
            return STATUS_NO_MEMORY;
    }

    /* Get the bus interface of the lower (bus) device */
    Status = QueryBusInterface(DeviceExtension->LowerDevice,
                               (PGUID)&GUID_BUS_INTERFACE_STANDARD,
                               sizeof(BUS_INTERFACE_STANDARD),
                               1,
                               &DeviceExtension->BusInterface,
                               NULL);
    DPRINT1("Status: 0x%08lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        DPRINT1("Context: %p\n", DeviceExtension->BusInterface.Context);
        DeviceExtension->BusInitialized = TRUE;
    }

    /* The port number names the per adapter registry key, so it has to exist before the miniport runs */
    ConfigInfo = IoGetConfigurationInformation();
    DeviceExtension->ScsiPortNumber = ConfigInfo->ScsiPortCount;

    /* Start the miniport (FindAdapter & Initialize) */
    Status = PortFdoStartMiniport(DeviceExtension);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("FdoStartMiniport() failed (Status 0x%08lx)\n", Status);

        if (DeviceExtension->Interrupt != NULL)
        {
            IoDisconnectInterrupt(DeviceExtension->Interrupt);
            DeviceExtension->Interrupt = NULL;
        }

        DeviceExtension->ScsiPortNumber = -1;
        DeviceExtension->PnpState = dsStopped;
        return Status;
    }

    /* SrbExtensionSize is only known once the miniport is up */
    PortAllocateRequestReserve(DeviceExtension);

    /* Claim and increase SCSI port number */
    ConfigInfo->ScsiPortCount++;

    /* Requests that never complete make the adapter reset */
    PortStartWatchdog(DeviceExtension);

    return Status;
}


/*
 * Asks LUN 0 of a target for the list of its logical units. Only the peripheral device and the
 * flat space addressing methods are understood, which covers everything that a LUN number below 256
 * can express. SCSI transmits these structures big endian.
 */
static
NTSTATUS
PortSendReportLuns(
    _In_ PPDO_DEVICE_EXTENSION PdoExtension,
    _Out_writes_to_(MaxLuns, *LunCount) PULONG LunList,
    _In_ ULONG MaxLuns,
    _Out_ PULONG LunCount)
{
    NTSTATUS Status = STATUS_IO_DEVICE_ERROR;
    SCSI_REQUEST_BLOCK Srb;
    PCDB Cdb;
    PIRP Irp;
    IO_STATUS_BLOCK IoStatusBlock;
    PIO_STACK_LOCATION IrpStack;
    KEVENT Event;
    PSENSE_DATA SenseBuffer;
    PUCHAR Data;
    ULONG BufferSize = 8 + 8 * 16;
    ULONG ListLength, Needed, Entries, i;
    ULONG RetryCount = 0;
    BOOLEAN Resized = FALSE;
    BOOLEAN KeepTrying = TRUE;
    UCHAR SrbStatus;

    DPRINT("PortSendReportLuns(%p)\n", PdoExtension);

    *LunCount = 0;

    SenseBuffer = ExAllocatePoolWithTag(NonPagedPool, SENSE_BUFFER_SIZE, TAG_SENSE_DATA);
    if (SenseBuffer == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Data = ExAllocatePoolWithTag(NonPagedPool, BufferSize, TAG_REPORT_LUN_DATA);
    if (Data == NULL)
    {
        ExFreePoolWithTag(SenseBuffer, TAG_SENSE_DATA);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    while (KeepTrying)
    {
        RtlZeroMemory(Data, BufferSize);
        KeInitializeEvent(&Event, NotificationEvent, FALSE);

        Irp = IoBuildDeviceIoControlRequest(IOCTL_SCSI_EXECUTE_IN,
                                            PdoExtension->Device,
                                            NULL,
                                            0,
                                            Data,
                                            BufferSize,
                                            TRUE,
                                            &Event,
                                            &IoStatusBlock);
        if (Irp == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }

        RtlZeroMemory(&Srb, sizeof(SCSI_REQUEST_BLOCK));

        Srb.Length = sizeof(SCSI_REQUEST_BLOCK);
        Srb.OriginalRequest = Irp;
        Srb.PathId = (UCHAR)PdoExtension->Bus;
        Srb.TargetId = (UCHAR)PdoExtension->Target;
        Srb.Lun = (UCHAR)PdoExtension->Lun;
        Srb.Function = SRB_FUNCTION_EXECUTE_SCSI;
        Srb.SrbFlags = SRB_FLAGS_DATA_IN | SRB_FLAGS_DISABLE_SYNCH_TRANSFER;
        Srb.TimeOutValue = 4;
        Srb.CdbLength = 12;

        Srb.SenseInfoBuffer = SenseBuffer;
        Srb.SenseInfoBufferLength = SENSE_BUFFER_SIZE;

        Srb.DataBuffer = Data;
        Srb.DataTransferLength = BufferSize;

        IrpStack = IoGetNextIrpStackLocation(Irp);
        IrpStack->Parameters.Scsi.Srb = &Srb;

        Cdb = (PCDB)Srb.Cdb;
        Cdb->REPORT_LUNS.OperationCode = SCSIOP_REPORT_LUNS;
        Cdb->REPORT_LUNS.AllocationLength[0] = (UCHAR)(BufferSize >> 24);
        Cdb->REPORT_LUNS.AllocationLength[1] = (UCHAR)(BufferSize >> 16);
        Cdb->REPORT_LUNS.AllocationLength[2] = (UCHAR)(BufferSize >> 8);
        Cdb->REPORT_LUNS.AllocationLength[3] = (UCHAR)BufferSize;

        Status = IoCallDriver(PdoExtension->Device, Irp);
        if (Status == STATUS_PENDING)
        {
            KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
            Status = IoStatusBlock.Status;
        }

        SrbStatus = SRB_STATUS(Srb.SrbStatus);

        /* An overrun still delivers the beginning of the list, which holds its length */
        if (SrbStatus == SRB_STATUS_SUCCESS || SrbStatus == SRB_STATUS_DATA_OVERRUN)
        {
            ListLength = ((ULONG)Data[0] << 24) | ((ULONG)Data[1] << 16) |
                         ((ULONG)Data[2] << 8) | (ULONG)Data[3];
            Needed = ListLength + 8;

            /* The buffer was too small: ask again, once, with the size the target reported */
            if (Needed > BufferSize && !Resized && Needed <= 8 + 8 * 256)
            {
                ExFreePoolWithTag(Data, TAG_REPORT_LUN_DATA);
                BufferSize = Needed;
                Data = ExAllocatePoolWithTag(NonPagedPool, BufferSize, TAG_REPORT_LUN_DATA);
                if (Data == NULL)
                {
                    Status = STATUS_INSUFFICIENT_RESOURCES;
                    break;
                }

                Resized = TRUE;
                continue;
            }

            Entries = ((ListLength < BufferSize - 8) ? ListLength : (BufferSize - 8)) / 8;
            for (i = 0; i < Entries && *LunCount < MaxLuns; i++)
            {
                PUCHAR Entry = Data + 8 + i * 8;
                ULONG Method = Entry[0] >> 6;
                ULONG Lun;

                if (Method == 0)
                    Lun = Entry[1];
                else if (Method == 1)
                    Lun = ((ULONG)(Entry[0] & 0x3F) << 8) | Entry[1];
                else
                    continue;

                if (Lun < 256)
                    LunList[(*LunCount)++] = Lun;
            }

            Status = STATUS_SUCCESS;
            break;
        }

        DPRINT1("REPORT_LUNS SRB failed with SrbStatus 0x%08X Status %08X\n", Srb.SrbStatus, Status);

        /* Retry a couple of times if the device did not simply fail to answer */
        if (RetryCount < 2 &&
            SrbStatus != SRB_STATUS_NO_DEVICE &&
            SrbStatus != SRB_STATUS_SELECTION_TIMEOUT &&
            SrbStatus != SRB_STATUS_BAD_FUNCTION &&
            SrbStatus != SRB_STATUS_BAD_SRB_BLOCK_LENGTH)
        {
            RetryCount++;
            continue;
        }

        KeepTrying = FALSE;
        if (SrbStatus == SRB_STATUS_BAD_FUNCTION || SrbStatus == SRB_STATUS_BAD_SRB_BLOCK_LENGTH)
            Status = STATUS_INVALID_DEVICE_REQUEST;
        else
            Status = STATUS_IO_DEVICE_ERROR;
    }

    ExFreePoolWithTag(Data, TAG_REPORT_LUN_DATA);
    ExFreePoolWithTag(SenseBuffer, TAG_SENSE_DATA);

    DPRINT("PortSendReportLuns() done with Status 0x%08X (%lu LUNs)\n", Status, *LunCount);

    return Status;
}


static
NTSTATUS
PortSendInquiry(
    _In_ PPDO_DEVICE_EXTENSION PdoExtension)
{
    IO_STATUS_BLOCK IoStatusBlock;
    PIO_STACK_LOCATION IrpStack;
    KEVENT Event;
//    KIRQL Irql;
    PIRP Irp;
    NTSTATUS Status;
    PSENSE_DATA SenseBuffer;
    BOOLEAN KeepTrying = TRUE;
    ULONG RetryCount = 0;
    SCSI_REQUEST_BLOCK Srb;
    PCDB Cdb;
//    PSCSI_PORT_LUN_EXTENSION LunExtension;
//    PFDO_DEVICE_EXTENSION DeviceExtension;

    DPRINT("PortSendInquiry(%p)\n", PdoExtension);

    if (PdoExtension->InquiryBuffer == NULL)
    {
        PdoExtension->InquiryBuffer = ExAllocatePoolWithTag(NonPagedPool, INQUIRYDATABUFFERSIZE, TAG_INQUIRY_DATA);
        if (PdoExtension->InquiryBuffer == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
    }

    SenseBuffer = ExAllocatePoolWithTag(NonPagedPool, SENSE_BUFFER_SIZE, TAG_SENSE_DATA);
    if (SenseBuffer == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    while (KeepTrying)
    {
        /* Initialize event for waiting */
        KeInitializeEvent(&Event,
                          NotificationEvent,
                          FALSE);

        /* Create an IRP */
        Irp = IoBuildDeviceIoControlRequest(IOCTL_SCSI_EXECUTE_IN,
                                            PdoExtension->Device,
                                            NULL,
                                            0,
                                            PdoExtension->InquiryBuffer,
                                            INQUIRYDATABUFFERSIZE,
                                            TRUE,
                                            &Event,
                                            &IoStatusBlock);
        if (Irp == NULL)
        {
            DPRINT1("IoBuildDeviceIoControlRequest() failed\n");

            /* Quit the loop */
            Status = STATUS_INSUFFICIENT_RESOURCES;
            KeepTrying = FALSE;
            continue;
        }

        /* Prepare SRB */
        RtlZeroMemory(&Srb, sizeof(SCSI_REQUEST_BLOCK));

        Srb.Length = sizeof(SCSI_REQUEST_BLOCK);
        Srb.OriginalRequest = Irp;
        Srb.PathId = PdoExtension->Bus;
        Srb.TargetId = PdoExtension->Target;
        Srb.Lun = PdoExtension->Lun;
        Srb.Function = SRB_FUNCTION_EXECUTE_SCSI;
        Srb.SrbFlags = SRB_FLAGS_DATA_IN | SRB_FLAGS_DISABLE_SYNCH_TRANSFER;
        Srb.TimeOutValue = 4;
        Srb.CdbLength = 6;

        Srb.SenseInfoBuffer = SenseBuffer;
        Srb.SenseInfoBufferLength = SENSE_BUFFER_SIZE;

        Srb.DataBuffer = PdoExtension->InquiryBuffer;
        Srb.DataTransferLength = INQUIRYDATABUFFERSIZE;

        /* Attach Srb to the Irp */
        IrpStack = IoGetNextIrpStackLocation(Irp);
        IrpStack->Parameters.Scsi.Srb = &Srb;

        /* Fill in CDB */
        Cdb = (PCDB)Srb.Cdb;
        Cdb->CDB6INQUIRY.OperationCode = SCSIOP_INQUIRY;
        Cdb->CDB6INQUIRY.LogicalUnitNumber = PdoExtension->Lun;
        Cdb->CDB6INQUIRY.AllocationLength = INQUIRYDATABUFFERSIZE;

        /* Call the driver */
        Status = IoCallDriver(PdoExtension->Device, Irp);

        /* Wait for it to complete */
        if (Status == STATUS_PENDING)
        {
            DPRINT1("PortSendInquiry(): Waiting for the driver to process request...\n");
            KeWaitForSingleObject(&Event,
                                  Executive,
                                  KernelMode,
                                  FALSE,
                                  NULL);
            Status = IoStatusBlock.Status;
        }

        DPRINT1("PortSendInquiry(): Request processed by driver, status = 0x%08X\n", Status);

        if (SRB_STATUS(Srb.SrbStatus) == SRB_STATUS_SUCCESS)
        {
            DPRINT1("Found a device!\n");

            /* Quit the loop */
            Status = STATUS_SUCCESS;
            KeepTrying = FALSE;
            continue;
        }

        DPRINT1("Inquiry SRB failed with SrbStatus 0x%08X\n", Srb.SrbStatus);

        /* Check if the queue is frozen */
        if (Srb.SrbStatus & SRB_STATUS_QUEUE_FROZEN)
        {
            /* Something weird happened, deal with it (unfreeze the queue) */
            KeepTrying = FALSE;

            DPRINT1("SpiSendInquiry(): the queue is frozen at TargetId %d\n", Srb.TargetId);

//            LunExtension = SpiGetLunExtension(DeviceExtension,
//                                              LunInfo->PathId,
//                                              LunInfo->TargetId,
//                                              LunInfo->Lun);

            /* Clear frozen flag */
//            LunExtension->Flags &= ~LUNEX_FROZEN_QUEUE;

            /* Acquire the spinlock */
//            KeAcquireSpinLock(&DeviceExtension->SpinLock, &Irql);

            /* Process the request */
//            SpiGetNextRequestFromLun(DeviceObject->DeviceExtension, LunExtension);

            /* SpiGetNextRequestFromLun() releases the spinlock,
                so we just lower irql back to what it was before */
//            KeLowerIrql(Irql);
        }

        /* Check if data overrun happened */
        if (SRB_STATUS(Srb.SrbStatus) == SRB_STATUS_DATA_OVERRUN)
        {
            DPRINT("Data overrun at TargetId %d\n", PdoExtension->Target);

            /* Quit the loop */
            Status = STATUS_SUCCESS;
            KeepTrying = FALSE;
        }
        else if ((Srb.SrbStatus & SRB_STATUS_AUTOSENSE_VALID) &&
                 SenseBuffer->SenseKey == SCSI_SENSE_ILLEGAL_REQUEST)
        {
            /* LUN is not valid, but some device responds there.
                Mark it as invalid anyway */

            /* Quit the loop */
            Status = STATUS_INVALID_DEVICE_REQUEST;
            KeepTrying = FALSE;
        }
        else
        {
            /* Retry a couple of times if no timeout happened */
            if ((RetryCount < 2) &&
                (SRB_STATUS(Srb.SrbStatus) != SRB_STATUS_NO_DEVICE) &&
                (SRB_STATUS(Srb.SrbStatus) != SRB_STATUS_SELECTION_TIMEOUT))
            {
                RetryCount++;
                KeepTrying = TRUE;
            }
            else
            {
                /* That's all, quit the loop */
                KeepTrying = FALSE;

                /* Set status according to SRB status */
                if (SRB_STATUS(Srb.SrbStatus) == SRB_STATUS_BAD_FUNCTION ||
                    SRB_STATUS(Srb.SrbStatus) == SRB_STATUS_BAD_SRB_BLOCK_LENGTH)
                {
                    Status = STATUS_INVALID_DEVICE_REQUEST;
                }
                else
                {
                    Status = STATUS_IO_DEVICE_ERROR;
                }
            }
        }
    }

    /* Free the sense buffer */
    ExFreePoolWithTag(SenseBuffer, TAG_SENSE_DATA);

    DPRINT1("PortSendInquiry() done with Status 0x%08X\n", Status);

    return Status;
}



/*
 * Makes sure that a LUN has a device object if (and only if) something answers there. LUNs that
 * were found by an earlier scan keep the device object they have.
 */
static
NTSTATUS
PortFdoProbeLun(
    _In_ PFDO_DEVICE_EXTENSION DeviceExtension,
    _In_ ULONG Bus,
    _In_ ULONG Target,
    _In_ ULONG Lun)
{
    PPDO_DEVICE_EXTENSION PdoExtension;
    NTSTATUS Status;

    if (FdoFindLun(DeviceExtension, Bus, Target, Lun) != NULL)
        return STATUS_SUCCESS;

    Status = PortCreatePdo(DeviceExtension, Bus, Target, Lun, &PdoExtension);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = PortSendInquiry(PdoExtension);
    DPRINT("PortSendInquiry(%lu:%lu:%lu) returned 0x%08lx\n", Bus, Target, Lun, Status);

    /* Peripheral qualifier 3: the target is there, but no device is at this LUN */
    if (NT_SUCCESS(Status) && PdoExtension->InquiryBuffer->DeviceTypeQualifier == 3)
        Status = STATUS_NO_SUCH_DEVICE;

    if (!NT_SUCCESS(Status))
    {
        PortDeletePdo(PdoExtension);
        return Status;
    }

    DPRINT("VendorId: %.8s\n", PdoExtension->InquiryBuffer->VendorId);
    DPRINT("ProductId: %.16s\n", PdoExtension->InquiryBuffer->ProductId);
    DPRINT("ProductRevisionLevel: %.4s\n", PdoExtension->InquiryBuffer->ProductRevisionLevel);

    return STATUS_SUCCESS;
}


static
NTSTATUS
PortFdoScanBus(
    _In_ PFDO_DEVICE_EXTENSION DeviceExtension)
{
    PPDO_DEVICE_EXTENSION PdoExtension;
    ULONG Bus, Target, Index;
    ULONG LunList[64];
    ULONG LunCount;
    ULONG MaxLuns;
    NTSTATUS Status;

    DPRINT("PortFdoScanBus(%p)\n", DeviceExtension);

    DPRINT("NumberOfBuses: %lu\n", DeviceExtension->Miniport.PortConfig.NumberOfBuses);
    DPRINT("MaximumNumberOfTargets: %lu\n", DeviceExtension->Miniport.PortConfig.MaximumNumberOfTargets);
    DPRINT("MaximumNumberOfLogicalUnits: %lu\n", DeviceExtension->Miniport.PortConfig.MaximumNumberOfLogicalUnits);

    MaxLuns = DeviceExtension->Miniport.PortConfig.MaximumNumberOfLogicalUnits;

    /* Scan all buses */
    for (Bus = 0; Bus < DeviceExtension->Miniport.PortConfig.NumberOfBuses; Bus++)
    {
        /* Scan all targets */
        for (Target = 0; Target < DeviceExtension->Miniport.PortConfig.MaximumNumberOfTargets; Target++)
        {
            /* LUN 0 has to answer, it is also the one that is asked for the other LUNs */
            Status = PortFdoProbeLun(DeviceExtension, Bus, Target, 0);
            if (!NT_SUCCESS(Status))
                continue;

            PdoExtension = FdoFindLun(DeviceExtension, Bus, Target, 0);
            if (PdoExtension == NULL)
                continue;

            Status = PortSendReportLuns(PdoExtension, LunList, RTL_NUMBER_OF(LunList), &LunCount);
            if (!NT_SUCCESS(Status))
                continue;

            for (Index = 0; Index < LunCount; Index++)
            {
                if (LunList[Index] == 0 || (MaxLuns != 0 && LunList[Index] >= MaxLuns))
                    continue;

                PortFdoProbeLun(DeviceExtension, Bus, Target, LunList[Index]);
            }
        }
    }

    DPRINT("PortFdoScanBus() done!\n");

    return STATUS_SUCCESS;
}


static
NTSTATUS
PortFdoQueryBusRelations(
    _In_ PFDO_DEVICE_EXTENSION DeviceExtension,
    _Out_ PULONG_PTR Information)
{
    NTSTATUS Status = STATUS_SUCCESS;
    PDEVICE_RELATIONS DeviceRelations = NULL;
    PPDO_DEVICE_EXTENSION PdoExtension;
    KLOCK_QUEUE_HANDLE LockHandle;
    PLIST_ENTRY PdoEntry;
    ULONG PdoCount, PdoIndex = 0;

    DPRINT("PortFdoQueryBusRelations(%p %p)\n",
            DeviceExtension, Information);

    /* Nothing can be asked of an adapter that is not running */
    if (DeviceExtension->PnpState != dsStarted)
    {
        *Information = 0;
        return STATUS_SUCCESS;
    }

    Status = PortFdoScanBus(DeviceExtension);

    PdoCount = DeviceExtension->PdoCount;

    DPRINT1("Units found: %lu\n", PdoCount);

    /* Following part referred to SCSIport */
    DeviceRelations = ExAllocatePoolWithTag(PagedPool,
                                            FIELD_OFFSET(DEVICE_RELATIONS, Objects[PdoCount]),
                                            TAG_DEVICE_RELATION);
    if (!DeviceRelations)
    {
        *Information = 0;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* Set PDO pointers */
    KeAcquireInStackQueuedSpinLock(&DeviceExtension->PdoListLock, &LockHandle);

    for (PdoEntry = DeviceExtension->PdoListHead.Flink;
         PdoEntry != &DeviceExtension->PdoListHead && PdoIndex < PdoCount;
         PdoEntry = PdoEntry->Flink)
    {
        PdoExtension = CONTAINING_RECORD(PdoEntry,
                                         PDO_DEVICE_EXTENSION,
                                         PdoListEntry);

        if (PdoExtension->PnpState == dsRemoved ||
            PdoExtension->PnpState == dsSurpriseRemoved)
        {
            continue;
        }

        ObReferenceObject(PdoExtension->Device);

        DeviceRelations->Objects[PdoIndex] = PdoExtension->Device;

        /* Next one */
        ++PdoIndex;
    }

    KeReleaseInStackQueuedSpinLock(&LockHandle);

    DeviceRelations->Count = PdoIndex;

    *Information = (ULONG_PTR)DeviceRelations;

    return Status;
}


static
NTSTATUS
PortFdoFilterRequirements(
    PFDO_DEVICE_EXTENSION DeviceExtension,
    PIRP Irp)
{
    PIO_RESOURCE_REQUIREMENTS_LIST RequirementsList;

    DPRINT("PortFdoFilterRequirements(%p %p)\n", DeviceExtension, Irp);

    /* Get the bus number and the slot number */
    RequirementsList =(PIO_RESOURCE_REQUIREMENTS_LIST)Irp->IoStatus.Information;
    if (RequirementsList != NULL)
    {
        DeviceExtension->BusNumber = RequirementsList->BusNumber;
        DeviceExtension->SlotNumber = RequirementsList->SlotNumber;
    }

    return STATUS_SUCCESS;
}


PPDO_DEVICE_EXTENSION
FdoFindLun(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ ULONG Bus,
    _In_ ULONG Target,
    _In_ ULONG Lun)
{
    PPDO_DEVICE_EXTENSION PdoExtension;
    KLOCK_QUEUE_HANDLE LockHandle;
    PLIST_ENTRY PdoEntry;

    KeAcquireInStackQueuedSpinLock(&FdoExtension->PdoListLock, &LockHandle);

    for (PdoEntry = FdoExtension->PdoListHead.Flink;
         PdoEntry != &FdoExtension->PdoListHead;
         PdoEntry = PdoEntry->Flink)
    {
        PdoExtension = CONTAINING_RECORD(PdoEntry, PDO_DEVICE_EXTENSION, PdoListEntry);

        if (PdoExtension->Bus == Bus && PdoExtension->Target == Target &&
            PdoExtension->Lun == Lun)
        {
            KeReleaseInStackQueuedSpinLock(&LockHandle);
            return PdoExtension;
        }
    }

    KeReleaseInStackQueuedSpinLock(&LockHandle);
    return NULL;
}


NTSTATUS
NTAPI
PortFdoScsi(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PFDO_DEVICE_EXTENSION DeviceExtension;
//    PIO_STACK_LOCATION Stack;
    ULONG_PTR Information = 0;
    NTSTATUS Status = STATUS_NOT_SUPPORTED;

    DPRINT("PortFdoScsi(%p %p)\n", DeviceObject, Irp);

    DeviceExtension = (PFDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    ASSERT(DeviceExtension);
    ASSERT(DeviceExtension->ExtensionType == FdoExtension);

//    Stack = IoGetCurrentIrpStackLocation(Irp);


    Irp->IoStatus.Information = Information;
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return Status;
}


/*
 * Gives back everything the adapter holds. Child device objects go first, the miniport has no
 * further use for any of the resources once its requests are gone.
 */
static
VOID
PortFdoReleaseAdapter(
    _In_ PFDO_DEVICE_EXTENSION DeviceExtension)
{
    PDRIVER_OBJECT_EXTENSION DriverExtension = DeviceExtension->DriverExtension;
    PPDO_DEVICE_EXTENSION PdoExtension;
    PTIMER_ENTRY TimerEntry;
    PMAPPED_ADDRESS Mapping;
    PLIST_ENTRY Entry;

    DeviceExtension->PnpState = dsRemoved;

    PortStopWatchdog(DeviceExtension);
    KeCancelTimer(&DeviceExtension->Timer);
    KeCancelTimer(&DeviceExtension->PauseTimer);
    KeRemoveQueueDpc(&DeviceExtension->TimerDpc);

    if (DeviceExtension->Interrupt != NULL)
    {
        IoDisconnectInterrupt(DeviceExtension->Interrupt);
        DeviceExtension->Interrupt = NULL;
    }

    /*
     * No DPC of ours may run once the device objects are gone. Whatever is already queued is
     * dequeued, and the completions that were queued before are finished here, at DISPATCH_LEVEL
     * as the DMA adapter wants it.
     */
    KeRemoveQueueDpc(&DeviceExtension->KickDpc);
    KeRemoveQueueDpc(&DeviceExtension->PauseDpc);
    KeRemoveQueueDpc(&DeviceExtension->WatchdogDpc);
    KeRemoveQueueDpc(&DeviceExtension->Device->Dpc);
    {
        KIRQL OldIrql;

        KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
        PortCompletionDpc(NULL, DeviceExtension, NULL, NULL);
        KeLowerIrql(OldIrql);
    }

    PortFlushStarvedRequests(DeviceExtension);

    /* The LUN device objects */
    while (!IsListEmpty(&DeviceExtension->PdoListHead))
    {
        PdoExtension = CONTAINING_RECORD(DeviceExtension->PdoListHead.Flink,
                                         PDO_DEVICE_EXTENSION,
                                         PdoListEntry);
        PortDeletePdo(PdoExtension);
    }

    /* Timers of the miniport */
    while (!IsListEmpty(&DeviceExtension->TimerListHead))
    {
        Entry = RemoveHeadList(&DeviceExtension->TimerListHead);
        TimerEntry = CONTAINING_RECORD(Entry, TIMER_ENTRY, ListEntry);
        KeCancelTimer(&TimerEntry->Timer);
        KeRemoveQueueDpc(&TimerEntry->TimerCallbackDpc);
        ExFreePoolWithTag(TimerEntry, TAG_MINIPORT_DATA);
    }
    DeviceExtension->TimerCount = 0;

    /* Mapped device memory */
    while (DeviceExtension->MappedAddressList != NULL)
    {
        Mapping = DeviceExtension->MappedAddressList;
        DeviceExtension->MappedAddressList = Mapping->NextMappedAddress;
        MmUnmapIoSpace(Mapping->MappedAddress, Mapping->NumberOfBytes);
        ExFreePoolWithTag(Mapping, TAG_ADDRESS_MAPPING);
    }

    if (DeviceExtension->DmaAdapter != NULL)
    {
        if (DeviceExtension->UncachedExtensionVirtualBase != NULL)
        {
            DeviceExtension->DmaAdapter->DmaOperations->
                FreeCommonBuffer(DeviceExtension->DmaAdapter,
                                 DeviceExtension->UncachedExtensionSize,
                                 DeviceExtension->UncachedExtensionPhysicalBase,
                                 DeviceExtension->UncachedExtensionVirtualBase,
                                 FALSE);
            DeviceExtension->UncachedExtensionVirtualBase = NULL;
        }

        DeviceExtension->DmaAdapter->DmaOperations->PutDmaAdapter(DeviceExtension->DmaAdapter);
        DeviceExtension->DmaAdapter = NULL;
    }

    PortFreeRequestReserve(DeviceExtension);
    ExDeleteNPagedLookasideList(&DeviceExtension->RequestReferenceLookaside);

    if (DeviceExtension->AllocatedResources != NULL)
    {
        ExFreePoolWithTag(DeviceExtension->AllocatedResources, TAG_RESOURCE_LIST);
        DeviceExtension->AllocatedResources = NULL;
    }

    if (DeviceExtension->TranslatedResources != NULL)
    {
        ExFreePoolWithTag(DeviceExtension->TranslatedResources, TAG_RESOURCE_LIST);
        DeviceExtension->TranslatedResources = NULL;
    }

    if (DeviceExtension->Miniport.PortConfig.AccessRanges != NULL)
    {
        ExFreePoolWithTag(DeviceExtension->Miniport.PortConfig.AccessRanges, TAG_ACCRESS_RANGE);
        DeviceExtension->Miniport.PortConfig.AccessRanges = NULL;
    }

    if (DeviceExtension->Miniport.MiniportExtension != NULL)
    {
        ExFreePoolWithTag(DeviceExtension->Miniport.MiniportExtension, TAG_MINIPORT_DATA);
        DeviceExtension->Miniport.MiniportExtension = NULL;
    }

    if (DriverExtension != NULL)
    {
        StorpInterlockedRemoveEntryListCounted(&DriverExtension->AdapterListLock,
                                               &DeviceExtension->AdapterListEntry,
                                               &DriverExtension->AdapterCount);
    }
}


NTSTATUS
NTAPI
PortFdoPnp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PFDO_DEVICE_EXTENSION DeviceExtension;
    PIO_STACK_LOCATION Stack;
    ULONG_PTR Information = 0;
    NTSTATUS Status = STATUS_NOT_SUPPORTED;

    DPRINT1("PortFdoPnp(%p %p)\n",
            DeviceObject, Irp);

    DeviceExtension = (PFDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    ASSERT(DeviceExtension);
    ASSERT(DeviceExtension->ExtensionType == FdoExtension);

    Stack = IoGetCurrentIrpStackLocation(Irp);

    switch (Stack->MinorFunction)
    {
        case IRP_MN_START_DEVICE: /* 0x00 */
            DPRINT("IRP_MJ_PNP / IRP_MN_START_DEVICE\n");
            Status = PortFdoStartDevice(DeviceExtension, Irp);
            break;

        case IRP_MN_QUERY_REMOVE_DEVICE: /* 0x01 */
        case IRP_MN_CANCEL_REMOVE_DEVICE: /* 0x03 */
        case IRP_MN_QUERY_STOP_DEVICE: /* 0x05 */
        case IRP_MN_CANCEL_STOP_DEVICE: /* 0x06 */
            /* We have no objection; the lower driver gets its say */
            Irp->IoStatus.Status = STATUS_SUCCESS;
            return ForwardIrpAndForget(DeviceExtension->LowerDevice, Irp);

        case IRP_MN_REMOVE_DEVICE: /* 0x02 */
            DPRINT1("IRP_MJ_PNP / IRP_MN_REMOVE_DEVICE\n");
            PortFdoReleaseAdapter(DeviceExtension);

            Irp->IoStatus.Status = STATUS_SUCCESS;
            IoSkipCurrentIrpStackLocation(Irp);
            Status = IoCallDriver(DeviceExtension->LowerDevice, Irp);

            IoDetachDevice(DeviceExtension->LowerDevice);
            IoDeleteDevice(DeviceObject);
            return Status;

        case IRP_MN_STOP_DEVICE: /* 0x04 */
            DPRINT1("IRP_MJ_PNP / IRP_MN_STOP_DEVICE\n");
            PortStopWatchdog(DeviceExtension);
            DeviceExtension->PnpState = dsStopped;

            Irp->IoStatus.Status = STATUS_SUCCESS;
            return ForwardIrpAndForget(DeviceExtension->LowerDevice, Irp);

        case IRP_MN_QUERY_DEVICE_RELATIONS: /* 0x07 */
            switch (Stack->Parameters.QueryDeviceRelations.Type)
            {
                case BusRelations:
                    DPRINT("    IRP_MJ_PNP / IRP_MN_QUERY_DEVICE_RELATIONS / BusRelations\n");
                    Status = PortFdoQueryBusRelations(DeviceExtension, &Information);
                    break;

                case RemovalRelations:
                    DPRINT1("    IRP_MJ_PNP / IRP_MN_QUERY_DEVICE_RELATIONS / RemovalRelations\n");
                    return ForwardIrpAndForget(DeviceExtension->LowerDevice, Irp);

                default:
                    DPRINT1("    IRP_MJ_PNP / IRP_MN_QUERY_DEVICE_RELATIONS / Unknown type 0x%lx\n",
                            Stack->Parameters.QueryDeviceRelations.Type);
                    return ForwardIrpAndForget(DeviceExtension->LowerDevice, Irp);
            }
            break;

        case IRP_MN_FILTER_RESOURCE_REQUIREMENTS: /* 0x0d */
            DPRINT("IRP_MJ_PNP / IRP_MN_FILTER_RESOURCE_REQUIREMENTS\n");
            PortFdoFilterRequirements(DeviceExtension, Irp);
            return ForwardIrpAndForget(DeviceExtension->LowerDevice, Irp);

        case IRP_MN_SURPRISE_REMOVAL: /* 0x17 */
            DPRINT1("IRP_MJ_PNP / IRP_MN_SURPRISE_REMOVAL\n");
            PortStopWatchdog(DeviceExtension);
            DeviceExtension->PnpState = dsSurpriseRemoved;

            Irp->IoStatus.Status = STATUS_SUCCESS;
            return ForwardIrpAndForget(DeviceExtension->LowerDevice, Irp);

        /* Whatever the bus driver has to say about these is final: device state, usage (paging) */
        case IRP_MN_QUERY_PNP_DEVICE_STATE: /* 0x14 */
        case IRP_MN_DEVICE_USAGE_NOTIFICATION: /* 0x16 */
        default:
            DPRINT("IRP_MJ_PNP / IRP_MN 0x%lx forwarded\n", Stack->MinorFunction);
            return ForwardIrpAndForget(DeviceExtension->LowerDevice, Irp);
    }

    Irp->IoStatus.Information = Information;
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return Status;
}

/* EOF */
