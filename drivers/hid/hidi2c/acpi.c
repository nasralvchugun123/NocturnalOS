/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     HID over I2C miniport ACPI _DSM and _CRS
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "hidi2c.h"

#define NDEBUG
#include <debug.h>

/* {3CDFF6F7-4267-4555-AD05-B30A3D8938DE} */
static const UCHAR HidI2cDsmGuid[16] =
{
    0xF7, 0xF6, 0xDF, 0x3C, 0x67, 0x42, 0x55, 0x45,
    0xAD, 0x05, 0xB3, 0x0A, 0x3D, 0x89, 0x38, 0xDE
};

static
NTSTATUS
AcpiEval(
    _In_ PDEVICE_OBJECT Target,
    _In_ PVOID Input,
    _In_ ULONG InputLength,
    _Out_ PACPI_EVAL_OUTPUT_BUFFER Output,
    _In_ ULONG OutputLength)
{
    IO_STATUS_BLOCK IoStatus;
    KEVENT Event;
    PIRP Irp;
    NTSTATUS Status;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(IOCTL_ACPI_EVAL_METHOD, Target, Input, InputLength,
                                        Output, OutputLength, FALSE, &Event, &IoStatus);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = IoCallDriver(Target, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    if (NT_SUCCESS(Status) &&
        (Output->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE || Output->Count < 1))
        Status = STATUS_ACPI_INVALID_DATA;

    return Status;
}

static
NTSTATUS
AcpiQueryDescriptorRegister(
    _In_ PHIDI2C_DEVICE Dev)
{
    UCHAR InBuf[FIELD_OFFSET(ACPI_EVAL_INPUT_BUFFER_COMPLEX, Argument) +
                ACPI_METHOD_ARGUMENT_LENGTH(16) +
                2 * ACPI_METHOD_ARGUMENT_LENGTH(sizeof(ULONG)) +
                ACPI_METHOD_ARGUMENT_LENGTH(0)];
    UCHAR OutBuf[sizeof(ACPI_EVAL_OUTPUT_BUFFER) + 16];
    PACPI_EVAL_INPUT_BUFFER_COMPLEX In = (PACPI_EVAL_INPUT_BUFFER_COMPLEX)InBuf;
    PACPI_EVAL_OUTPUT_BUFFER Out = (PACPI_EVAL_OUTPUT_BUFFER)OutBuf;
    PACPI_METHOD_ARGUMENT Arg;
    NTSTATUS Status;

    RtlZeroMemory(InBuf, sizeof(InBuf));
    RtlZeroMemory(OutBuf, sizeof(OutBuf));

    In->Signature = ACPI_EVAL_INPUT_BUFFER_COMPLEX_SIGNATURE;
    RtlCopyMemory(In->MethodName, "_DSM", 4);
    In->Size = sizeof(InBuf);
    In->ArgumentCount = 4;

    Arg = In->Argument;
    ACPI_METHOD_SET_ARGUMENT_BUFFER(Arg, HidI2cDsmGuid, sizeof(HidI2cDsmGuid));
    Arg = ACPI_METHOD_NEXT_ARGUMENT(Arg);
    ACPI_METHOD_SET_ARGUMENT_INTEGER(Arg, 1);   /* revision */
    Arg = ACPI_METHOD_NEXT_ARGUMENT(Arg);
    ACPI_METHOD_SET_ARGUMENT_INTEGER(Arg, 1);   /* function: HID descriptor address */
    Arg = ACPI_METHOD_NEXT_ARGUMENT(Arg);
    Arg->Type = ACPI_METHOD_ARGUMENT_PACKAGE;
    Arg->DataLength = 0;

    Status = AcpiEval(Dev->Lower, In, sizeof(InBuf), Out, sizeof(OutBuf));
    if (!NT_SUCCESS(Status))
        return Status;

    if (Out->Argument[0].Type != ACPI_METHOD_ARGUMENT_INTEGER)
        return STATUS_ACPI_INVALID_DATA;

    Dev->DescRegister = (USHORT)Out->Argument[0].Argument;
    return STATUS_SUCCESS;
}

/* walks the raw resource template, acpi.sys does not translate serial bus descriptors */
static
NTSTATUS
AcpiQueryConnection(
    _In_ PHIDI2C_DEVICE Dev)
{
    ACPI_EVAL_INPUT_BUFFER In;
    PACPI_EVAL_OUTPUT_BUFFER Out;
    const ULONG OutLength = 1024;
    PUCHAR Res, End;
    NTSTATUS Status;
    BOOLEAN Found = FALSE;

    Out = ExAllocatePoolWithTag(PagedPool, OutLength, HIDI2C_TAG);
    if (!Out)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Out, OutLength);

    In.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    RtlCopyMemory(In.MethodName, "_CRS", 4);

    Status = AcpiEval(Dev->Lower, &In, sizeof(In), Out, OutLength);
    if (!NT_SUCCESS(Status) || Out->Argument[0].Type != ACPI_METHOD_ARGUMENT_BUFFER)
    {
        ExFreePoolWithTag(Out, HIDI2C_TAG);
        return NT_SUCCESS(Status) ? STATUS_ACPI_INVALID_DATA : Status;
    }

    Res = Out->Argument[0].Data;
    End = Res + Out->Argument[0].DataLength;

    while (Res < End)
    {
        ULONG Length;

        if (*Res & 0x80)
        {
            if (Res + 3 > End)
                break;
            Length = 3 + *(PUSHORT)(Res + 1);
        }
        else
        {
            if (((*Res >> 3) & 0xF) == 0xF)
                break;      /* end tag */
            Length = 1 + (*Res & 7);
        }

        if (Res + Length > End)
            break;

        switch (*Res)
        {
            case 0x8E:      /* serial bus connection */
                if (!Found && Length >= 18 && Res[5] == 1)
                {
                    Dev->SpeedHz = *(PULONG)(Res + 12);
                    Dev->Address = *(PUSHORT)(Res + 16);
                    Found = TRUE;
                }
                break;

            case 0x8C:
                DPRINT1("hidi2c: GpioInt in _CRS, no GPIO driver, polling\n");
                break;

            case 0x89:
                DPRINT1("hidi2c: Interrupt in _CRS, polling anyway\n");
                break;
        }

        Res += Length;
    }

    ExFreePoolWithTag(Out, HIDI2C_TAG);
    return Found ? STATUS_SUCCESS : STATUS_NOT_FOUND;
}

NTSTATUS
AcpiQueryI2cHid(
    _In_ PHIDI2C_DEVICE Dev)
{
    NTSTATUS Status;

    /* the common ELAN/ASUS layout if the firmware does not tell */
    Dev->Address = 0x15;
    Dev->DescRegister = 0x0001;
    Dev->SpeedHz = 400000;

    Status = AcpiQueryConnection(Dev);
    if (!NT_SUCCESS(Status))
        DPRINT1("hidi2c: no I2C connection in _CRS (%lx), trying 0x15\n", Status);

    Status = AcpiQueryDescriptorRegister(Dev);
    if (!NT_SUCCESS(Status))
        DPRINT1("hidi2c: _DSM failed (%lx), descriptor register 1\n", Status);

    if (!Dev->SpeedHz || Dev->SpeedHz > 400000)
        Dev->SpeedHz = 400000;

    DPRINT1("hidi2c: slave 0x%02x, HID descriptor at 0x%04x, %lu Hz\n",
            Dev->Address, Dev->DescRegister, Dev->SpeedHz);
    return STATUS_SUCCESS;
}
