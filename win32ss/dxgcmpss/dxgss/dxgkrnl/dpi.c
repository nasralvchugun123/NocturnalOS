/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Display port interface: miniport registration and request dispatch
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "dpi.h"

#define NDEBUG
#include <debug.h>

/*
 * A WDDM display miniport does not import dxgkrnl. Its DriverEntry calls
 * DxgkInitialize, a static library routine, which loads this driver, opens
 * \Device\DxgKrnl and sends IOCTL_VIDEO_DDI_FUNC_REGISTER(_EX) for the
 * routine below. From then on the miniport's driver object is run by the
 * port: AddDevice, the PnP and power IRPs and the unload are handled here,
 * and the miniport only sees its DxgkDdi* calls.
 */

LIST_ENTRY DpiAdapterList;
FAST_MUTEX DpiAdapterListLock;

static DRIVER_ADD_DEVICE DpiAddDevice;
static DRIVER_UNLOAD DpiDriverUnload;
static DRIVER_DISPATCH DpiDispatchCreateClose;
static DRIVER_DISPATCH DpiDispatchDeviceControl;
static DRIVER_DISPATCH DpiDispatchSystemControl;

VOID
DpiInitializePort(VOID)
{
    InitializeListHead(&DpiAdapterList);
    ExInitializeFastMutex(&DpiAdapterListLock);
}

PDPI_ADAPTER
DpiAdapterFromHandle(
    _In_ HANDLE DeviceHandle)
{
    PDPI_ADAPTER Adapter = (PDPI_ADAPTER)DeviceHandle;

    if (!Adapter || Adapter->Signature != DPI_ADAPTER_SIGNATURE)
        return NULL;
    return Adapter;
}

/* A miniport may own device objects of its own besides the adapters */
static
PDPI_ADAPTER
DpiAdapterFromDevice(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    PDPI_ADAPTER Adapter = DeviceObject->DeviceExtension;

    if (!Adapter || Adapter->Signature != DPI_ADAPTER_SIGNATURE || Adapter->Fdo != DeviceObject)
        return NULL;
    return Adapter;
}

/* The size of the DRIVER_INITIALIZATION_DATA a miniport of a DDI revision passes */
static
SIZE_T
DpiInitDataSize(
    _In_ ULONG Version)
{
    if (Version < DXGKDDI_INTERFACE_VERSION_VISTA)
        return 0;
    if (Version < DXGKDDI_INTERFACE_VERSION_WIN7)
        return FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiDescribePageTable);
    if (Version < DXGKDDI_INTERFACE_VERSION_WIN8)
        return FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSetPowerComponentFState);
    if (Version < DXGKDDI_INTERFACE_VERSION_WDDM1_3)
        return FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiGetNodeMetadata);
    if (Version < DXGKDDI_INTERFACE_VERSION_WDDM2_0)
        return FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiRenderGdi);
    if (Version < DXGKDDI_INTERFACE_VERSION_WDDM2_1)
        return FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiCheckMultiPlaneOverlaySupport3);
    if (Version < DXGKDDI_INTERFACE_VERSION_WDDM2_2)
        return FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiCreateHwContext);
    if (Version < DXGKDDI_INTERFACE_VERSION_WDDM2_3)
        return FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiUpdateHwContextState);

    /* Newer miniports pass more; the DDIs past WDDM 2.3 are not called */
    return sizeof(DRIVER_INITIALIZATION_DATA);
}

