/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GNU GPL 2.0+
 * FILE:        drivers/hid/ELAN12303/Shared.h
 * PURPOSE:     HID over I2C transport driver for ELAN1203 touchpad
 * PROGRAMMERS: nasralvchugun
 */

//!? This driver is designed for use with the Intel ELAN12303 touchpad "HID over I2C type"
#pragma once

#define _HIDPI_NO_FUNCTION_MACROS_
#include <ntddk.h>
#include <hidport.h>
#include <hidpddi.h>
#include <hidpi.h>
#include <acpiioct.h>  

#define ELAN_I2C_TAG 'cI2E'

typedef struct _ELAN_I2C_DEVICE_EXTENSION
{
    HID_DEVICE_EXTENSION HidDeviceExtension;

    PDEVICE_OBJECT PhysicalDeviceObject; //?PDEV obj
    PDEVICE_OBJECT GpioController;       //?GPIO interrups

    USHORT I2cAddress;            //?Addr
    USHORT HidDescriptorRegister; //?DesReg
    USHORT HidDescriptorLength;   //?Dlinna HID Desc

    ULONG GpioPin;                //?GPIO interrups
    ULONG ReportDescriptorLength; //?DesLength
    ULONG ReadBufferLength;       //?IRP

    PVOID ReportDescriptor;    //?Buffer RepDes
    PVOID ReadBuffer;          //?IRP
    
    BOOLEAN DeviceInitialized; //?Ready flag
    
    KEVENT  IoCompleteEvent; //?sync event
    
    PIRP            ReadIrp; //?IRP
    PMDL            ReadMdl; //?IRP
    PFILE_OBJECT FileObject; //?IRP

} ELAN_I2C_DEVICE_EXTENSION, *PELAN_I2C_DEVICE_EXTENSION;

//prototypes
NTSTATUS
dr_ReadHidDescriptor(
    IN PDEVICE_OBJECT DeviceObject,
    OUT PVOID Buffer,
    IN ULONG BufferLength
);

NTSTATUS
dr_ReadReportDescriptor(
    IN PDEVICE_OBJECT DeviceObject,
    OUT PVOID *Descriptor,
    OUT PULONG DescriptorLength
);

NTSTATUS
dr_GetInputReport(
    IN PDEVICE_OBJECT DeviceObject,
    OUT PVOID Buffer,
    IN ULONG BufferLength
);

NTSTATUS
dr_I2cTransfer(
    IN PDEVICE_OBJECT DeviceObject,
    IN PVOID WriteBuffer,
    IN ULONG WriteLength,
    IN PVOID ReadBuffer,
    IN ULONG ReadLength
);

NTSTATUS
dr_GetAcpiResources(
    IN PDEVICE_OBJECT PhysicalDeviceObject,
    OUT PELAN_I2C_DEVICE_EXTENSION DeviceExtension
);

NTSTATUS
dr_ReadHidDescriptorFromAcpi(
    IN PDEVICE_OBJECT PhysicalDeviceObject,
    OUT PUSHORT DescriptorRegister,
    OUT PUSHORT DescriptorLength
);