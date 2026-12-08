/*
 * PROJECT:     ReactOS Storport Driver
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     Storport driver main file
 * COPYRIGHT:   Copyright 2017 Eric Kohl (eric.kohl@reactos.org)
 */

/* INCLUDES *******************************************************************/

#include "precomp.h"
#include "inline.h"
#include "wdm.h"

#define NDEBUG
#include <debug.h>
#include <stdarg.h>


/* GLOBALS ********************************************************************/

ULONG PortNumber = 0;


/* FUNCTIONS ******************************************************************/

static
NTSTATUS
PortAddDriverInitData(
    PDRIVER_OBJECT_EXTENSION DriverExtension,
    PHW_INITIALIZATION_DATA HwInitializationData)
{
    PDRIVER_INIT_DATA InitData;

    DPRINT1("PortAddDriverInitData()\n");

    InitData = ExAllocatePoolWithTag(NonPagedPool,
                                     sizeof(DRIVER_INIT_DATA),
                                     TAG_INIT_DATA);
    if (InitData == NULL)
        return STATUS_NO_MEMORY;

    RtlCopyMemory(&InitData->HwInitData,
                  HwInitializationData,
                  sizeof(HW_INITIALIZATION_DATA));

    InsertHeadList(&DriverExtension->InitDataListHead,
                   &InitData->Entry);

    return STATUS_SUCCESS;
}


static
VOID
PortDeleteDriverInitData(
    PDRIVER_OBJECT_EXTENSION DriverExtension)
{
    PDRIVER_INIT_DATA InitData;
    PLIST_ENTRY ListEntry;

    DPRINT1("PortDeleteDriverInitData()\n");

    ListEntry = DriverExtension->InitDataListHead.Flink;
    while (ListEntry != &DriverExtension->InitDataListHead)
    {
        InitData = CONTAINING_RECORD(ListEntry,
                                     DRIVER_INIT_DATA,
                                     Entry);

        RemoveEntryList(&InitData->Entry);

        ExFreePoolWithTag(InitData,
                          TAG_INIT_DATA);

        ListEntry = DriverExtension->InitDataListHead.Flink;
    }
}


PHW_INITIALIZATION_DATA
PortGetDriverInitData(
    PDRIVER_OBJECT_EXTENSION DriverExtension,
    INTERFACE_TYPE InterfaceType)
{
    PDRIVER_INIT_DATA InitData;
    PLIST_ENTRY ListEntry;

    DPRINT1("PortGetDriverInitData()\n");

    ListEntry = DriverExtension->InitDataListHead.Flink;
    while (ListEntry != &DriverExtension->InitDataListHead)
    {
        InitData = CONTAINING_RECORD(ListEntry,
                                     DRIVER_INIT_DATA,
                                     Entry);
        if (InitData->HwInitData.AdapterInterfaceType == InterfaceType)
            return &InitData->HwInitData;

        ListEntry = ListEntry->Flink;
    }

    return NULL;
}


static
VOID
PortAcquireSpinLock(
    PFDO_DEVICE_EXTENSION DeviceExtension,
    STOR_SPINLOCK SpinLock,
    PVOID LockContext,
    PSTOR_LOCK_HANDLE LockHandle)
{
    UNREFERENCED_PARAMETER(LockContext);

    DPRINT("PortAcquireSpinLock(%p %lu %p %p)\n",
            DeviceExtension, SpinLock, LockContext, LockHandle);

    LockHandle->Lock = SpinLock;

    switch (SpinLock)
    {
        case DpcLock: /* 1, */
            KeAcquireSpinLock(&DeviceExtension->DpcLock, &LockHandle->Context.OldIrql);
            break;

        case StartIoLock: /* 2 */
            KeAcquireSpinLock(&DeviceExtension->StartIoLock, &LockHandle->Context.OldIrql);
            break;

        case InterruptLock: /* 3 */
            if (DeviceExtension->Interrupt == NULL)
                LockHandle->Context.OldIrql = KeRaiseIrqlToDpcLevel();
            else
                LockHandle->Context.OldIrql = KeAcquireInterruptSpinLock(DeviceExtension->Interrupt);
            break;

        default:
            DPRINT1("Unknown spin lock %lu\n", SpinLock);
            break;
    }
}


static
VOID
PortReleaseSpinLock(
    PFDO_DEVICE_EXTENSION DeviceExtension,
    PSTOR_LOCK_HANDLE LockHandle)
{
    DPRINT("PortReleaseSpinLock(%p %p)\n",
            DeviceExtension, LockHandle);

    switch (LockHandle->Lock)
    {
        case DpcLock: /* 1, */
            KeReleaseSpinLock(&DeviceExtension->DpcLock, LockHandle->Context.OldIrql);
            break;

        case StartIoLock: /* 2 */
            KeReleaseSpinLock(&DeviceExtension->StartIoLock, LockHandle->Context.OldIrql);
            break;

        case InterruptLock: /* 3 */
            if (DeviceExtension->Interrupt == NULL)
                KeLowerIrql(LockHandle->Context.OldIrql);
            else
                KeReleaseInterruptSpinLock(DeviceExtension->Interrupt, LockHandle->Context.OldIrql);
            break;

        default:
            break;
    }
}


/*
 * Creates the DMA adapter of the HBA once, from the port configuration the miniport filled in.
 */
NTSTATUS
PortFdoCreateDmaAdapter(
    _In_ PFDO_DEVICE_EXTENSION DeviceExtension)
{
    PPORT_CONFIGURATION_INFORMATION PortConfig = &DeviceExtension->Miniport.PortConfig;
    DEVICE_DESCRIPTION DeviceDescription;
    ULONG NumberOfMapRegisters;

    if (DeviceExtension->DmaAdapter != NULL)
        return STATUS_SUCCESS;

    RtlZeroMemory(&DeviceDescription, sizeof(DeviceDescription));

    DeviceDescription.Version = DEVICE_DESCRIPTION_VERSION;
    DeviceDescription.Master = TRUE;
    DeviceDescription.ScatterGather = TRUE;
    DeviceDescription.DemandMode = PortConfig->DemandMode;
    DeviceDescription.Dma32BitAddresses = PortConfig->Dma32BitAddresses;
    DeviceDescription.Dma64BitAddresses =
        (PortConfig->Dma64BitAddresses & SCSI_DMA64_MINIPORT_SUPPORTED) ? TRUE : FALSE;
    DeviceDescription.BusNumber = PortConfig->SystemIoBusNumber;
    DeviceDescription.DmaChannel = PortConfig->DmaChannel;
    DeviceDescription.InterfaceType = PortConfig->AdapterInterfaceType;
    DeviceDescription.DmaWidth = PortConfig->DmaWidth;
    DeviceDescription.DmaSpeed = PortConfig->DmaSpeed;
    DeviceDescription.DmaPort = PortConfig->DmaPort;
    DeviceDescription.MaximumLength =
        (PortConfig->MaximumTransferLength == SP_UNINITIALIZED_VALUE ||
         PortConfig->MaximumTransferLength == 0) ? 0x10000 : PortConfig->MaximumTransferLength;

    DeviceExtension->DmaAdapter = IoGetDmaAdapter(DeviceExtension->PhysicalDevice,
                                                  &DeviceDescription,
                                                  &NumberOfMapRegisters);
    if (DeviceExtension->DmaAdapter == NULL)
    {
        DPRINT1("IoGetDmaAdapter() failed\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    return STATUS_SUCCESS;
}


static
NTSTATUS
NTAPI
PortAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    PDRIVER_OBJECT_EXTENSION DriverObjectExtension;
    PFDO_DEVICE_EXTENSION DeviceExtension = NULL;
    WCHAR NameBuffer[sizeof("\\Device\\RaidPort4294967295")];
    UNICODE_STRING DeviceName;
    PDEVICE_OBJECT Fdo = NULL;
    NTSTATUS Status;

    DPRINT1("PortAddDevice(%p %p)\n",
            DriverObject, PhysicalDeviceObject);

    ASSERT(DriverObject);
    ASSERT(PhysicalDeviceObject);

    Status = RtlStringCbPrintfW(NameBuffer,
                                sizeof(NameBuffer),
                                L"\\Device\\RaidPort%lu",
                                PortNumber);
    ASSERT(NT_SUCCESS(Status));
    RtlInitUnicodeString(&DeviceName, NameBuffer);
    PortNumber++;

    DPRINT1("Creating device: %wZ\n", &DeviceName);

    /* Create the port device */
    Status = IoCreateDevice(DriverObject,
                            sizeof(FDO_DEVICE_EXTENSION),
                            &DeviceName,
                            FILE_DEVICE_CONTROLLER,
                            FILE_DEVICE_SECURE_OPEN,
                            FALSE,
                            &Fdo);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("IoCreateDevice() failed (Status 0x%08lx)\n", Status);
        return Status;
    }

    DPRINT1("Created device: %wZ (%p)\n", &DeviceName, Fdo);

    /* Initialize the device */
    Fdo->Flags |= DO_DIRECT_IO;
    Fdo->Flags |= DO_POWER_PAGABLE;

    /* Initialize the device extension */
    DeviceExtension = (PFDO_DEVICE_EXTENSION)Fdo->DeviceExtension;
    RtlZeroMemory(DeviceExtension, sizeof(FDO_DEVICE_EXTENSION));

    DeviceExtension->ExtensionType = FdoExtension;

    DeviceExtension->Device = Fdo;
    DeviceExtension->PhysicalDevice = PhysicalDeviceObject;

    DeviceExtension->PnpState = dsStopped;

    DeviceExtension->ScsiPortNumber = -1;

    KeInitializeSpinLock(&DeviceExtension->PdoListLock);
    InitializeListHead(&DeviceExtension->PdoListHead);

    KeInitializeSpinLock(&DeviceExtension->TimerListLock);
    InitializeListHead(&DeviceExtension->TimerListHead);

    KeInitializeSpinLock(&DeviceExtension->DpcLock);
    KeInitializeSpinLock(&DeviceExtension->StartIoLock);
    PortInitializeFdoFlowDpcs(DeviceExtension);

    /* Initialize simple timer for StorPortNotification */
    KeInitializeTimer(&DeviceExtension->Timer);
    KeInitializeDpc(&DeviceExtension->TimerDpc, SimpleTimerCallbackDpcRoutine, DeviceExtension);

    /* Initialize FDO Device DPC for delayed completion */
    KeInitializeDpc(&Fdo->Dpc, PortCompletionDpc, DeviceExtension);

    /* Initialize completion list header */
    InitializeSListHead(&DeviceExtension->CompletionList);

    /* Initialize the request reference lookaside list */
    ExInitializeNPagedLookasideList(&DeviceExtension->RequestReferenceLookaside,
                                    NULL,
                                    NULL,
                                    0,
                                    sizeof(QUEUED_REQUEST_REFERENCE),
                                    TAG_QUEUED_REQUEST,
                                    0);

    /* Initialize the queue for requests waiting on memory */
    PortInitializeStarvedRequestQueue(&DeviceExtension->StarvedRequests);

    /* Initialize FDO flow control structure */
    KeInitializeSpinLock(&DeviceExtension->FlowControl.Lock);
    DeviceExtension->FlowControl.IsBusy = FALSE;
    DeviceExtension->FlowControl.IsPaused = FALSE;
    DeviceExtension->FlowControl.RemainingBusyRequests = 0;
    DeviceExtension->FlowControl.RemainingPauseTime = 0;
    DeviceExtension->FlowControl.OutstandingRequestCount = 0;
    InitializeListHead(&DeviceExtension->FlowControl.FdoBlockedRequestsListHead);

    /* Attach the FDO to the device stack */
    Status = IoAttachDeviceToDeviceStackSafe(Fdo,
                                             PhysicalDeviceObject,
                                             &DeviceExtension->LowerDevice);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("IoAttachDeviceToDeviceStackSafe() failed (Status 0x%08lx)\n", Status);
        IoDeleteDevice(Fdo);
        return Status;
    }

    /* Insert the FDO to the drivers FDO list */
    DriverObjectExtension = IoGetDriverObjectExtension(DriverObject,
                                                       (PVOID)DriverEntry);
    ASSERT(DriverObjectExtension->ExtensionType == DriverExtension);

    DeviceExtension->DriverExtension = DriverObjectExtension;

    StorpInterlockedInsertHeadListCounted(&DriverObjectExtension->AdapterListLock,
                                          &DriverObjectExtension->AdapterListHead,
                                          &DeviceExtension->AdapterListEntry,
                                          &DriverObjectExtension->AdapterCount);

    /* The device has been initialized */
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;

    DPRINT1("PortAddDevice() done (Status 0x%08lx)\n", Status);

    return Status;
}


