/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GNU GPL 2.0+
 * FILE:        drivers/hid/ELAN12303/driver.c
 * PURPOSE:     Main HID over I2C driver for ELAN1203
 * : nasralvchugun
 */

#include "Shared.h"

#define NDEBUG
#include <debug.h>


NTSTATUS
NTAPI
dr_AddDevice(
    IN PDRIVER_OBJECT DriverObject,
    IN PDEVICE_OBJECT PhysicalDeviceObject
);

NTSTATUS
NTAPI
dr_Pnp(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp
);

NTSTATUS
NTAPI
dr_InternalDeviceControl(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp
);

NTSTATUS
NTAPI
dr_ReadReport(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp
);

NTSTATUS
NTAPI
dr_ReadReportCompletion(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    IN PVOID Context
);

NTSTATUS
NTAPI
dr_StartDevice(
    IN PDEVICE_OBJECT DeviceObject
);

NTSTATUS
NTAPI
DriverEntry(
    IN PDRIVER_OBJECT DriverObject,
    IN PUNICODE_STRING RegistryPath)
{
    HID_MINIDRIVER_REGISTRATION Registration;
    NTSTATUS Status;

    RtlZeroMemory(&Registration, sizeof(Registration));
    Registration.Revision = HID_REVISION;
    Registration.DriverObject = DriverObject;
    Registration.RegistryPath = RegistryPath;
    Registration.DeviceExtensionSize = sizeof(ELAN_I2C_DEVICE_EXTENSION);
    Registration.DevicesArePolled = FALSE; 

    Status = HidRegisterMinidriver(&Registration);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("[ELAN_I2C] HidRegisterMinidriver failed: 0x%X\n", Status);
        return Status;
    }

    DriverObject->DriverExtension->AddDevice = dr_AddDevice;
    DriverObject->MajorFunction[IRP_MJ_PNP] = dr_Pnp;
    DriverObject->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = dr_InternalDeviceControl;

    DPRINT("[ELAN_I2C] Driver registered successfully.\n");
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
dr_AddDevice(
    IN PDRIVER_OBJECT DriverObject,
    IN PDEVICE_OBJECT PhysicalDeviceObject)
{
    PDEVICE_OBJECT DeviceObject;
    PELAN_I2C_DEVICE_EXTENSION DevExt;
    NTSTATUS Status;

    DPRINT("[ELAN_I2C] AddDevice for PDO %p\n", PhysicalDeviceObject);

    Status = IoCreateDevice(DriverObject,
                            sizeof(ELAN_I2C_DEVICE_EXTENSION),
                            NULL,
                            FILE_DEVICE_UNKNOWN,
                            FILE_DEVICE_SECURE_OPEN,
                            FALSE,
                            &DeviceObject);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("[ELAN_I2C] IoCreateDevice failed: 0x%X\n", Status);
        return Status;
    }

    DevExt = DeviceObject->DeviceExtension;
    DevExt->PhysicalDeviceObject = PhysicalDeviceObject;
    DevExt->HidDeviceExtension.PhysicalDeviceObject = PhysicalDeviceObject;
    DevExt->HidDeviceExtension.NextDeviceObject =
        IoAttachDeviceToDeviceStack(DeviceObject, PhysicalDeviceObject);

    if (!DevExt->HidDeviceExtension.NextDeviceObject)
    {
        IoDeleteDevice(DeviceObject);
        return STATUS_DEVICE_REMOVED;
    }

    DeviceObject->StackSize++;

    KeInitializeEvent(&DevExt->IoCompleteEvent, NotificationEvent, FALSE);
    DevExt->DeviceInitialized = FALSE;

    DeviceObject->Flags |= DO_BUFFERED_IO | DO_POWER_PAGABLE;
    DeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