static
NTSTATUS
NTAPI
DpiInitialize(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath,
    _In_ PDRIVER_INITIALIZATION_DATA DriverInitializationData)
{
    PDPI_DRIVER Driver;
    SIZE_T Known;
    ULONG Version;
    NTSTATUS Status;

    PAGED_CODE();

    if (!DriverObject || !RegistryPath || !DriverInitializationData)
        return STATUS_INVALID_PARAMETER;

    Version = DriverInitializationData->Version;
    DPRINT1("DXGK: %wZ registers a display miniport, DDI version 0x%lx\n", RegistryPath, Version);

    Known = DpiInitDataSize(Version);
    if (!Known)
    {
        DPRINT1("DXGK: DDI version 0x%lx is not supported\n", Version);
        return STATUS_REVISION_MISMATCH;
    }
    if (Version > DPI_KERNEL_INTERFACE_VERSION)
    {
        DPRINT1("DXGK: the miniport is newer than the port (0x%lx), DDIs past 0x%lx stay unused\n",
                Version, DPI_KERNEL_INTERFACE_VERSION);
    }

    /* What every full WDDM miniport has to implement */
    if (!DriverInitializationData->DxgkDdiAddDevice ||
        !DriverInitializationData->DxgkDdiStartDevice ||
        !DriverInitializationData->DxgkDdiStopDevice ||
        !DriverInitializationData->DxgkDdiRemoveDevice ||
        !DriverInitializationData->DxgkDdiInterruptRoutine ||
        !DriverInitializationData->DxgkDdiDpcRoutine ||
        !DriverInitializationData->DxgkDdiQueryChildRelations ||
        !DriverInitializationData->DxgkDdiQueryChildStatus ||
        !DriverInitializationData->DxgkDdiQueryAdapterInfo)
    {
        DPRINT1("DXGK: the miniport misses a mandatory DDI\n");
        return STATUS_INVALID_PARAMETER;
    }

    Status = IoAllocateDriverObjectExtension(DriverObject,
                                             (PVOID)DpiInitialize,
                                             sizeof(DPI_DRIVER) + RegistryPath->Length,
                                             (PVOID *)&Driver);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("DXGK: no driver extension for the miniport, status 0x%lx\n", Status);
        return Status;
    }

    RtlZeroMemory(Driver, sizeof(*Driver));
    Driver->DriverObject = DriverObject;
    Driver->MiniportVersion = Version;
    RtlCopyMemory(&Driver->Ddi, DriverInitializationData, Known);

    Driver->RegistryPath.Buffer = (PWCHAR)(Driver + 1);
    Driver->RegistryPath.MaximumLength = RegistryPath->Length;
    RtlCopyUnicodeString(&Driver->RegistryPath, RegistryPath);

    DriverObject->DriverExtension->AddDevice = DpiAddDevice;
    DriverObject->DriverUnload = DpiDriverUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = DpiDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = DpiDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP] = DpiDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DpiDispatchDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = DpiDispatchDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = DpiDispatchPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = DpiDispatchPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = DpiDispatchSystemControl;

    return STATUS_SUCCESS;
}

/* IOCTL_VIDEO_DDI_FUNC_REGISTER(_EX), METHOD_NEITHER, from the kernel only */
NTSTATUS
DpiQueryInitializeRoutine(
    _In_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IoStack)
{
    if (Irp->RequestorMode != KernelMode)
        return STATUS_ACCESS_DENIED;

    if (IoStack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(PDPI_INITIALIZE) ||
        !Irp->UserBuffer)
    {
        return STATUS_BUFFER_TOO_SMALL;
    }

    *(PDPI_INITIALIZE *)Irp->UserBuffer = DpiInitialize;
    Irp->IoStatus.Information = sizeof(PDPI_INITIALIZE);
    return STATUS_SUCCESS;
}

