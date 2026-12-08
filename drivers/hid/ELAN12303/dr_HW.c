/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GNU GPL 2.0+
 * FILE:        drivers/hid/ELAN12303/dr_HW.c
 * PURPOSE:     Hardware access layer: I2C transfers and ACPI _DSM
 * PROGRAMMERS: nasralvchugun
 */

#include "Shared.h"
#define NDEBUG
#include <debug.h>

NTSTATUS
ElanI2c_I2cTransfer(
    IN PDEVICE_OBJECT DeviceObject,
    IN PVOID WriteBuffer,
    IN ULONG WriteLength,
    IN PVOID ReadBuffer,
    IN ULONG ReadLength)
{
    PELAN_I2C_DEVICE_EXTENSION DevExt = DeviceObject->DeviceExtension;
    PIRP Irp;
    KEVENT Event;
    IO_STATUS_BLOCK IoStatus;
    NTSTATUS Status;
    PIO_STACK_LOCATION IoStack;

    DPRINT("[ELAN_I2C] I2cTransfer: Write %lu Read %lu\n", WriteLength, ReadLength);
    //!! STUB !!RU тут вообще должна быть трансфер но пока просто нахуй такого драйвера нету по этому стаб 
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(WriteBuffer);
    UNREFERENCED_PARAMETER(WriteLength);
    UNREFERENCED_PARAMETER(ReadBuffer);
    UNREFERENCED_PARAMETER(ReadLength);

    DPRINT1("[ELAN_I2C] I2cTransfer: I2C controller driver not available in this build.\n");
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
ElanI2c_ReadHidDescriptor(
    IN PDEVICE_OBJECT DeviceObject,
    OUT PVOID Buffer,
    IN ULONG BufferLength)
{
    PELAN_I2C_DEVICE_EXTENSION DevExt = DeviceObject->DeviceExtension;
    UCHAR RegAddr[2];
    NTSTATUS Status;

    RegAddr[0] = (UCHAR)(DevExt->HidDescriptorRegister & 0xFF);
    RegAddr[1] = (UCHAR)((DevExt->HidDescriptorRegister >> 8) & 0xFF);

    Status = ElanI2c_I2cTransfer(DeviceObject,
                                 RegAddr, sizeof(RegAddr),
                                 Buffer, BufferLength);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("[ELAN_I2C] Failed to read HID descriptor: 0x%X\n", Status);
        return Status;
    }

    PHID_DESCRIPTOR HidDesc = (PHID_DESCRIPTOR)Buffer;
    if (HidDesc->bLength < sizeof(HID_DESCRIPTOR) ||
        HidDesc->bDescriptorType != HID_HID_DESCRIPTOR_TYPE)
    {
        DPRINT1("[ELAN_I2C] Invalid HID descriptor received.\n");
        return STATUS_DEVICE_DATA_ERROR;
    }

    DevExt->HidDescriptorLength = HidDesc->bLength;
    return STATUS_SUCCESS;
}

NTSTATUS
ElanI2c_ReadReportDescriptor(
    IN PDEVICE_OBJECT DeviceObject,
    OUT PVOID *Descriptor,
    OUT PULONG DescriptorLength)
{
    PELAN_I2C_DEVICE_EXTENSION DevExt = DeviceObject->DeviceExtension;
    PHID_DESCRIPTOR HidDesc;
    UCHAR HidDescBuffer[30]; 
    NTSTATUS Status;
    PVOID ReportDesc;
    ULONG ReportLength;

    Status = ElanI2c_ReadHidDescriptor(DeviceObject, HidDescBuffer, sizeof(HidDescBuffer));
    if (!NT_SUCCESS(Status))
        return Status;

    HidDesc = (PHID_DESCRIPTOR)HidDescBuffer;
    if (HidDesc->bNumDescriptors == 0)
    {
        DPRINT1("[ELAN_I2C] No report descriptor in HID descriptor.\n");
        return STATUS_DEVICE_DATA_ERROR;
    }

    ReportLength = HidDesc->DescriptorList[0].wReportLength;
    if (ReportLength == 0)
        return STATUS_DEVICE_DATA_ERROR;

    ReportDesc = ExAllocatePoolWithTag(NonPagedPool, ReportLength, ELAN_I2C_TAG);
    if (!ReportDesc)
        return STATUS_INSUFFICIENT_RESOURCES;

    USHORT ReportReg = DevExt->HidDescriptorRegister + HidDesc->bLength;
    UCHAR RegAddr[2] = { (UCHAR)(ReportReg & 0xFF), (UCHAR)((ReportReg >> 8) & 0xFF) };

    Status = ElanI2c_I2cTransfer(DeviceObject,
                                 RegAddr, sizeof(RegAddr),
                                 ReportDesc, ReportLength);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(ReportDesc, ELAN_I2C_TAG);
        return Status;
    }

    *Descriptor = ReportDesc;
    *DescriptorLength = ReportLength;

    DPRINT("[ELAN_I2C] Report descriptor read: %lu bytes\n", ReportLength);
    return STATUS_SUCCESS;
}