dr_Pnp(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PELAN_I2C_DEVICE_EXTENSION DevExt = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;

    DPRINT("[ELAN_I2C] PnP Minor: 0x%X\n", IoStack->MinorFunction);

    switch (IoStack->MinorFunction)
    {
    case IRP_MN_START_DEVICE:

        IoSkipCurrentIrpStackLocation(Irp);
        Status = IoCallDriver(DevExt->HidDeviceExtension.NextDeviceObject, Irp);
        if (!NT_SUCCESS(Status))
            return Status;

        Status = dr_StartDevice(DeviceObject);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("[ELAN_I2C] StartDevice failed: 0x%X\n", Status);
        }
        return Status;

    case IRP_MN_STOP_DEVICE:

        DevExt->DeviceInitialized = FALSE;
        if (DevExt->ReadIrp)
        {
            IoCancelIrp(DevExt->ReadIrp);
        }
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(DevExt->HidDeviceExtension.NextDeviceObject, Irp);

    case IRP_MN_REMOVE_DEVICE:

        if (DevExt->ReadIrp)
        {
            IoCancelIrp(DevExt->ReadIrp);
            KeWaitForSingleObject(&DevExt->IoCompleteEvent, Executive, KernelMode, FALSE, NULL);
            IoFreeIrp(DevExt->ReadIrp);
        }
        if (DevExt->ReadMdl)
            IoFreeMdl(DevExt->ReadMdl);
        if (DevExt->ReadBuffer)
            ExFreePoolWithTag(DevExt->ReadBuffer, ELAN_I2C_TAG);
        if (DevExt->ReportDescriptor)
            ExFreePoolWithTag(DevExt->ReportDescriptor, ELAN_I2C_TAG);

        IoSkipCurrentIrpStackLocation(Irp);
        Status = IoCallDriver(DevExt->HidDeviceExtension.NextDeviceObject, Irp);
        IoDetachDevice(DevExt->HidDeviceExtension.NextDeviceObject);
        IoDeleteDevice(DeviceObject);
        return Status;

    default:

        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(DevExt->HidDeviceExtension.NextDeviceObject, Irp);
    }
}