/* "\Registry\Machine\...\Control\Class\{guid}\nnnn": where the INF put the settings */
static
NTSTATUS
DpiQuerySoftwareKeyPath(
    _In_ PDEVICE_OBJECT Pdo,
    _Out_ PUNICODE_STRING Path)
{
    static const WCHAR ClassRoot[] = L"\\Registry\\Machine\\System\\CurrentControlSet\\Control\\Class\\";
    WCHAR KeyName[64];
    ULONG Length = 0;
    NTSTATUS Status;

    RtlZeroMemory(Path, sizeof(*Path));

    Status = IoGetDeviceProperty(Pdo, DevicePropertyDriverKeyName, sizeof(KeyName), KeyName, &Length);
    if (!NT_SUCCESS(Status))
        return Status;

    Path->MaximumLength = (USHORT)(sizeof(ClassRoot) + Length);
    Path->Buffer = ExAllocatePoolWithTag(PagedPool, Path->MaximumLength, DXGK_TAG_DPI);
    if (!Path->Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlAppendUnicodeToString(Path, ClassRoot);
    RtlAppendUnicodeToString(Path, KeyName);
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
DpiAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT Pdo)
{
    PDPI_DRIVER Driver;
    PDPI_ADAPTER Adapter;
    PDEVICE_OBJECT Fdo;
    NTSTATUS Status;

    PAGED_CODE();

    Driver = IoGetDriverObjectExtension(DriverObject, (PVOID)DpiInitialize);
    if (!Driver)
        return STATUS_INVALID_DEVICE_STATE;

    Status = IoCreateDevice(DriverObject,
                            sizeof(DPI_ADAPTER),
                            NULL,
                            FILE_DEVICE_VIDEO,
                            FILE_DEVICE_SECURE_OPEN,
                            FALSE,
                            &Fdo);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("DXGK: no adapter device object, status 0x%lx\n", Status);
        return Status;
    }

    Adapter = Fdo->DeviceExtension;
    RtlZeroMemory(Adapter, sizeof(*Adapter));
    Adapter->Signature = DPI_ADAPTER_SIGNATURE;
    Adapter->Fdo = Fdo;
    Adapter->Pdo = Pdo;
    Adapter->Driver = Driver;
    Adapter->State = DpiAdapterAdded;
    IoInitializeRemoveLock(&Adapter->RemoveLock, DXGK_TAG_DPI, 0, 0);
    KeInitializeSpinLock(&Adapter->InterruptLock);
    KeInitializeSpinLock(&Adapter->MappingLock);
    InitializeListHead(&Adapter->MappingList);
    KeInitializeDpc(&Adapter->Dpc, DpiDpcRoutine, Adapter);
    DpiPowerInitialize(Adapter);

    if (!NT_SUCCESS(ExUuidCreate(&Adapter->AdapterGuid)))
        RtlZeroMemory(&Adapter->AdapterGuid, sizeof(GUID));
    Status = ZwAllocateLocallyUniqueId(&Adapter->AdapterLuid);
    if (!NT_SUCCESS(Status))
        goto Fail;

    Status = DpiQuerySoftwareKeyPath(Pdo, &Adapter->DeviceRegistryPath);
    if (!NT_SUCCESS(Status))
        DPRINT1("DXGK: no software key for the adapter, status 0x%lx\n", Status);

    Adapter->LowerDevice = IoAttachDeviceToDeviceStack(Fdo, Pdo);
    if (!Adapter->LowerDevice)
    {
        Status = STATUS_NO_SUCH_DEVICE;
        goto Fail;
    }

    Fdo->Flags |= DO_POWER_PAGABLE;

    Status = Driver->Ddi.DxgkDdiAddDevice(Pdo, &Adapter->MiniportContext);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("DXGK: DxgkDdiAddDevice failed, status 0x%lx\n", Status);
        IoDetachDevice(Adapter->LowerDevice);
        goto Fail;
    }

    ExAcquireFastMutex(&DpiAdapterListLock);
    InsertTailList(&DpiAdapterList, &Adapter->Link);
    ExReleaseFastMutex(&DpiAdapterListLock);

    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;

    DPRINT1("DXGK: adapter %p of %wZ added, LUID %lx:%lx, key %wZ\n",
            Adapter, &Driver->RegistryPath, Adapter->AdapterLuid.HighPart,
            Adapter->AdapterLuid.LowPart, &Adapter->DeviceRegistryPath);
    return STATUS_SUCCESS;