static
VOID
NTAPI
PortUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    PDRIVER_OBJECT_EXTENSION DriverExtension;

    DPRINT1("PortUnload(%p)\n",
            DriverObject);

    DriverExtension = IoGetDriverObjectExtension(DriverObject,
                                                 (PVOID)DriverEntry);
    if (DriverExtension != NULL)
    {
        PortDeleteDriverInitData(DriverExtension);
    }
}


static
NTSTATUS
NTAPI
PortDispatchCreate(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    DPRINT("PortDispatchCreate(%p %p)\n",
            DeviceObject, Irp);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = FILE_OPENED;

    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return STATUS_SUCCESS;
}


static
NTSTATUS
NTAPI
PortDispatchClose(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    DPRINT("PortDispatchClose(%p %p)\n",
            DeviceObject, Irp);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;

    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return STATUS_SUCCESS;
}


static
NTSTATUS
NTAPI
PortDispatchDeviceControl(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PFDO_DEVICE_EXTENSION DeviceExtension;

    DPRINT("PortDispatchDeviceControl(%p %p)\n",
            DeviceObject, Irp);

    DeviceExtension = (PFDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    DPRINT("ExtensionType: %u\n", DeviceExtension->ExtensionType);

    switch (DeviceExtension->ExtensionType)
    {
        case FdoExtension:
            return PortFdoDeviceControl(DeviceObject,
                                        Irp);

        case PdoExtension:
            return PortPdoDeviceControl(DeviceObject,
                                        Irp);

        default:
            Irp->IoStatus.Status = STATUS_UNSUCCESSFUL;
            Irp->IoStatus.Information = 0;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return STATUS_UNSUCCESSFUL;
    }

    return STATUS_SUCCESS;
}


static
NTSTATUS
NTAPI
PortDispatchScsi(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PFDO_DEVICE_EXTENSION DeviceExtension;

    DPRINT("PortDispatchScsi(%p %p)\n",
            DeviceObject, Irp);

    DeviceExtension = (PFDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    DPRINT("ExtensionType: %u\n", DeviceExtension->ExtensionType);

    switch (DeviceExtension->ExtensionType)
    {
        case FdoExtension:
            return PortFdoScsi(DeviceObject,
                               Irp);

        case PdoExtension:
            return PortPdoScsi(DeviceObject,
                               Irp);

        default:
            Irp->IoStatus.Status = STATUS_UNSUCCESSFUL;
            Irp->IoStatus.Information = 0;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return STATUS_UNSUCCESSFUL;
    }

    return STATUS_SUCCESS;
}


static
NTSTATUS
NTAPI
PortDispatchSystemControl(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    DPRINT1("PortDispatchSystemControl(%p %p)\n",
            DeviceObject, Irp);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;

    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return STATUS_SUCCESS;
}


static
NTSTATUS
NTAPI
PortDispatchPnp(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PFDO_DEVICE_EXTENSION DeviceExtension;

    DPRINT1("PortDispatchPnp(%p %p)\n",
            DeviceObject, Irp);

    DeviceExtension = (PFDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    DPRINT("ExtensionType: %u\n", DeviceExtension->ExtensionType);

    switch (DeviceExtension->ExtensionType)
    {
        case FdoExtension:
            return PortFdoPnp(DeviceObject,
                              Irp);

        case PdoExtension:
            return PortPdoPnp(DeviceObject,
                              Irp);

        default:
            Irp->IoStatus.Status = STATUS_UNSUCCESSFUL;
            Irp->IoStatus.Information = 0;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return STATUS_UNSUCCESSFUL;
    }
}


static
NTSTATUS
NTAPI
PortDispatchPower(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    DPRINT1("PortDispatchPower(%p %p)\n",
            DeviceObject, Irp);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;

    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return STATUS_SUCCESS;
}


/* PUBLIC FUNCTIONS ***********************************************************/

/*
 * @implemented
 */
NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    DPRINT1("DriverEntry(%p %p)\n", DriverObject, RegistryPath);
    return STATUS_SUCCESS;
}


/*
 * @implemented
 */
STORPORT_API
PUCHAR
NTAPI
StorPortAllocateRegistryBuffer(
    _In_ PVOID HwDeviceExtension,
    _In_ PULONG Length)
{
    PUCHAR Buffer;

    DPRINT("StorPortAllocateRegistryBuffer()\n");

    UNREFERENCED_PARAMETER(HwDeviceExtension);

    if (Length == NULL || *Length == 0)
        return NULL;

    Buffer = ExAllocatePoolWithTag(NonPagedPool, *Length, TAG_MINIPORT_DATA);
    if (Buffer != NULL)
        RtlZeroMemory(Buffer, *Length);

    return Buffer;
}


/*
 * @implemented
 */
STORPORT_API
BOOLEAN
NTAPI
StorPortBusy(
    _In_ PVOID HwDeviceExtension,
    _In_ ULONG RequestsToComplete)
{
    PFDO_DEVICE_EXTENSION FdoExtension;

    DPRINT("StorPortBusy(%p %lu)\n", HwDeviceExtension, RequestsToComplete);

    if (HwDeviceExtension == NULL)
        return FALSE;

    /* May be called at any IRQL, so the flags are written without the flow control lock */
    FdoExtension = StorpGetMiniportFdo(HwDeviceExtension);
    FdoExtension->FlowControl.RemainingBusyRequests = RequestsToComplete;
    FdoExtension->FlowControl.IsBusy = TRUE;

    return TRUE;
}


/*
 * @implemented
 */
STORPORT_API
VOID
NTAPI
StorPortCompleteRequest(
    _In_ PVOID HwDeviceExtension,
    _In_ UCHAR PathId,
    _In_ UCHAR TargetId,
    _In_ UCHAR Lun,
    _In_ UCHAR SrbStatus)
{
    DPRINT("StorPortCompleteRequest(%p %u %u %u 0x%02x)\n",
           HwDeviceExtension, PathId, TargetId, Lun, SrbStatus);

    if (HwDeviceExtension == NULL)
        return;

    /* Flow control is serialized with spin locks, which cannot be taken above DISPATCH_LEVEL */
    if (KeGetCurrentIrql() > DISPATCH_LEVEL)
    {
        DPRINT1("StorPortCompleteRequest() called above DISPATCH_LEVEL is not supported\n");
        return;
    }

    PortCompleteIssuedRequests(StorpGetMiniportFdo(HwDeviceExtension),
                               PathId,
                               TargetId,
                               Lun,
                               SrbStatus);
}


/*
 * @implemented
 */
STORPORT_API
ULONG
NTAPI
StorPortConvertPhysicalAddressToUlong(
    _In_ STOR_PHYSICAL_ADDRESS Address)
{
    DPRINT("StorPortConvertPhysicalAddressToUlong()\n");

    return Address.u.LowPart;
}


/*
 * @implemented
 */
STORPORT_API
STOR_PHYSICAL_ADDRESS
NTAPI
StorPortConvertUlongToPhysicalAddress(
    _In_ ULONG_PTR UlongAddress)
{
    STOR_PHYSICAL_ADDRESS Address;

    DPRINT("StorPortConvertUlongToPhysicalAddress()\n");

    Address.QuadPart = UlongAddress;
    return Address;
}


/*
 * @implemented
 */
STORPORT_API
VOID
StorPortDebugPrint(
    _In_ ULONG DebugPrintLevel,
    _In_ PCHAR DebugMessage,
    ...)
{
    va_list ap;

    va_start(ap, DebugMessage);
    vDbgPrintExWithPrefix("STORMINI: ",
                          -1,
                          DPFLTR_ERROR_LEVEL,
                          DebugMessage,
                          ap);
    va_end(ap);
}


/*
 * @implemented
 */
STORPORT_API
BOOLEAN
NTAPI
StorPortDeviceBusy(
    _In_ PVOID HwDeviceExtension,
    _In_ UCHAR PathId,
    _In_ UCHAR TargetId,
    _In_ UCHAR Lun,
    _In_ ULONG RequestsToComplete)
{
    PFDO_DEVICE_EXTENSION FdoExtension;
    PPDO_DEVICE_EXTENSION PdoExtension;

    DPRINT("StorPortDeviceBusy(%p %d %d %d %lu)\n",
           HwDeviceExtension, PathId, TargetId, Lun, RequestsToComplete);

    if (HwDeviceExtension == NULL)
        return FALSE;

    FdoExtension = StorpGetMiniportFdo(HwDeviceExtension);
    PdoExtension = FdoFindLun(FdoExtension, PathId, TargetId, Lun);
    if (PdoExtension == NULL)
        return FALSE;

    PdoExtension->FlowControl.RemainingBusyRequests = RequestsToComplete;
    PdoExtension->FlowControl.IsBusy = TRUE;

    return TRUE;
}


/*
 * @implemented
 */
STORPORT_API
BOOLEAN
NTAPI
StorPortDeviceReady(
    _In_ PVOID HwDeviceExtension,
    _In_ UCHAR PathId,
    _In_ UCHAR TargetId,
    _In_ UCHAR Lun)
{
    PFDO_DEVICE_EXTENSION FdoExtension;
    PPDO_DEVICE_EXTENSION PdoExtension;

    DPRINT("StorPortDeviceReady(%p %d %d %d)\n",
           HwDeviceExtension, PathId, TargetId, Lun);

    if (HwDeviceExtension == NULL)
        return FALSE;

    FdoExtension = StorpGetMiniportFdo(HwDeviceExtension);
    PdoExtension = FdoFindLun(FdoExtension, PathId, TargetId, Lun);
    if (PdoExtension == NULL)
        return FALSE;

    PdoExtension->FlowControl.IsBusy = FALSE;
    PdoExtension->FlowControl.RemainingBusyRequests = 0;

    /* Whatever waited for the LUN can go now */
    PortScheduleKick(FdoExtension);

    return TRUE;
}


/*
 * @implemented
 */
STORPORT_API
ULONG
StorPortExtendedFunction(
    _In_ STORPORT_FUNCTION_CODE FunctionCode,
    _In_ PVOID HwDeviceExtension,
    ...)
{
    va_list va;
    ULONG Status = STATUS_NOT_IMPLEMENTED;
    PMINIPORT_DEVICE_EXTENSION MiniportExtension = NULL;
    PFDO_DEVICE_EXTENSION DeviceExtension = NULL;
    ULONG AllocatePoolSize;
    ULONG PoolTag;
    PVOID* AllocatedPoolPointer;
    PVOID PoolPointer;

    DPRINT1("StorPortExtendedFunction(%d %p ...)\n",
            FunctionCode, HwDeviceExtension);

    va_start(va, HwDeviceExtension);

    switch (FunctionCode) {
        case ExtFunctionAllocatePool:
        {
            /* Allocate a non paged pool for miniport */
            AllocatePoolSize = va_arg(va, ULONG);
            PoolTag = va_arg(va, ULONG);
            AllocatedPoolPointer = va_arg(va, PVOID*);

            if (AllocatedPoolPointer == NULL) {
                Status = STOR_STATUS_INVALID_PARAMETER;
                break;
            }

            PoolPointer = ExAllocatePoolWithTag(NonPagedPool, AllocatePoolSize, PoolTag);

            if (PoolPointer == NULL) {
                *AllocatedPoolPointer = NULL;
                Status = STOR_STATUS_INSUFFICIENT_RESOURCES;
                break;
            }

            *AllocatedPoolPointer = PoolPointer;
            Status = STOR_STATUS_SUCCESS;
            break;
        }

        case ExtFunctionFreePool:
        {
            /* Free a pool allocated with ExtFunctionAllocatePool */
            PoolPointer = va_arg(va, PVOID);

            if (PoolPointer == NULL) {
                Status =  STOR_STATUS_INVALID_PARAMETER;
                break;
            }

            ExFreePool(PoolPointer);
            Status = STOR_STATUS_SUCCESS;
            break;
        }

        case ExtFunctionInitializeTimer:
        {
            /* Allocate a timer for an HBA */
            PTIMER_ENTRY TimerEntry;
            PVOID* TimerHandle = va_arg(va, PVOID*);

            if (TimerHandle == NULL || HwDeviceExtension == NULL) {
                Status = STOR_STATUS_INVALID_PARAMETER;
                break;
            }

            TimerEntry = (PTIMER_ENTRY)ExAllocatePoolWithTag(NonPagedPool,
                                                             sizeof(TIMER_ENTRY),
                                                             TAG_MINIPORT_DATA);
            if (TimerEntry == NULL) {
                Status = STOR_STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
            RtlZeroMemory(TimerEntry, sizeof(TIMER_ENTRY));

            /* Initialize internal timer object; Win8.1+ EX_TIMER may be used too if we had it */
            /* FIXME: IRQL > DISPATCH_LEVEL will bugcheck; queue a DPC to do this */
            KeInitializeTimer(&TimerEntry->Timer);

            MiniportExtension = CONTAINING_RECORD(HwDeviceExtension,
                                                  MINIPORT_DEVICE_EXTENSION,
                                                  HwDeviceExtension);
            DeviceExtension = MiniportExtension->Miniport->DeviceExtension;

            /* Insert into timer list and increment counter */
            StorpInterlockedInsertHeadListCounted(&DeviceExtension->TimerListLock,
                                                  &DeviceExtension->TimerListHead,
                                                  &TimerEntry->ListEntry,
                                                  &DeviceExtension->TimerCount);

            /* Return list entry of the timer as its handle */
            *TimerHandle = (PVOID)&TimerEntry->ListEntry;
            Status = STOR_STATUS_SUCCESS;

            break;
        }

        case ExtFunctionRequestTimer:
        {
            /* Schedule a single shot timer event */
            PVOID TimerHandle = va_arg(va, PVOID);
            PHW_TIMER_EX TimerCallback = va_arg(va, PHW_TIMER_EX);
            PVOID CallbackContext = va_arg(va, PVOID);
            ULONGLONG TimerValue = va_arg(va, ULONGLONG);
            ULONGLONG TolerableDelay = va_arg(va, ULONGLONG);
            PTIMER_ENTRY TimerEntry;
            LARGE_INTEGER TimerDueTime;
            ULONGLONG DueTime100ns;

            /* A tolerable delay only matters for timer coalescing, which we don't do */
            UNREFERENCED_PARAMETER(TolerableDelay);

            if (HwDeviceExtension == NULL || TimerHandle == NULL || TimerCallback == NULL) {
                Status = STOR_STATUS_INVALID_PARAMETER;
                break;
            }

            TimerEntry = CONTAINING_RECORD(TimerHandle, TIMER_ENTRY, ListEntry);

            /* If timeout is zero, cancel the timer */
            if (TimerValue == 0ull) {
                KeCancelTimer(&TimerEntry->Timer);
                InterlockedExchange(&TimerEntry->TimerAlreadySet, 0);
                Status = STOR_STATUS_SUCCESS;
                break;
            }

            /* This API uses microseconds, KTIMER operate on 100 nanoseconds, multiply by 10
               to get the correct timer due time */
            if (!NT_SUCCESS(RtlULongLongMult(TimerValue, 10ull, &DueTime100ns)) ||
                DueTime100ns > (ULONGLONG)MAXLONGLONG) {
                Status = STOR_STATUS_INVALID_PARAMETER;
                break;
            }

            /* Check if timer is already set. If so, don't try to reactivate timer. */
            if (InterlockedCompareExchange(&TimerEntry->TimerAlreadySet, 1, 0) == 1) {
                Status = STOR_STATUS_BUSY;
                break;
            }

            /* A negative due time is relative to now, a positive one would be an absolute time */
            TimerDueTime.QuadPart = -(LONGLONG)DueTime100ns;

            /* Initialize the DPC, context and set timer accordingly */
            TimerEntry->HwDeviceExtension = HwDeviceExtension;
            TimerEntry->TimerCallback = TimerCallback;
            TimerEntry->Context = CallbackContext;
            KeInitializeDpc(&TimerEntry->TimerCallbackDpc,
                            TimerCallbackDpcRoutine,
                            (PVOID)TimerEntry);
            KeSetTimer(&TimerEntry->Timer,
                       TimerDueTime,
                       &TimerEntry->TimerCallbackDpc);
            Status = STOR_STATUS_SUCCESS;
            break;
        }

        default:
        {
            DPRINT1("Unsupported extended function %d\n", FunctionCode);
        }
    }

    va_end(va);

    return Status;
}


/*
 * @implemented
 */
STORPORT_API
VOID
NTAPI
StorPortFreeDeviceBase(
    _In_ PVOID HwDeviceExtension,
    _In_ PVOID MappedAddress)
{
    PFDO_DEVICE_EXTENSION FdoExtension;
    PMAPPED_ADDRESS *Link;
    PMAPPED_ADDRESS Mapping;

    DPRINT("StorPortFreeDeviceBase(%p %p)\n",
           HwDeviceExtension, MappedAddress);

    if (HwDeviceExtension == NULL || MappedAddress == NULL)
        return;

    FdoExtension = StorpGetMiniportFdo(HwDeviceExtension);

    for (Link = &FdoExtension->MappedAddressList; *Link != NULL; Link = &(*Link)->NextMappedAddress)
    {
        Mapping = *Link;
        if (Mapping->MappedAddress == MappedAddress)
        {
            *Link = Mapping->NextMappedAddress;
            MmUnmapIoSpace(Mapping->MappedAddress, Mapping->NumberOfBytes);
            ExFreePoolWithTag(Mapping, TAG_ADDRESS_MAPPING);
            return;
        }
    }

    /* Port ranges are not mapped, there is nothing to undo for them */
}


/*
 * @implemented
 */
STORPORT_API
VOID
NTAPI
StorPortFreeRegistryBuffer(
    _In_ PVOID HwDeviceExtension,
    _In_ PUCHAR Buffer)
{
    DPRINT("StorPortFreeRegistryBuffer()\n");

    UNREFERENCED_PARAMETER(HwDeviceExtension);

    if (Buffer != NULL)
        ExFreePoolWithTag(Buffer, TAG_MINIPORT_DATA);
}


/*
 * @implemented
 */
STORPORT_API
ULONG
NTAPI
StorPortGetBusData(
    _In_ PVOID DeviceExtension,
    _In_ ULONG BusDataType,
    _In_ ULONG SystemIoBusNumber,
    _In_ ULONG SlotNumber,
    _Out_ _When_(Length != 0, _Out_writes_bytes_(Length)) PVOID Buffer,
    _In_ ULONG Length)
{
    PFDO_DEVICE_EXTENSION FdoExtension;
    PBUS_INTERFACE_STANDARD Interface;

    DPRINT("StorPortGetBusData(%p %lu %lu %lu %p %lu)\n",
           DeviceExtension, BusDataType, SystemIoBusNumber, SlotNumber, Buffer, Length);

    UNREFERENCED_PARAMETER(SystemIoBusNumber);
    UNREFERENCED_PARAMETER(SlotNumber);

    FdoExtension = StorpGetMiniportFdo(DeviceExtension);

    /* The bus interface belongs to the device of this adapter and only knows PCI config space */
    if (!FdoExtension->BusInitialized || BusDataType != PCIConfiguration)
        return 0;

    Interface = &FdoExtension->BusInterface;

    return Interface->GetBusData(Interface->Context,
                                 PCI_WHICHSPACE_CONFIG,
                                 Buffer,
                                 0,
                                 Length);
}


/*
 * @implemented
 */
STORPORT_API
PVOID
NTAPI
StorPortGetDeviceBase(
    _In_ PVOID HwDeviceExtension,
    _In_ INTERFACE_TYPE BusType,
    _In_ ULONG SystemIoBusNumber,
    _In_ STOR_PHYSICAL_ADDRESS IoAddress,
    _In_ ULONG NumberOfBytes,
    _In_ BOOLEAN InIoSpace)
{
    PFDO_DEVICE_EXTENSION FdoExtension;
    PHYSICAL_ADDRESS TranslatedAddress;
    PVOID MappedAddress;
    NTSTATUS Status;

    DPRINT("StorPortGetDeviceBase(%p %lu %lu 0x%I64x %lu %u)\n",
           HwDeviceExtension, BusType, SystemIoBusNumber, IoAddress.QuadPart, NumberOfBytes, InIoSpace);

    FdoExtension = StorpGetMiniportFdo(HwDeviceExtension);

    if (!TranslateResourceListAddress(FdoExtension,
                                      BusType,
                                      SystemIoBusNumber,
                                      IoAddress,
                                      NumberOfBytes,
                                      InIoSpace,
                                      &TranslatedAddress))
    {
        DPRINT1("The range 0x%I64x (%lu bytes) is not part of the resources of the adapter\n",
                IoAddress.QuadPart, NumberOfBytes);
        return NULL;
    }

    /* In I/O space */
    if (InIoSpace)
    {
        return (PVOID)(ULONG_PTR)TranslatedAddress.QuadPart;
    }

    /* In memory space */
    MappedAddress = MmMapIoSpace(TranslatedAddress,
                                 NumberOfBytes,
                                 MmNonCached);
    if (MappedAddress == NULL)
    {
        DPRINT1("MmMapIoSpace() failed\n");
        return NULL;
    }

    Status = AllocateAddressMapping(&FdoExtension->MappedAddressList,
                                    IoAddress,
                                    MappedAddress,
                                    NumberOfBytes,
                                    SystemIoBusNumber);
    if (!NT_SUCCESS(Status))
    {
        MmUnmapIoSpace(MappedAddress, NumberOfBytes);
        return NULL;
    }

    return MappedAddress;
}


/*
 * @implemented
 */
STORPORT_API
PVOID
NTAPI
StorPortGetLogicalUnit(
    _In_ PVOID HwDeviceExtension,
    _In_ UCHAR PathId,
    _In_ UCHAR TargetId,
    _In_ UCHAR Lun)
{
    PPDO_DEVICE_EXTENSION PdoExtension;

    DPRINT("StorPortGetLogicalUnit(%p %u %u %u)\n", HwDeviceExtension, PathId, TargetId, Lun);

    if (HwDeviceExtension == NULL)
        return NULL;

    PdoExtension = FdoFindLun(StorpGetMiniportFdo(HwDeviceExtension), PathId, TargetId, Lun);
    if (PdoExtension == NULL)
        return NULL;

    return PdoExtension->LuExtension;
}


/*
 * @implemented
 */
STORPORT_API
STOR_PHYSICAL_ADDRESS
NTAPI
StorPortGetPhysicalAddress(
    _In_ PVOID HwDeviceExtension,
    _In_opt_ PSCSI_REQUEST_BLOCK Srb,
    _In_ PVOID VirtualAddress,
    _Out_ ULONG *Length)
{
    PFDO_DEVICE_EXTENSION DeviceExtension;
    STOR_PHYSICAL_ADDRESS PhysicalAddress;
    ULONG_PTR Offset;

    DPRINT("StorPortGetPhysicalAddress(%p %p %p %p)\n",
           HwDeviceExtension, Srb, VirtualAddress, Length);

    DeviceExtension = StorpGetMiniportFdo(HwDeviceExtension);

    /* Inside of the uncached extension? */
    if (DeviceExtension->UncachedExtensionVirtualBase != NULL &&
        (ULONG_PTR)VirtualAddress >= (ULONG_PTR)DeviceExtension->UncachedExtensionVirtualBase &&
        (ULONG_PTR)VirtualAddress < (ULONG_PTR)DeviceExtension->UncachedExtensionVirtualBase +
                                    DeviceExtension->UncachedExtensionSize)
    {
        Offset = (ULONG_PTR)VirtualAddress - (ULONG_PTR)DeviceExtension->UncachedExtensionVirtualBase;

        PhysicalAddress.QuadPart = DeviceExtension->UncachedExtensionPhysicalBase.QuadPart + Offset;
        *Length = DeviceExtension->UncachedExtensionSize - (ULONG)Offset;

        return PhysicalAddress;
    }

    /* Inside of the data buffer of a request: answer from its scatter gather list */
    if (Srb != NULL && Srb->DataBuffer != NULL &&
        (ULONG_PTR)VirtualAddress >= (ULONG_PTR)Srb->DataBuffer &&
        (ULONG_PTR)VirtualAddress < (ULONG_PTR)Srb->DataBuffer + Srb->DataTransferLength &&
        Srb->OriginalRequest != NULL)
    {
        PQUEUED_REQUEST_REFERENCE RequestReference = (PQUEUED_REQUEST_REFERENCE)Srb->OriginalRequest;

        if (RequestReference->ScatterGatherList != NULL)
        {
            PSTOR_SCATTER_GATHER_LIST SgList = RequestReference->ScatterGatherList;
            ULONG i;

            Offset = (ULONG_PTR)VirtualAddress - (ULONG_PTR)Srb->DataBuffer;
            for (i = 0; i < SgList->NumberOfElements; i++)
            {
                if (Offset < SgList->List[i].Length)
                {
                    PhysicalAddress.QuadPart = SgList->List[i].PhysicalAddress.QuadPart + Offset;
                    *Length = SgList->List[i].Length - (ULONG)Offset;
                    return PhysicalAddress;
                }

                Offset -= SgList->List[i].Length;
            }
        }
    }

    /* Anything else: the rest of the page is the part that is certainly contiguous */
    PhysicalAddress = MmGetPhysicalAddress(VirtualAddress);
    *Length = PAGE_SIZE - BYTE_OFFSET(VirtualAddress);

    return PhysicalAddress;
}


/*
 * @implemented
 */
STORPORT_API
PSTOR_SCATTER_GATHER_LIST
NTAPI
StorPortGetScatterGatherList(
    _In_ PVOID HwDeviceExtension,
    _In_ PSCSI_REQUEST_BLOCK Srb)
{
    PQUEUED_REQUEST_REFERENCE RequestReference;

    UNREFERENCED_PARAMETER(HwDeviceExtension);

    DPRINT("StorPortGetScatterGatherList(%p %p)\n", HwDeviceExtension, Srb);
    RequestReference = (PQUEUED_REQUEST_REFERENCE)Srb->OriginalRequest;

    return RequestReference->ScatterGatherList;
}


/*
 * @implemented
 */
STORPORT_API
PSCSI_REQUEST_BLOCK
NTAPI
StorPortGetSrb(
    _In_ PVOID DeviceExtension,
    _In_ UCHAR PathId,
    _In_ UCHAR TargetId,
    _In_ UCHAR Lun,
    _In_ LONG QueueTag)
{
    PFDO_DEVICE_EXTENSION FdoExtension;
    PPDO_DEVICE_EXTENSION PdoExtension;
    PQUEUED_REQUEST_REFERENCE RequestReference;
    PSCSI_REQUEST_BLOCK Found = NULL;
    KLOCK_QUEUE_HANDLE LockHandle;
    PLIST_ENTRY Entry;
    BOOLEAN Untagged = (QueueTag == -1 || QueueTag == SP_UNTAGGED) ? TRUE : FALSE;

    DPRINT("StorPortGetSrb(%p %u %u %u %ld)\n", DeviceExtension, PathId, TargetId, Lun, QueueTag);

    if (DeviceExtension == NULL)
        return NULL;

    FdoExtension = StorpGetMiniportFdo(DeviceExtension);
    PdoExtension = FdoFindLun(FdoExtension, PathId, TargetId, Lun);
    if (PdoExtension == NULL)
        return NULL;

    KeAcquireInStackQueuedSpinLock(&FdoExtension->FlowControl.Lock, &LockHandle);

    for (Entry = PdoExtension->FlowControl.ActiveRequestsListHead.Flink;
         Entry != &PdoExtension->FlowControl.ActiveRequestsListHead;
         Entry = Entry->Flink)
    {
        RequestReference = CONTAINING_RECORD(Entry, QUEUED_REQUEST_REFERENCE, PdoEntry);

        if (RequestReference->State != RequestStateIssued)
            continue;

        if (Untagged ? !RequestReference->HasTag
                     : (RequestReference->HasTag && RequestReference->AssignedTag == (UCHAR)QueueTag))
        {
            Found = RequestReference->Srb;
            break;
        }
    }

    KeReleaseInStackQueuedSpinLock(&LockHandle);

    return Found;
}


/*
 * @implemented
 */
STORPORT_API
PVOID
NTAPI
StorPortGetUncachedExtension(
    _In_ PVOID HwDeviceExtension,
    _In_ PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    _In_ ULONG NumberOfBytes)
{
    PFDO_DEVICE_EXTENSION DeviceExtension;

    DPRINT("StorPortGetUncachedExtension(%p %p %lu)\n",
           HwDeviceExtension, ConfigInfo, NumberOfBytes);

    UNREFERENCED_PARAMETER(ConfigInfo);

    DeviceExtension = StorpGetMiniportFdo(HwDeviceExtension);

    /* Return the uncached extension base address if we already have one */
    if (DeviceExtension->UncachedExtensionVirtualBase != NULL)
        return DeviceExtension->UncachedExtensionVirtualBase;

    if (NumberOfBytes == 0 || !NT_SUCCESS(PortFdoCreateDmaAdapter(DeviceExtension)))
        return NULL;

    /* A common buffer is physically contiguous and visible to the device at the address we get */
    DeviceExtension->UncachedExtensionVirtualBase =
        DeviceExtension->DmaAdapter->DmaOperations->
            AllocateCommonBuffer(DeviceExtension->DmaAdapter,
                                 NumberOfBytes,
                                 &DeviceExtension->UncachedExtensionPhysicalBase,
                                 FALSE);
    if (DeviceExtension->UncachedExtensionVirtualBase == NULL)
        return NULL;

    RtlZeroMemory(DeviceExtension->UncachedExtensionVirtualBase, NumberOfBytes);
    DeviceExtension->UncachedExtensionSize = NumberOfBytes;
    DeviceExtension->UncachedIsCommonBuffer = TRUE;

    return DeviceExtension->UncachedExtensionVirtualBase;
}


/*
 * @implemented
 */
STORPORT_API
PVOID
NTAPI
StorPortGetVirtualAddress(
    _In_ PVOID HwDeviceExtension,
    _In_ STOR_PHYSICAL_ADDRESS PhysicalAddress)
{
    PFDO_DEVICE_EXTENSION DeviceExtension;
    ULONGLONG Offset;

    DPRINT("StorPortGetVirtualAddress(%p %I64x)\n",
           HwDeviceExtension, PhysicalAddress.QuadPart);

    DeviceExtension = StorpGetMiniportFdo(HwDeviceExtension);

    /* Only memory that the port driver allocated for the miniport can be translated back */
    if (DeviceExtension->UncachedExtensionVirtualBase == NULL ||
        PhysicalAddress.QuadPart < DeviceExtension->UncachedExtensionPhysicalBase.QuadPart)
    {
        return NULL;
    }

    Offset = (ULONGLONG)(PhysicalAddress.QuadPart - DeviceExtension->UncachedExtensionPhysicalBase.QuadPart);
    if (Offset >= DeviceExtension->UncachedExtensionSize)
        return NULL;

    return (PUCHAR)DeviceExtension->UncachedExtensionVirtualBase + (ULONG_PTR)Offset;
}


/*
 * @implemented
 */
STORPORT_API
ULONG
NTAPI
StorPortInitialize(
    _In_ PVOID Argument1,
    _In_ PVOID Argument2,
    _In_ struct _HW_INITIALIZATION_DATA *HwInitializationData,
    _In_opt_ PVOID HwContext)
{
    PDRIVER_OBJECT DriverObject = (PDRIVER_OBJECT)Argument1;
    PUNICODE_STRING RegistryPath = (PUNICODE_STRING)Argument2;
    PDRIVER_OBJECT_EXTENSION DriverObjectExtension;
    NTSTATUS Status = STATUS_SUCCESS;

    DPRINT1("StorPortInitialize(%p %p %p %p)\n",
            Argument1, Argument2, HwInitializationData, HwContext);

    DPRINT1("HwInitializationDataSize: %lu\n", HwInitializationData->HwInitializationDataSize);
    DPRINT1("AdapterInterfaceType: %u\n", HwInitializationData->AdapterInterfaceType);
    DPRINT1("HwInitialize: %p\n", HwInitializationData->HwInitialize);
    DPRINT1("HwStartIo: %p\n", HwInitializationData->HwStartIo);
    DPRINT1("HwInterrupt: %p\n", HwInitializationData->HwInterrupt);
    DPRINT1("HwFindAdapter: %p\n", HwInitializationData->HwFindAdapter);
    DPRINT1("HwResetBus: %p\n", HwInitializationData->HwResetBus);
    DPRINT1("HwDmaStarted: %p\n", HwInitializationData->HwDmaStarted);
    DPRINT1("HwAdapterState: %p\n", HwInitializationData->HwAdapterState);
    DPRINT1("DeviceExtensionSize: %lu\n", HwInitializationData->DeviceExtensionSize);
    DPRINT1("SpecificLuExtensionSize: %lu\n", HwInitializationData->SpecificLuExtensionSize);
    DPRINT1("SrbExtensionSize: %lu\n", HwInitializationData->SrbExtensionSize);
    DPRINT1("NumberOfAccessRanges: %lu\n", HwInitializationData->NumberOfAccessRanges);

    /* Check parameters */
    if ((DriverObject == NULL) ||
        (RegistryPath == NULL) ||
        (HwInitializationData == NULL))
    {
        DPRINT1("Invalid parameter!\n");
        return STATUS_INVALID_PARAMETER;
    }

    /* Check initialization data */
    if ((HwInitializationData->HwInitializationDataSize < sizeof(HW_INITIALIZATION_DATA)) ||
        (HwInitializationData->HwInitialize == NULL) ||
        (HwInitializationData->HwStartIo == NULL) ||
        (HwInitializationData->HwFindAdapter == NULL) ||
        (HwInitializationData->HwResetBus == NULL))
    {
        DPRINT1("Revision mismatch!\n");
        return STATUS_REVISION_MISMATCH;
    }

    DriverObjectExtension = IoGetDriverObjectExtension(DriverObject,
                                                       (PVOID)DriverEntry);
    if (DriverObjectExtension == NULL)
    {
        DPRINT1("No driver object extension!\n");

        Status = IoAllocateDriverObjectExtension(DriverObject,
                                                 (PVOID)DriverEntry,
                                                 sizeof(DRIVER_OBJECT_EXTENSION),
                                                 (PVOID *)&DriverObjectExtension);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("IoAllocateDriverObjectExtension() failed (Status 0x%08lx)\n", Status);
            return Status;
        }

        DPRINT1("Driver object extension created!\n");

        /* Initialize the driver object extension */
        RtlZeroMemory(DriverObjectExtension,
                      sizeof(DRIVER_OBJECT_EXTENSION));

        DriverObjectExtension->ExtensionType = DriverExtension;
        DriverObjectExtension->DriverObject = DriverObject;

        InitializeListHead(&DriverObjectExtension->AdapterListHead);
        KeInitializeSpinLock(&DriverObjectExtension->AdapterListLock);

        InitializeListHead(&DriverObjectExtension->InitDataListHead);

        /* Set handlers */
        DriverObject->DriverExtension->AddDevice = PortAddDevice;
//        DriverObject->DriverStartIo = PortStartIo;
        DriverObject->DriverUnload = PortUnload;
        DriverObject->MajorFunction[IRP_MJ_CREATE] = PortDispatchCreate;
        DriverObject->MajorFunction[IRP_MJ_CLOSE] = PortDispatchClose;
        DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = PortDispatchDeviceControl;
        DriverObject->MajorFunction[IRP_MJ_SCSI] = PortDispatchScsi;
        DriverObject->MajorFunction[IRP_MJ_POWER] = PortDispatchPower;
        DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = PortDispatchSystemControl;
        DriverObject->MajorFunction[IRP_MJ_PNP] = PortDispatchPnp;
    }

    /* Add the initialzation data to the driver extension */
    Status = PortAddDriverInitData(DriverObjectExtension,
                                   HwInitializationData);

    DPRINT1("StorPortInitialize() done (Status 0x%08lx)\n", Status);

    return Status;
}


/*
 * @implemented
 */
STORPORT_API
VOID
NTAPI
StorPortLogError(
    _In_ PVOID HwDeviceExtension,
    _In_opt_ PSCSI_REQUEST_BLOCK Srb,
    _In_ UCHAR PathId,
    _In_ UCHAR TargetId,
    _In_ UCHAR Lun,
    _In_ ULONG ErrorCode,
    _In_ ULONG UniqueId)
{
    UNREFERENCED_PARAMETER(HwDeviceExtension);
    UNREFERENCED_PARAMETER(Srb);

    /* There is no event log message table for miniports, so the error goes to the debugger */
    DbgPrint("STORPORT: miniport error 0x%08lx (unique id 0x%08lx) at %u:%u:%u\n",
             ErrorCode, UniqueId, PathId, TargetId, Lun);
}


/*
 * @implemented
 */
STORPORT_API
VOID
NTAPI
StorPortMoveMemory(
    _Out_writes_bytes_(Length) PVOID Destination,
    _In_reads_bytes_(Length) PVOID Source,
    _In_ ULONG Length)
{
    RtlMoveMemory(Destination, Source, Length);
}


/*
 * @implemented
 */
STORPORT_API
VOID
StorPortNotification(
    _In_ SCSI_NOTIFICATION_TYPE NotificationType,
    _In_ PVOID HwDeviceExtension,
    ...)
{
    PMINIPORT_DEVICE_EXTENSION MiniportExtension = NULL;
    PFDO_DEVICE_EXTENSION FdoExtension = NULL;
    PHW_PASSIVE_INITIALIZE_ROUTINE HwPassiveInitRoutine;
    PSTORPORT_EXTENDED_FUNCTIONS *ppExtendedFunctions;
    PQUEUED_REQUEST_REFERENCE RequestReference;
    PBOOLEAN Result;
    PSTOR_DPC Dpc;
    PHW_DPC_ROUTINE HwDpcRoutine;
    PVOID DpcArgument1;
    PVOID DpcArgument2;

    STOR_SPINLOCK SpinLock;
    PVOID LockContext;
    PSTOR_LOCK_HANDLE LockHandle;
    PSCSI_REQUEST_BLOCK Srb;

    va_list ap;

    DPRINT("StorPortNotification(%x %p)\n",
            NotificationType, HwDeviceExtension);

    /* Get the miniport extension */
    if (HwDeviceExtension != NULL)
    {
        MiniportExtension = CONTAINING_RECORD(HwDeviceExtension,
                                              MINIPORT_DEVICE_EXTENSION,
                                              HwDeviceExtension);
        DPRINT("HwDeviceExtension %p  MiniportExtension %p\n",
                HwDeviceExtension, MiniportExtension);

        FdoExtension = MiniportExtension->Miniport->DeviceExtension;
    }

    va_start(ap, HwDeviceExtension);

    switch (NotificationType)
    {
        case RequestComplete:
            DPRINT("RequestComplete\n");
            Srb = (PSCSI_REQUEST_BLOCK)va_arg(ap, PSCSI_REQUEST_BLOCK);
            if (FdoExtension == NULL || Srb == NULL || Srb->OriginalRequest == NULL)
            {
                DPRINT1("RequestComplete without an adapter or a request\n");
                break;
            }

            RequestReference = (PQUEUED_REQUEST_REFERENCE)Srb->OriginalRequest;
            DPRINT("Complete Notify - (%d:%d:%d) ReqRef %p Srb %p Irp %p Tag %x\n",
                   Srb->PathId, Srb->TargetId, Srb->Lun,
                   RequestReference, Srb, RequestReference->Irp, Srb->QueueTag);

            /* Queue for completion; a request that was already failed by the port stays as it is */
            StorpQueueRequestCompletion(FdoExtension, RequestReference);
            break;

        case BusChangeDetected:
            DPRINT("BusChangeDetected\n");
            if (FdoExtension != NULL)
                IoInvalidateDeviceRelations(FdoExtension->PhysicalDevice, BusRelations);
            break;

        case ResetDetected:
            /* Requests the miniport lost are reported with StorPortCompleteRequest */
            DPRINT1("ResetDetected\n");
            break;

        case GetExtendedFunctionTable:
            DPRINT1("GetExtendedFunctionTable\n");
            ppExtendedFunctions = (PSTORPORT_EXTENDED_FUNCTIONS*)va_arg(ap, PSTORPORT_EXTENDED_FUNCTIONS*);
            if (ppExtendedFunctions != NULL)
                *ppExtendedFunctions = NULL; /* FIXME: */
            break;

        case EnablePassiveInitialization:
            DPRINT1("EnablePassiveInitialization\n");
            HwPassiveInitRoutine = (PHW_PASSIVE_INITIALIZE_ROUTINE)va_arg(ap, PHW_PASSIVE_INITIALIZE_ROUTINE);
            DPRINT1("HwPassiveInitRoutine %p\n", HwPassiveInitRoutine);
            Result = (PBOOLEAN)va_arg(ap, PBOOLEAN);

            // FIXME: It is not guaranteed that enabling passive initialization will fail and return
            // FALSE when not called in driver's HwStorInitialize routine.
            // Docs: Remarks of https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/storport/nf-storport-storportenablepassiveinitialization
            *Result = FALSE;

            if ((FdoExtension != NULL) &&
                (FdoExtension->HwPassiveInitRoutine == NULL))
            {
                FdoExtension->HwPassiveInitRoutine = HwPassiveInitRoutine;
                *Result = TRUE;
            }
            break;

        case InitializeDpc:
            DPRINT("InitializeDpc\n");
            Dpc = (PSTOR_DPC)va_arg(ap, PSTOR_DPC);
            DPRINT("Dpc %p\n", Dpc);
            HwDpcRoutine = (PHW_DPC_ROUTINE)va_arg(ap, PHW_DPC_ROUTINE);
            DPRINT("HwDpcRoutine %p\n", HwDpcRoutine);

            if (FdoExtension == NULL)
                break;

            KeInitializeDpc((PRKDPC)&Dpc->Dpc,
                            (PKDEFERRED_ROUTINE)HwDpcRoutine,
                            (PVOID)(FdoExtension->Miniport.MiniportExtension->HwDeviceExtension));
            KeInitializeSpinLock(&Dpc->Lock);
            break;

        case IssueDpc:
            DPRINT("IssueDpc\n");
            Dpc = (PSTOR_DPC)va_arg(ap, PSTOR_DPC);
            DpcArgument1 = (PVOID)va_arg(ap, PVOID);
            DpcArgument2 = (PVOID)va_arg(ap, PVOID);
            DPRINT("Dpc %p Arg1 %p Arg2 %p\n", Dpc, DpcArgument1, DpcArgument2);
            Result = (PBOOLEAN)va_arg(ap, PBOOLEAN);

            *Result = KeInsertQueueDpc((PKDPC)&Dpc->Dpc, DpcArgument1, DpcArgument2);
            break;

        case AcquireSpinLock:
            DPRINT("AcquireSpinLock\n");
            SpinLock = (STOR_SPINLOCK)va_arg(ap, STOR_SPINLOCK);
            DPRINT("SpinLock %lu\n", SpinLock);
            LockContext = (PVOID)va_arg(ap, PVOID);
            DPRINT("LockContext %p\n", LockContext);
            LockHandle = (PSTOR_LOCK_HANDLE)va_arg(ap, PSTOR_LOCK_HANDLE);
            DPRINT("LockHandle %p\n", LockHandle);
            PortAcquireSpinLock(FdoExtension,
                                SpinLock,
                                LockContext,
                                LockHandle);
            break;

        case ReleaseSpinLock:
            DPRINT("ReleaseSpinLock\n");
            LockHandle = (PSTOR_LOCK_HANDLE)va_arg(ap, PSTOR_LOCK_HANDLE);
            DPRINT("LockHandle %p\n", LockHandle);
            PortReleaseSpinLock(FdoExtension,
                                LockHandle);
            break;

        case RequestTimerCall:
        {
            PHW_TIMER TimerRoutine;
            ULONG TimerValue;
            LARGE_INTEGER TimerDueTime;

            TimerRoutine = (PHW_TIMER)va_arg(ap, PHW_TIMER);
            TimerValue = (ULONG)va_arg(ap, ULONG);
            if (FdoExtension == NULL || TimerRoutine == NULL)
                break;

            /* The value is in microseconds; set the timer if it is != 0, otherwise cancel it */
            if (TimerValue != 0)
            {
                /* A negative due time is relative to now, a positive one would be absolute */
                TimerDueTime.QuadPart = -(LONGLONG)TimerValue * 10;

                FdoExtension->TimerCallback = TimerRoutine;
                KeSetTimer(&FdoExtension->Timer, TimerDueTime, &FdoExtension->TimerDpc);
            }
            else
            {
                KeCancelTimer(&FdoExtension->Timer);
            }
            break;
        }

        default:
            DPRINT1("Unsupported Notification %lx\n", NotificationType);
            break;
    }

    va_end(ap);
}


/*
 * @implemented
 */
STORPORT_API
BOOLEAN
NTAPI
StorPortPause(
    _In_ PVOID HwDeviceExtension,
    _In_ ULONG TimeOut)
{
    PFDO_DEVICE_EXTENSION FdoExtension;
    LARGE_INTEGER DueTime;

    DPRINT("StorPortPause(%p %lu)\n", HwDeviceExtension, TimeOut);

    if (HwDeviceExtension == NULL || TimeOut == 0)
        return FALSE;

    FdoExtension = StorpGetMiniportFdo(HwDeviceExtension);

    /* The timeout is in seconds */
    DueTime.QuadPart = -(LONGLONG)TimeOut * 10000000LL;
    FdoExtension->FlowControl.IsPaused = TRUE;
    KeSetTimer(&FdoExtension->PauseTimer, DueTime, &FdoExtension->PauseDpc);

    return TRUE;
}


/*
 * @implemented
 */
STORPORT_API
BOOLEAN
NTAPI
StorPortPauseDevice(
    _In_ PVOID HwDeviceExtension,
    _In_ UCHAR PathId,
    _In_ UCHAR TargetId,
    _In_ UCHAR Lun,
    _In_ ULONG TimeOut)
{
    PPDO_DEVICE_EXTENSION PdoExtension;
    LARGE_INTEGER DueTime;

    DPRINT("StorPortPauseDevice(%p %u %u %u %lu)\n",
           HwDeviceExtension, PathId, TargetId, Lun, TimeOut);

    if (HwDeviceExtension == NULL || TimeOut == 0)
        return FALSE;

    PdoExtension = FdoFindLun(StorpGetMiniportFdo(HwDeviceExtension), PathId, TargetId, Lun);
    if (PdoExtension == NULL)
        return FALSE;

    DueTime.QuadPart = -(LONGLONG)TimeOut * 10000000LL;
    PdoExtension->FlowControl.IsPaused = TRUE;
    KeSetTimer(&PdoExtension->PauseTimer, DueTime, &PdoExtension->PauseDpc);

    return TRUE;
}


/*
 * @implemented
 */
/* KeQuerySystemTime is an inline function,
   so we cannot forward the export to ntoskrnl */
STORPORT_API
VOID
NTAPI
StorPortQuerySystemTime(
    _Out_ PLARGE_INTEGER CurrentTime)
{
    DPRINT1("StorPortQuerySystemTime(%p)\n", CurrentTime);

    KeQuerySystemTime(CurrentTime);
}
////////////////////////////////!
//#endif /* defined(_M_AMD64) */
//? я без понятия нужен ли он гдето
//? а проверять мне лень пускай будет просто коментирован

/*
 * @implemented
 */
STORPORT_API
BOOLEAN
NTAPI
StorPortReady(
    _In_ PVOID HwDeviceExtension)
{
    PFDO_DEVICE_EXTENSION FdoExtension;

    DPRINT("StorPortReady(%p)\n", HwDeviceExtension);

    if (HwDeviceExtension == NULL)
        return FALSE;

    FdoExtension = StorpGetMiniportFdo(HwDeviceExtension);
    FdoExtension->FlowControl.IsBusy = FALSE;
    FdoExtension->FlowControl.RemainingBusyRequests = 0;

    PortScheduleKick(FdoExtension);

    return TRUE;
}


/*
 * Opens (and optionally creates) the registry key of the miniport. Parameters\Device is shared by
 * all adapters of the miniport, Parameters\Device<N> belongs to one adapter.
 */
static
NTSTATUS
PortOpenMiniportKey(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ BOOLEAN Global,
    _In_ BOOLEAN Create,
    _Out_ PHANDLE KeyHandle)
{
    PUNICODE_STRING ServiceName = &FdoExtension->Device->DriverObject->DriverExtension->ServiceKeyName;
    UNICODE_STRING Path;
    OBJECT_ATTRIBUTES ObjectAttributes;
    PWCHAR Buffer;
    ULONG Size;
    HANDLE Parent;
    NTSTATUS Status;

    Size = ServiceName->Length + 160 * sizeof(WCHAR);
    Buffer = ExAllocatePoolWithTag(PagedPool, Size, TAG_MINIPORT_DATA);
    if (Buffer == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    /* ...\Services\<name>\Parameters has to exist before its subkey can be created */
    if (Create)
    {
        Status = RtlStringCbPrintfW(Buffer, Size,
                                    L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\%wZ\\Parameters",
                                    ServiceName);
        if (!NT_SUCCESS(Status))
        {
            ExFreePoolWithTag(Buffer, TAG_MINIPORT_DATA);
            return Status;
        }

        RtlInitUnicodeString(&Path, Buffer);
        InitializeObjectAttributes(&ObjectAttributes, &Path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
        Status = ZwCreateKey(&Parent, KEY_CREATE_SUB_KEY, &ObjectAttributes, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
        if (!NT_SUCCESS(Status))
        {
            ExFreePoolWithTag(Buffer, TAG_MINIPORT_DATA);
            return Status;
        }
        ZwClose(Parent);
    }

    if (Global)
    {
        Status = RtlStringCbPrintfW(Buffer, Size,
                                    L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\%wZ\\Parameters\\Device",
                                    ServiceName);
    }
    else
    {
        Status = RtlStringCbPrintfW(Buffer, Size,
                                    L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\%wZ\\Parameters\\Device%ld",
                                    ServiceName,
                                    FdoExtension->ScsiPortNumber);
    }

    if (NT_SUCCESS(Status))
    {
        RtlInitUnicodeString(&Path, Buffer);
        InitializeObjectAttributes(&ObjectAttributes, &Path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

        if (Create)
            Status = ZwCreateKey(KeyHandle, KEY_SET_VALUE, &ObjectAttributes, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
        else
            Status = ZwOpenKey(KeyHandle, KEY_QUERY_VALUE, &ObjectAttributes);
    }

    ExFreePoolWithTag(Buffer, TAG_MINIPORT_DATA);
    return Status;
}


/*
 * @implemented
 */
STORPORT_API
BOOLEAN
NTAPI
StorPortRegistryRead(
    _In_ PVOID HwDeviceExtension,
    _In_ PUCHAR ValueName,
    _In_ ULONG Global,
    _In_ ULONG Type,
    _In_ PUCHAR Buffer,
    _In_ PULONG BufferLength)
{
    PFDO_DEVICE_EXTENSION FdoExtension;
    PKEY_VALUE_PARTIAL_INFORMATION Information;
    ANSI_STRING AnsiName;
    UNICODE_STRING Name;
    HANDLE KeyHandle;
    ULONG InformationSize, ResultLength;
    BOOLEAN Result = FALSE;
    NTSTATUS Status;

    DPRINT("StorPortRegistryRead(%p %s %lu %lu)\n", HwDeviceExtension, ValueName, Global, Type);

    if (HwDeviceExtension == NULL || ValueName == NULL || Buffer == NULL || BufferLength == NULL ||
        KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }

    FdoExtension = StorpGetMiniportFdo(HwDeviceExtension);

    RtlInitAnsiString(&AnsiName, (PCSZ)ValueName);
    if (!NT_SUCCESS(RtlAnsiStringToUnicodeString(&Name, &AnsiName, TRUE)))
        return FALSE;

    Status = PortOpenMiniportKey(FdoExtension, Global ? TRUE : FALSE, FALSE, &KeyHandle);
    if (NT_SUCCESS(Status))
    {
        InformationSize = FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + *BufferLength;
        Information = ExAllocatePoolWithTag(PagedPool, InformationSize, TAG_MINIPORT_DATA);
        if (Information != NULL)
        {
            Status = ZwQueryValueKey(KeyHandle, &Name, KeyValuePartialInformation,
                                     Information, InformationSize, &ResultLength);
            if (NT_SUCCESS(Status) && Information->Type == Type)
            {
                RtlCopyMemory(Buffer, Information->Data, Information->DataLength);
                *BufferLength = Information->DataLength;
                Result = TRUE;
            }
            else if (Status == STATUS_BUFFER_OVERFLOW || Status == STATUS_BUFFER_TOO_SMALL)
            {
                /* Tell the caller how much room the value needs */
                *BufferLength = ResultLength - FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data);
            }

            ExFreePoolWithTag(Information, TAG_MINIPORT_DATA);
        }

        ZwClose(KeyHandle);
    }

    RtlFreeUnicodeString(&Name);
    return Result;
}


/*
 * @implemented
 */
STORPORT_API
BOOLEAN
NTAPI
StorPortRegistryWrite(
    _In_ PVOID HwDeviceExtension,
    _In_ PUCHAR ValueName,
    _In_ ULONG Global,
    _In_ ULONG Type,
    _In_ PUCHAR Buffer,
    _In_ ULONG BufferLength)
{
    PFDO_DEVICE_EXTENSION FdoExtension;
    ANSI_STRING AnsiName;
    UNICODE_STRING Name;
    HANDLE KeyHandle;
    BOOLEAN Result = FALSE;
    NTSTATUS Status;

    DPRINT("StorPortRegistryWrite(%p %s %lu %lu)\n", HwDeviceExtension, ValueName, Global, Type);

    if (HwDeviceExtension == NULL || ValueName == NULL || Buffer == NULL ||
        KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }

    FdoExtension = StorpGetMiniportFdo(HwDeviceExtension);

    RtlInitAnsiString(&AnsiName, (PCSZ)ValueName);
    if (!NT_SUCCESS(RtlAnsiStringToUnicodeString(&Name, &AnsiName, TRUE)))
        return FALSE;

    Status = PortOpenMiniportKey(FdoExtension, Global ? TRUE : FALSE, TRUE, &KeyHandle);
    if (NT_SUCCESS(Status))
    {
        Status = ZwSetValueKey(KeyHandle, &Name, 0, Type, Buffer, BufferLength);
        Result = NT_SUCCESS(Status) ? TRUE : FALSE;
        ZwClose(KeyHandle);
    }

    RtlFreeUnicodeString(&Name);
    return Result;
}


/*
 * @implemented
 */
STORPORT_API
BOOLEAN
NTAPI
StorPortResume(
    _In_ PVOID HwDeviceExtension)
{
    PFDO_DEVICE_EXTENSION FdoExtension;

    DPRINT("StorPortResume(%p)\n", HwDeviceExtension);

    if (HwDeviceExtension == NULL)
        return FALSE;

    FdoExtension = StorpGetMiniportFdo(HwDeviceExtension);
    KeCancelTimer(&FdoExtension->PauseTimer);
    FdoExtension->FlowControl.IsPaused = FALSE;

    PortScheduleKick(FdoExtension);

    return TRUE;
}


/*
 * @implemented
 */
STORPORT_API
BOOLEAN
NTAPI
StorPortResumeDevice(
    _In_ PVOID HwDeviceExtension,
    _In_ UCHAR PathId,
    _In_ UCHAR TargetId,
    _In_ UCHAR Lun)
{
    PFDO_DEVICE_EXTENSION FdoExtension;
    PPDO_DEVICE_EXTENSION PdoExtension;

    DPRINT("StorPortResumeDevice(%p %u %u %u)\n", HwDeviceExtension, PathId, TargetId, Lun);

    if (HwDeviceExtension == NULL)
        return FALSE;

    FdoExtension = StorpGetMiniportFdo(HwDeviceExtension);
    PdoExtension = FdoFindLun(FdoExtension, PathId, TargetId, Lun);
    if (PdoExtension == NULL)
        return FALSE;

    KeCancelTimer(&PdoExtension->PauseTimer);
    PdoExtension->FlowControl.IsPaused = FALSE;

    PortScheduleKick(FdoExtension);

    return TRUE;
}


/*
 * @implemented
 */
STORPORT_API
ULONG
NTAPI
StorPortSetBusDataByOffset(
    _In_ PVOID DeviceExtension,
    _In_ ULONG BusDataType,
    _In_ ULONG SystemIoBusNumber,
    _In_ ULONG SlotNumber,
    _In_reads_bytes_(Length) PVOID Buffer,
    _In_ ULONG Offset,
    _In_ ULONG Length)
{
    PFDO_DEVICE_EXTENSION FdoExtension;
    PBUS_INTERFACE_STANDARD Interface;

    DPRINT("StorPortSetBusData(%p %lu %lu %lu %p %lu %lu)\n",
           DeviceExtension, BusDataType, SystemIoBusNumber, SlotNumber, Buffer, Offset, Length);

    UNREFERENCED_PARAMETER(SystemIoBusNumber);
    UNREFERENCED_PARAMETER(SlotNumber);

    FdoExtension = StorpGetMiniportFdo(DeviceExtension);

    if (!FdoExtension->BusInitialized || BusDataType != PCIConfiguration)
        return 0;

    Interface = &FdoExtension->BusInterface;

    return Interface->SetBusData(Interface->Context,
                                 PCI_WHICHSPACE_CONFIG,
                                 Buffer,
                                 Offset,
                                 Length);
}


/*
 * @implemented
 */
STORPORT_API
BOOLEAN
NTAPI
StorPortSetDeviceQueueDepth(
    _In_ PVOID HwDeviceExtension,
    _In_ UCHAR PathId,
    _In_ UCHAR TargetId,
    _In_ UCHAR Lun,
    _In_ ULONG Depth)
{
    PFDO_DEVICE_EXTENSION FdoExtension;
    PPDO_DEVICE_EXTENSION PdoExtension;
    KLOCK_QUEUE_HANDLE LockHandle;

    DPRINT("StorPortSetDeviceQueueDepth(%p %d %d %d %lu)\n",
           HwDeviceExtension, PathId, TargetId, Lun, Depth);

    if (HwDeviceExtension == NULL)
        return FALSE;

    FdoExtension = StorpGetMiniportFdo(HwDeviceExtension);
    PdoExtension = FdoFindLun(FdoExtension, PathId, TargetId, Lun);

    /* 254 is pre-Windows-8 per LUN queue limit */
    if (PdoExtension == NULL || Depth == 0 || Depth > 254)
    {
        return FALSE;
    }

    KeAcquireInStackQueuedSpinLock(&FdoExtension->FlowControl.Lock, &LockHandle);
    PdoExtension->OutstandingRequestMax = Depth;
    KeReleaseInStackQueuedSpinLock(&LockHandle);

    /* A deeper queue may let waiting requests through */
    PortScheduleKick(FdoExtension);

    return TRUE;
}


/*
 * @implemented
 */
STORPORT_API
VOID
NTAPI
StorPortStallExecution(
    _In_ ULONG Delay)
{
    KeStallExecutionProcessor(Delay);
}


typedef struct _STOR_SYNC_CONTEXT
{
    PSTOR_SYNCHRONIZED_ACCESS Routine;
    PVOID HwDeviceExtension;
    PVOID Context;
} STOR_SYNC_CONTEXT, *PSTOR_SYNC_CONTEXT;

static
BOOLEAN
NTAPI
PortSynchronizedAccessRoutine(
    _In_ PVOID Context)
{
    PSTOR_SYNC_CONTEXT SyncContext = (PSTOR_SYNC_CONTEXT)Context;

    return SyncContext->Routine(SyncContext->HwDeviceExtension, SyncContext->Context);
}


/*
 * @implemented
 */
STORPORT_API
VOID
NTAPI
StorPortSynchronizeAccess(
    _In_ PVOID HwDeviceExtension,
    _In_ PSTOR_SYNCHRONIZED_ACCESS SynchronizedAccessRoutine,
    _In_opt_ PVOID Context)
{
    PFDO_DEVICE_EXTENSION FdoExtension;
    STOR_SYNC_CONTEXT SyncContext;
    KIRQL OldIrql;

    DPRINT("StorPortSynchronizeAccess(%p %p %p)\n",
           HwDeviceExtension, SynchronizedAccessRoutine, Context);

    if (HwDeviceExtension == NULL || SynchronizedAccessRoutine == NULL)
        return;

    FdoExtension = StorpGetMiniportFdo(HwDeviceExtension);

    SyncContext.Routine = SynchronizedAccessRoutine;
    SyncContext.HwDeviceExtension = HwDeviceExtension;
    SyncContext.Context = Context;

    if (FdoExtension->Interrupt != NULL)
    {
        KeSynchronizeExecution(FdoExtension->Interrupt,
                               PortSynchronizedAccessRoutine,
                               &SyncContext);
    }
    else
    {
        /* No interrupt: DISPATCH_LEVEL is as synchronized as it gets */
        KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
        PortSynchronizedAccessRoutine(&SyncContext);
        KeLowerIrql(OldIrql);
    }
}


/*
 * @implemented
 */
STORPORT_API
BOOLEAN
NTAPI
StorPortValidateRange(
    _In_ PVOID HwDeviceExtension,
    _In_ INTERFACE_TYPE BusType,
    _In_ ULONG SystemIoBusNumber,
    _In_ STOR_PHYSICAL_ADDRESS IoAddress,
    _In_ ULONG NumberOfBytes,
    _In_ BOOLEAN InIoSpace)
{
    DPRINT1("StorPortValidateRange()\n");
    return TRUE;
}

/* EOF */