NTSTATUS
NTAPI
dr_StartDevice(
    IN PDEVICE_OBJECT DeviceObject)
{
    PELAN_I2C_DEVICE_EXTENSION DevExt = DeviceObject->DeviceExtension;
    NTSTATUS Status;
    PHID_DESCRIPTOR HidDesc;
    UCHAR HidDescBuffer[30];

    DPRINT("[ELAN_I2C] Starting device...\n");

    Status = dr_GetAcpiResources(DevExt->PhysicalDeviceObject, DevExt);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("[ELAN_I2C] GetAcpiResources failed: 0x%X\n", Status);
        return Status;
    }

    Status = dr_ReadHidDescriptor(DeviceObject, HidDescBuffer, sizeof(HidDescBuffer));
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("[ELAN_I2C] ReadHidDescriptor failed: 0x%X\n", Status);
        return Status;
    }

    HidDesc = (PHID_DESCRIPTOR)HidDescBuffer;

    Status = dr_ReadReportDescriptor(DeviceObject,
                                          &DevExt->ReportDescriptor,
                                          &DevExt->ReportDescriptorLength);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("[ELAN_I2C] ReadReportDescriptor failed: 0x%X\n", Status);
        return Status;
    }

    DevExt->ReadBufferLength = 8; // TODO: Get From HIDP_CAPS
    DevExt->ReadBuffer = ExAllocatePoolWithTag(NonPagedPool,
                                               DevExt->ReadBufferLength,
                                               ELAN_I2C_TAG);
    if (!DevExt->ReadBuffer)
        return STATUS_INSUFFICIENT_RESOURCES;

    DevExt->ReadMdl = IoAllocateMdl(DevExt->ReadBuffer,
                                    DevExt->ReadBufferLength,
                                    FALSE, FALSE, NULL);
    if (!DevExt->ReadMdl)
    {
        ExFreePoolWithTag(DevExt->ReadBuffer, ELAN_I2C_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    MmBuildMdlForNonPagedPool(DevExt->ReadMdl);

    DevExt->ReadIrp = IoAllocateIrp(DeviceObject->StackSize, FALSE);
    if (!DevExt->ReadIrp)
        return STATUS_INSUFFICIENT_RESOURCES;

    DevExt->DeviceInitialized = TRUE;

    DPRINT("[ELAN_I2C] Device started successfully.\n");
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
dr_InternalDeviceControl(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PELAN_I2C_DEVICE_EXTENSION DevExt = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;
    ULONG IoControlCode = IoStack->Parameters.DeviceIoControl.IoControlCode;

    DPRINT("[ELAN_I2C] InternalDeviceControl: 0x%X\n", IoControlCode);

    switch (IoControlCode)
    {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:

        {
            UCHAR HidDescBuffer[30];
            Status = dr_ReadHidDescriptor(DeviceObject, HidDescBuffer, sizeof(HidDescBuffer));
            if (NT_SUCCESS(Status))
            {
                ULONG Length = min(IoStack->Parameters.DeviceIoControl.OutputBufferLength,
                                   ((PHID_DESCRIPTOR)HidDescBuffer)->bLength);
                RtlCopyMemory(Irp->UserBuffer, HidDescBuffer, Length);
                Irp->IoStatus.Information = Length;
            }
        }
        break;

    case IOCTL_HID_GET_REPORT_DESCRIPTOR:

        if (DevExt->ReportDescriptor)
        {
            ULONG Length = min(IoStack->Parameters.DeviceIoControl.OutputBufferLength,
                               DevExt->ReportDescriptorLength);
            RtlCopyMemory(Irp->UserBuffer, DevExt->ReportDescriptor, Length);
            Irp->IoStatus.Information = Length;
            Status = STATUS_SUCCESS;
        }
        else
        {
            Status = STATUS_INVALID_DEVICE_STATE;
        }
        break;

    case IOCTL_HID_READ_REPORT:

        Status = dr_ReadReport(DeviceObject, Irp);
        return Status;

    default:
        Status = STATUS_NOT_IMPLEMENTED;
        break;
    }

    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

NTSTATUS
NTAPI
dr_ReadReport(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PELAN_I2C_DEVICE_EXTENSION DevExt = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION IoStack;
    NTSTATUS Status;

    DPRINT("[ELAN_I2C] ReadReport requested.\n");

    IoReuseIrp(DevExt->ReadIrp, STATUS_SUCCESS);
    DevExt->ReadIrp->MdlAddress = DevExt->ReadMdl;

    IoStack = IoGetNextIrpStackLocation(DevExt->ReadIrp);
    IoStack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    IoStack->Parameters.DeviceIoControl.IoControlCode = IOCTL_HID_READ_REPORT;
    IoStack->Parameters.DeviceIoControl.OutputBufferLength = DevExt->ReadBufferLength;
    DevExt->ReadIrp->UserBuffer = DevExt->ReadBuffer;

    DevExt->ReadIrp->UserIosb = &Irp->IoStatus;
    DevExt->ReadIrp->UserEvent = NULL;

    IoSetCompletionRoutine(DevExt->ReadIrp,
                           dr_ReadReportCompletion,
                           Irp,
                           TRUE, TRUE, TRUE);

    Status = dr_GetInputReport(DeviceObject,
                                    DevExt->ReadBuffer,
                                    DevExt->ReadBufferLength);
    if (!NT_SUCCESS(Status))
    {

        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    IoMarkIrpPending(Irp);
    return STATUS_PENDING;
}

NTSTATUS
NTAPI
dr_ReadReportCompletion(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    IN PVOID Context)
{
    PELAN_I2C_DEVICE_EXTENSION DevExt = DeviceObject->DeviceExtension;
    PIRP OriginalIrp = (PIRP)Context;

    DPRINT("[ELAN_I2C] ReadReportCompletion: Status 0x%X\n", Irp->IoStatus.Status);

    if (NT_SUCCESS(Irp->IoStatus.Status))
    {
        ULONG Length = min(OriginalIrp->IoStatus.Information,
                           DevExt->ReadBufferLength);
        if (OriginalIrp->UserBuffer && DevExt->ReadBuffer)
        {
            RtlCopyMemory(OriginalIrp->UserBuffer, DevExt->ReadBuffer, Length);
            OriginalIrp->IoStatus.Information = Length;
        }
        OriginalIrp->IoStatus.Status = STATUS_SUCCESS;
    }
    else
    {
        OriginalIrp->IoStatus.Status = Irp->IoStatus.Status;
    }

    IoCompleteRequest(OriginalIrp, IO_NO_INCREMENT);

    if (DevExt->DeviceInitialized)
    {
        //Null
    }

    return STATUS_MORE_PROCESSING_REQUIRED;
}