Fail:
    if (Adapter->DeviceRegistryPath.Buffer)
        ExFreePoolWithTag(Adapter->DeviceRegistryPath.Buffer, DXGK_TAG_DPI);
    Adapter->Signature = 0;
    IoDeleteDevice(Fdo);
    return Status;
}

static
VOID
NTAPI
DpiDriverUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    PDPI_DRIVER Driver = IoGetDriverObjectExtension(DriverObject, (PVOID)DpiInitialize);

    PAGED_CODE();

    if (!Driver)
        return;

    DPRINT1("DXGK: unloading the display miniport %wZ\n", &Driver->RegistryPath);
    if (Driver->Ddi.DxgkDdiUnload)
        Driver->Ddi.DxgkDdiUnload();
}

/* DISPATCH *******************************************************************/

static
NTSTATUS
NTAPI
DpiCompleteSignal(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);

    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

/* Sends the current IRP down and waits; the caller completes it */
NTSTATUS
DpiForwardIrpSynchronous(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    KEVENT Event;
    NTSTATUS Status;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, DpiCompleteSignal, &Event, TRUE, TRUE, TRUE);

    if (IoGetCurrentIrpStackLocation(Irp)->MajorFunction == IRP_MJ_POWER)
        Status = PoCallDriver(DeviceObject, Irp);
    else
        Status = IoCallDriver(DeviceObject, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = Irp->IoStatus.Status;
    }

    return Status;
}

/* An interface of the bus driver (or a filter) below the adapter */
NTSTATUS
DpiQueryLowerInterface(
    _In_ PDPI_ADAPTER Adapter,
    _In_ const GUID *InterfaceType,
    _Out_ PINTERFACE Interface,
    _In_ USHORT Size,
    _In_ USHORT Version)
{
    IO_STATUS_BLOCK IoStatus;
    PIO_STACK_LOCATION IoStack;
    KEVENT Event;
    PIRP Irp;
    NTSTATUS Status;

    PAGED_CODE();

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, Adapter->LowerDevice, NULL, 0, NULL,
                                       &Event, &IoStatus);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;

    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    IoStack = IoGetNextIrpStackLocation(Irp);
    IoStack->MinorFunction = IRP_MN_QUERY_INTERFACE;
    IoStack->Parameters.QueryInterface.InterfaceType = InterfaceType;
    IoStack->Parameters.QueryInterface.Size = Size;
    IoStack->Parameters.QueryInterface.Version = Version;
    IoStack->Parameters.QueryInterface.Interface = Interface;
    IoStack->Parameters.QueryInterface.InterfaceSpecificData = NULL;

    Status = IoCallDriver(Adapter->LowerDevice, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    return Status;
}

static
NTSTATUS
DpiCompleteRequest(
    _Inout_ PIRP Irp,
    _In_ NTSTATUS Status)
{
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
NTSTATUS
NTAPI
DpiDispatchCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    Irp->IoStatus.Information = 0;

    if (!DpiAdapterFromDevice(DeviceObject))
        return DpiCompleteRequest(Irp, STATUS_INVALID_DEVICE_REQUEST);

    return DpiCompleteRequest(Irp, STATUS_SUCCESS);
}

/* Applications reach an adapter through D3DKMT, not through its device object */
static
NTSTATUS
NTAPI
DpiDispatchDeviceControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);

    UNREFERENCED_PARAMETER(DeviceObject);

    DPRINT("DXGK: control 0x%lx to an adapter refused\n",
           IoStack->Parameters.DeviceIoControl.IoControlCode);

    Irp->IoStatus.Information = 0;
    return DpiCompleteRequest(Irp, STATUS_INVALID_DEVICE_REQUEST);
}

static
NTSTATUS
NTAPI
DpiDispatchSystemControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PDPI_ADAPTER Adapter = DpiAdapterFromDevice(DeviceObject);

    if (!Adapter)
        return DpiCompleteRequest(Irp, STATUS_INVALID_DEVICE_REQUEST);

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Adapter->LowerDevice, Irp);
}