NTSTATUS
ElanI2c_GetInputReport(
    IN PDEVICE_OBJECT DeviceObject,
    OUT PVOID Buffer,
    IN ULONG BufferLength)
{
    PELAN_I2C_DEVICE_EXTENSION DevExt = DeviceObject->DeviceExtension;
    PHID_DESCRIPTOR HidDesc;
    UCHAR HidDescBuffer[30];
    NTSTATUS Status;
    USHORT DataReg;
    UCHAR RegAddr[2];

    Status = ElanI2c_ReadHidDescriptor(DeviceObject, HidDescBuffer, sizeof(HidDescBuffer));
    if (!NT_SUCCESS(Status))
        return Status;

    HidDesc = (PHID_DESCRIPTOR)HidDescBuffer;
    DataReg = HidDesc->wDataRegister;

    RegAddr[0] = (UCHAR)(DataReg & 0xFF);
    RegAddr[1] = (UCHAR)((DataReg >> 8) & 0xFF);

    return ElanI2c_I2cTransfer(DeviceObject,
                               RegAddr, sizeof(RegAddr),
                               Buffer, BufferLength);
}

NTSTATUS
ElanI2c_GetAcpiResources(
    IN PDEVICE_OBJECT PhysicalDeviceObject,
    OUT PELAN_I2C_DEVICE_EXTENSION DeviceExtension)
{
    NTSTATUS Status;
    ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER DsmInput;
    ACPI_EVAL_OUTPUT_BUFFER DsmOutput;
    PACPI_METHOD_ARGUMENT Argument;
    ULONG Result;
    UCHAR Guid[16] = {
        0xF7, 0xF6, 0xDF, 0x3C, 0x67, 0x42, 0x55, 0x45,
        0xAD, 0x05, 0xB3, 0x0A, 0x3D, 0x89, 0x38, 0xDE
    };

    DPRINT("[ELAN_I2C] Getting ACPI resources...\n");

    // call _DSM for getting HID descriptor addr
    // GUID: {3CDFF6F7-4267-4555-AD05-B30A3D8938DE}, Function 1.
    RtlZeroMemory(&DsmInput, sizeof(DsmInput));
    DsmInput.Signature = ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER_SIGNATURE;
    DsmInput.MethodName = 0x5353445F;

    UNREFERENCED_PARAMETER(PhysicalDeviceObject);
    UNREFERENCED_PARAMETER(DsmOutput);
    UNREFERENCED_PARAMETER(Argument);

    DeviceExtension->I2cAddress = 0x15;
    DeviceExtension->HidDescriptorRegister = 0x0001;
    DeviceExtension->HidDescriptorLength = 30;
    DeviceExtension->GpioPin = 0;
    DeviceExtension->GpioController = NULL;

    DPRINT("[ELAN_I2C] Using default resources: I2C=0x%X, HIDReg=0x%X\n",
           DeviceExtension->I2cAddress, DeviceExtension->HidDescriptorRegister);

    return STATUS_SUCCESS;
}