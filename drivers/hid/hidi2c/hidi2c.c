/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     HID over I2C miniport for hidclass
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "hidi2c.h"

#define NDEBUG
#include <debug.h>

#define ELAN_VENDOR_ID  0x04F3

static
VOID
HidI2cSleep(ULONG Milliseconds)
{
    LARGE_INTEGER Interval;

    Interval.QuadPart = -(LONGLONG)Milliseconds * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

/* Protocol */

static
ULONG
HidI2cBuildCommand(PHIDI2C_DEVICE Dev, PUCHAR Out, UCHAR Opcode, UCHAR Type, UCHAR Id)
{
    ULONG n = 0;

    Out[n++] = (UCHAR)Dev->Desc.wCommandRegister;
    Out[n++] = (UCHAR)(Dev->Desc.wCommandRegister >> 8);
    Out[n++] = (UCHAR)((Type << 4) | (Id >= 15 ? 15 : Id));
    Out[n++] = Opcode;
    if (Id >= 15)
        Out[n++] = Id;
    return n;
}

static
NTSTATUS
HidI2cCommand(PHIDI2C_DEVICE Dev, UCHAR Opcode, UCHAR Low)
{
    UCHAR Cmd[4];

    Cmd[0] = (UCHAR)Dev->Desc.wCommandRegister;
    Cmd[1] = (UCHAR)(Dev->Desc.wCommandRegister >> 8);
    Cmd[2] = Low;
    Cmd[3] = Opcode;
    return DwI2cTransfer(Dev->Bus, Dev->Address, Cmd, sizeof(Cmd), NULL, 0);
}

/* Buffer gets the report as the device sends it, id byte first when ids are used */
NTSTATUS
HidI2cGetReport(
    _In_ PHIDI2C_DEVICE Dev,
    _In_ UCHAR Type,
    _In_ UCHAR Id,
    _Out_writes_bytes_(Length) PUCHAR Buffer,
    _In_ ULONG Length,
    _Out_ PULONG Returned)
{
    UCHAR Cmd[8];
    PUCHAR Reply;
    ULONG n, Got;
    NTSTATUS Status;

    *Returned = 0;
    if (!Length || Length > 0xFFF0)
        return STATUS_INVALID_PARAMETER;

    Reply = ExAllocatePoolWithTag(NonPagedPool, Length + 2, HIDI2C_TAG);
    if (!Reply)
        return STATUS_INSUFFICIENT_RESOURCES;

    n = HidI2cBuildCommand(Dev, Cmd, I2C_HID_OP_GET_REPORT, Type, Id);
    Cmd[n++] = (UCHAR)Dev->Desc.wDataRegister;
    Cmd[n++] = (UCHAR)(Dev->Desc.wDataRegister >> 8);

    Status = DwI2cTransfer(Dev->Bus, Dev->Address, Cmd, n, Reply, Length + 2);
    if (NT_SUCCESS(Status))
    {
        Got = Reply[0] | (Reply[1] << 8);
        Got = (Got >= 2) ? min(Got - 2, Length) : 0;
        RtlCopyMemory(Buffer, Reply + 2, Got);
        *Returned = Got;
    }

    ExFreePoolWithTag(Reply, HIDI2C_TAG);
    return Status;
}

/* Buffer starts with the report id, which is dropped on the wire for id 0 */
NTSTATUS
HidI2cSetReport(
    _In_ PHIDI2C_DEVICE Dev,
    _In_ UCHAR Type,
    _In_ UCHAR Id,
    _In_reads_bytes_(Length) const UCHAR *Buffer,
    _In_ ULONG Length)
{
    PUCHAR Cmd;
    ULONG n, Payload;
    NTSTATUS Status;

    if (!Id)
    {
        if (!Length)
            return STATUS_INVALID_PARAMETER;
        Buffer++;
        Length--;
    }
    if (Length > 0xFFF0)
        return STATUS_INVALID_PARAMETER;

    Cmd = ExAllocatePoolWithTag(NonPagedPool, Length + 12, HIDI2C_TAG);
    if (!Cmd)
        return STATUS_INSUFFICIENT_RESOURCES;

    n = HidI2cBuildCommand(Dev, Cmd, I2C_HID_OP_SET_REPORT, Type, Id);
    Cmd[n++] = (UCHAR)Dev->Desc.wDataRegister;
    Cmd[n++] = (UCHAR)(Dev->Desc.wDataRegister >> 8);
    Payload = Length + 2;
    Cmd[n++] = (UCHAR)Payload;
    Cmd[n++] = (UCHAR)(Payload >> 8);
    RtlCopyMemory(Cmd + n, Buffer, Length);
    n += Length;

    Status = DwI2cTransfer(Dev->Bus, Dev->Address, Cmd, n, NULL, 0);
    ExFreePoolWithTag(Cmd, HIDI2C_TAG);
    return Status;
}

static
NTSTATUS
HidI2cWriteOutput(PHIDI2C_DEVICE Dev, const UCHAR *Buffer, ULONG Length, UCHAR Id)
{
    PUCHAR Out;
    ULONG n = 0;
    NTSTATUS Status;

    if (!Dev->Desc.wOutputRegister)
        return HidI2cSetReport(Dev, I2C_HID_REPORT_OUTPUT, Id, Buffer, Length);

    if (!Id && Length)
    {
        Buffer++;
        Length--;
    }
    if (!Length || Length > 0xFFF0)
        return STATUS_INVALID_PARAMETER;

    Out = ExAllocatePoolWithTag(NonPagedPool, Length + 4, HIDI2C_TAG);
    if (!Out)
        return STATUS_INSUFFICIENT_RESOURCES;

    Out[n++] = (UCHAR)Dev->Desc.wOutputRegister;
    Out[n++] = (UCHAR)(Dev->Desc.wOutputRegister >> 8);
    Out[n++] = (UCHAR)(Length + 2);
    Out[n++] = (UCHAR)((Length + 2) >> 8);
    RtlCopyMemory(Out + n, Buffer, Length);
    n += Length;

    Status = DwI2cTransfer(Dev->Bus, Dev->Address, Out, n, NULL, 0);
    ExFreePoolWithTag(Out, HIDI2C_TAG);
    return Status;
}

static
NTSTATUS
HidI2cReadInput(PHIDI2C_DEVICE Dev, PULONG Length)
{
    ULONG Max = min(max(Dev->Desc.wMaxInputLength, 2), HIDI2C_MAX_INPUT + 2);
    ULONG Size;
    NTSTATUS Status;

    *Length = 0;
    Status = DwI2cTransfer(Dev->Bus, Dev->Address, NULL, 0, Dev->InputBuffer, Max);
    if (!NT_SUCCESS(Status))
        return Status;

    Size = Dev->InputBuffer[0] | (Dev->InputBuffer[1] << 8);

    /* 0 is "nothing new" (or the reset ack), anything past the max is noise */
    if (Size <= 2 || Size > Max)
        return STATUS_SUCCESS;

    *Length = Size - 2;
    return STATUS_SUCCESS;
}

/* Read queue */

static
VOID
NTAPI
HidI2cCancelRead(
    _Inout_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PHIDI2C_DEVICE Dev = HIDI2C_EXT(DeviceObject);
    KIRQL OldIrql;

    IoReleaseCancelSpinLock(Irp->CancelIrql);

    KeAcquireSpinLock(&Dev->QueueLock, &OldIrql);
    RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
    KeReleaseSpinLock(&Dev->QueueLock, OldIrql);

    Irp->IoStatus.Status = STATUS_CANCELLED;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

/* caller holds QueueLock; NULL when nothing is waiting */
static
PIRP
HidI2cDequeueRead(PHIDI2C_DEVICE Dev)
{
    while (!IsListEmpty(&Dev->ReadQueue))
    {
        PLIST_ENTRY Entry = RemoveHeadList(&Dev->ReadQueue);
        PIRP Irp = CONTAINING_RECORD(Entry, IRP, Tail.Overlay.ListEntry);

        if (IoSetCancelRoutine(Irp, NULL))
            return Irp;

        /* the cancel routine owns it now and will unlink a self-linked entry */
        InitializeListHead(&Irp->Tail.Overlay.ListEntry);
    }
    return NULL;
}

static
VOID
HidI2cCompleteRead(PIRP Irp, const UCHAR *Report, ULONG Length)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    ULONG Max = Stack->Parameters.DeviceIoControl.OutputBufferLength;

    if (Length > Max)
    {
        Irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
        Irp->IoStatus.Information = 0;
    }
    else
    {
        RtlCopyMemory(Irp->UserBuffer, Report, Length);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = Length;
    }
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

VOID
HidI2cQueueReport(
    _In_ PHIDI2C_DEVICE Dev,
    _In_reads_bytes_(Length) const UCHAR *Report,
    _In_ ULONG Length)
{
    KIRQL OldIrql;
    PIRP Irp;

    if (!Length || Length > HIDI2C_MAX_INPUT)
        return;

    KeAcquireSpinLock(&Dev->QueueLock, &OldIrql);
    Irp = HidI2cDequeueRead(Dev);
    if (!Irp)
    {
        ULONG Slot;

        /* nobody reading yet: keep the newest, drop the oldest */
        if (Dev->PendingCount == HIDI2C_QUEUE_DEPTH)
        {
            Dev->PendingHead = (Dev->PendingHead + 1) % HIDI2C_QUEUE_DEPTH;
            Dev->PendingCount--;
        }
        Slot = (Dev->PendingHead + Dev->PendingCount) % HIDI2C_QUEUE_DEPTH;
        RtlCopyMemory(Dev->Pending[Slot], Report, Length);
        Dev->PendingLength[Slot] = (USHORT)Length;
        Dev->PendingCount++;
    }
    KeReleaseSpinLock(&Dev->QueueLock, OldIrql);

    if (Irp)
        HidI2cCompleteRead(Irp, Report, Length);
}

static
NTSTATUS
HidI2cReadReport(PHIDI2C_DEVICE Dev, PIRP Irp)
{
    UCHAR Report[HIDI2C_MAX_INPUT];
    ULONG Length = 0;
    KIRQL OldIrql;

    if (!Dev->Started)
    {
        Irp->IoStatus.Status = STATUS_DEVICE_NOT_CONNECTED;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    KeAcquireSpinLock(&Dev->QueueLock, &OldIrql);
    if (Dev->PendingCount)
    {
        Length = Dev->PendingLength[Dev->PendingHead];
        RtlCopyMemory(Report, Dev->Pending[Dev->PendingHead], Length);
        Dev->PendingHead = (Dev->PendingHead + 1) % HIDI2C_QUEUE_DEPTH;
        Dev->PendingCount--;
        KeReleaseSpinLock(&Dev->QueueLock, OldIrql);

        HidI2cCompleteRead(Irp, Report, Length);
        return STATUS_SUCCESS;
    }

    IoSetCancelRoutine(Irp, HidI2cCancelRead);
    if (Irp->Cancel && IoSetCancelRoutine(Irp, NULL))
    {
        KeReleaseSpinLock(&Dev->QueueLock, OldIrql);
        Irp->IoStatus.Status = STATUS_CANCELLED;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_CANCELLED;
    }

    IoMarkIrpPending(Irp);
    InsertTailList(&Dev->ReadQueue, &Irp->Tail.Overlay.ListEntry);
    KeReleaseSpinLock(&Dev->QueueLock, OldIrql);
    return STATUS_PENDING;
}

static
VOID
HidI2cFlushReads(PHIDI2C_DEVICE Dev)
{
    KIRQL OldIrql;
    PIRP Irp;

    for (;;)
    {
        KeAcquireSpinLock(&Dev->QueueLock, &OldIrql);
        Irp = HidI2cDequeueRead(Dev);
        Dev->PendingCount = 0;
        KeReleaseSpinLock(&Dev->QueueLock, OldIrql);

        if (!Irp)
            break;

        Irp->IoStatus.Status = STATUS_DEVICE_NOT_CONNECTED;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
    }
}

/* Polling thread: no GPIO driver yet, so the input register is read on a timer */

static
VOID
NTAPI
HidI2cPollThread(_In_ PVOID Context)
{
    PHIDI2C_DEVICE Dev = Context;
    LARGE_INTEGER Timeout;
    ULONG Errors = 0, Quiet = 0;
    BOOLEAN Idle = FALSE;

    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    Timeout.QuadPart = -(LONGLONG)HIDI2C_POLL_MS * 10000;

    while (KeWaitForSingleObject(&Dev->StopEvent, Executive, KernelMode, FALSE, &Timeout) == STATUS_TIMEOUT)
    {
        ULONG Length;
        NTSTATUS Status = HidI2cReadInput(Dev, &Length);

        /* Fast while touched, slow and without the fine clock when not */
        if (NT_SUCCESS(Status) && Length)
        {
            Quiet = 0;
            if (Idle)
            {
                Idle = FALSE;
                ExSetTimerResolution(10000, TRUE);
                Timeout.QuadPart = -(LONGLONG)HIDI2C_POLL_MS * 10000;
            }
        }
        else if (!Idle && ++Quiet >= HIDI2C_IDLE_AFTER)
        {
            Idle = TRUE;
            ExSetTimerResolution(0, FALSE);
            Timeout.QuadPart = -(LONGLONG)HIDI2C_IDLE_POLL_MS * 10000;
        }

        if (!NT_SUCCESS(Status))
        {
            if (++Errors == 50)
                DPRINT1("hidi2c: input reads keep failing (%lx)\n", Status);
            if (Errors > 50)
                HidI2cSleep(100);
            continue;
        }
        Errors = 0;

        if (!Length)
            continue;

        if (Dev->Tp.Active)
            TpProcessReport(Dev, Dev->InputBuffer + 2, Length);
        else
            HidI2cQueueReport(Dev, Dev->InputBuffer + 2, Length);
    }

    /* HidI2cStop lets go of the fine clock the start asked for */
    if (Idle)
        ExSetTimerResolution(10000, TRUE);

    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* Start / stop */

static
VOID
HidI2cStop(PHIDI2C_DEVICE Dev)
{
    if (Dev->Thread)
    {
        KeSetEvent(&Dev->StopEvent, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(Dev->Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Dev->Thread);
        Dev->Thread = NULL;
        ExSetTimerResolution(0, FALSE);
    }

    Dev->Started = FALSE;
    HidI2cFlushReads(Dev);

    if (Dev->Bus)
    {
        if (Dev->Desc.wCommandRegister)
            HidI2cCommand(Dev, I2C_HID_OP_SET_POWER, I2C_HID_POWER_SLEEP);
        DwI2cRelease(Dev->Bus);
        Dev->Bus = NULL;
    }

    RdescFree(&Dev->Rdesc);
    if (Dev->ReportDesc)
        ExFreePoolWithTag(Dev->ReportDesc, HIDI2C_TAG);
    if (Dev->InputBuffer)
        ExFreePoolWithTag(Dev->InputBuffer, HIDI2C_TAG);
    Dev->ReportDesc = NULL;
    Dev->InputBuffer = NULL;
    Dev->Tp.Active = FALSE;
}

static
NTSTATUS
HidI2cStart(PHIDI2C_DEVICE Dev)
{
    UCHAR Reg[2];
    HANDLE Thread;
    ULONG Length, i;
    NTSTATUS Status;

    AcpiQueryI2cHid(Dev);

    Status = DwI2cFindDevice(Dev->Address, Dev->DescRegister, Dev->SpeedHz, &Dev->Bus);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("hidi2c: no I2C controller answers for 0x%02x (%lx)\n", Dev->Address, Status);
        return STATUS_NO_SUCH_DEVICE;
    }

    Reg[0] = (UCHAR)Dev->DescRegister;
    Reg[1] = (UCHAR)(Dev->DescRegister >> 8);
    Status = DwI2cTransfer(Dev->Bus, Dev->Address, Reg, sizeof(Reg), (PUCHAR)&Dev->Desc, sizeof(Dev->Desc));
    if (!NT_SUCCESS(Status) || Dev->Desc.wHIDDescLength != sizeof(I2C_HID_DESCRIPTOR) ||
        Dev->Desc.bcdVersion != 0x0100 || !Dev->Desc.wReportDescLength || !Dev->Desc.wCommandRegister)
    {
        DPRINT1("hidi2c: bad HID descriptor (%lx)\n", Status);
        Status = STATUS_DEVICE_DATA_ERROR;
        goto Fail;
    }

    Dev->IsElan = (Dev->Desc.wVendorID == ELAN_VENDOR_ID);
    DPRINT1("hidi2c: %04x:%04x v%04x, report descriptor %u bytes, max input %u\n",
            Dev->Desc.wVendorID, Dev->Desc.wProductID, Dev->Desc.wVersionID,
            Dev->Desc.wReportDescLength, Dev->Desc.wMaxInputLength);

    Dev->InputBuffer = ExAllocatePoolWithTag(NonPagedPool, HIDI2C_MAX_INPUT + 2, HIDI2C_TAG);
    Dev->ReportDesc = ExAllocatePoolWithTag(NonPagedPool, Dev->Desc.wReportDescLength, HIDI2C_TAG);
    if (!Dev->InputBuffer || !Dev->ReportDesc)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }

    HidI2cCommand(Dev, I2C_HID_OP_SET_POWER, I2C_HID_POWER_ON);
    HidI2cSleep(2);

    Status = HidI2cCommand(Dev, I2C_HID_OP_RESET, 0);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("hidi2c: reset failed (%lx)\n", Status);
        goto Fail;
    }

    /* the reset ack is a zero length input report; without the interrupt just give it time */
    HidI2cSleep(100);
    for (i = 0; i < 4; i++)
    {
        if (NT_SUCCESS(HidI2cReadInput(Dev, &Length)) && !Length)
            break;
        HidI2cSleep(10);
    }

    /* some ELAN parts drop back to sleep after reset */
    if (Dev->IsElan)
        HidI2cCommand(Dev, I2C_HID_OP_SET_POWER, I2C_HID_POWER_ON);

    Reg[0] = (UCHAR)Dev->Desc.wReportDescRegister;
    Reg[1] = (UCHAR)(Dev->Desc.wReportDescRegister >> 8);
    Status = DwI2cTransfer(Dev->Bus, Dev->Address, Reg, sizeof(Reg), Dev->ReportDesc, Dev->Desc.wReportDescLength);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("hidi2c: cannot read the report descriptor (%lx)\n", Status);
        goto Fail;
    }
    Dev->ReportDescLength = Dev->Desc.wReportDescLength;

    Status = RdescParse(Dev->ReportDesc, Dev->ReportDescLength, &Dev->Rdesc);
    if (!NT_SUCCESS(Status))
        goto Fail;

    /* a precision touchpad gets translated, anything else is passed through as is */
    if (!TpInitialize(Dev))
        DPRINT1("hidi2c: passing reports through unchanged\n");

    ExSetTimerResolution(10000, TRUE);

    Dev->Started = TRUE;
    KeClearEvent(&Dev->StopEvent);
    Status = PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, HidI2cPollThread, Dev);
    if (!NT_SUCCESS(Status))
    {
        ExSetTimerResolution(0, FALSE);
        goto Fail;
    }
    ObReferenceObjectByHandle(Thread, SYNCHRONIZE, NULL, KernelMode, (PVOID *)&Dev->Thread, NULL);
    ZwClose(Thread);

    return STATUS_SUCCESS;

Fail:
    HidI2cStop(Dev);
    return Status;
}

/* Dispatch */

static
NTSTATUS
HidI2cComplete(PIRP Irp, NTSTATUS Status, ULONG_PTR Information)
{
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
NTSTATUS
HidI2cXfer(PHIDI2C_DEVICE Dev, PIRP Irp, ULONG Code)
{
    PHID_XFER_PACKET Packet = Irp->UserBuffer;
    ULONG Got = 0;
    NTSTATUS Status;

    if (!Packet || !Packet->reportBuffer || !Packet->reportBufferLen)
        return HidI2cComplete(Irp, STATUS_INVALID_PARAMETER, 0);

    /* the translated touchpad is a plain mouse without feature reports */
    if (Dev->Tp.Active)
        return HidI2cComplete(Irp, (Code == IOCTL_HID_WRITE_REPORT) ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED, 0);

    switch (Code)
    {
        case IOCTL_HID_GET_FEATURE:
            Status = HidI2cGetReport(Dev, I2C_HID_REPORT_FEATURE, Packet->reportId,
                                     Packet->reportBuffer, Packet->reportBufferLen, &Got);
            break;
        case IOCTL_HID_GET_INPUT_REPORT:
            Status = HidI2cGetReport(Dev, I2C_HID_REPORT_INPUT, Packet->reportId,
                                     Packet->reportBuffer, Packet->reportBufferLen, &Got);
            break;
        case IOCTL_HID_SET_FEATURE:
            Status = HidI2cSetReport(Dev, I2C_HID_REPORT_FEATURE, Packet->reportId,
                                     Packet->reportBuffer, Packet->reportBufferLen);
            Got = Packet->reportBufferLen;
            break;
        case IOCTL_HID_SET_OUTPUT_REPORT:
            Status = HidI2cSetReport(Dev, I2C_HID_REPORT_OUTPUT, Packet->reportId,
                                     Packet->reportBuffer, Packet->reportBufferLen);
            Got = Packet->reportBufferLen;
            break;
        default:
            Status = HidI2cWriteOutput(Dev, Packet->reportBuffer, Packet->reportBufferLen, Packet->reportId);
            Got = Packet->reportBufferLen;
            break;
    }

    return HidI2cComplete(Irp, Status, NT_SUCCESS(Status) ? Got : 0);
}

static
NTSTATUS
NTAPI
HidI2cInternalIoctl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PHIDI2C_DEVICE Dev = HIDI2C_EXT(DeviceObject);
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    ULONG OutLength = Stack->Parameters.DeviceIoControl.OutputBufferLength;
    ULONG Code = Stack->Parameters.DeviceIoControl.IoControlCode;

    switch (Code)
    {
        case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
        {
            PHID_DESCRIPTOR Desc = Irp->UserBuffer;

            if (OutLength < sizeof(HID_DESCRIPTOR))
                return HidI2cComplete(Irp, STATUS_BUFFER_TOO_SMALL, 0);

            RtlZeroMemory(Desc, sizeof(*Desc));
            Desc->bLength = sizeof(HID_DESCRIPTOR);
            Desc->bDescriptorType = HID_HID_DESCRIPTOR_TYPE;
            Desc->bcdHID = 0x0100;
            Desc->bNumDescriptors = 1;
            Desc->DescriptorList[0].bReportType = HID_REPORT_DESCRIPTOR_TYPE;
            Desc->DescriptorList[0].wReportLength = (USHORT)(Dev->Tp.Active ? TpMouseReportDescriptorLength
                                                                           : Dev->ReportDescLength);
            return HidI2cComplete(Irp, STATUS_SUCCESS, sizeof(HID_DESCRIPTOR));
        }

        case IOCTL_HID_GET_REPORT_DESCRIPTOR:
        {
            const UCHAR *Src = Dev->Tp.Active ? TpMouseReportDescriptor : Dev->ReportDesc;
            ULONG Length = Dev->Tp.Active ? TpMouseReportDescriptorLength : Dev->ReportDescLength;

            if (!Src)
                return HidI2cComplete(Irp, STATUS_DEVICE_NOT_READY, 0);
            if (OutLength < Length)
                return HidI2cComplete(Irp, STATUS_BUFFER_TOO_SMALL, 0);

            RtlCopyMemory(Irp->UserBuffer, Src, Length);
            return HidI2cComplete(Irp, STATUS_SUCCESS, Length);
        }

        case IOCTL_HID_GET_DEVICE_ATTRIBUTES:
        {
            PHID_DEVICE_ATTRIBUTES Attr = Irp->UserBuffer;

            if (OutLength < sizeof(HID_DEVICE_ATTRIBUTES))
                return HidI2cComplete(Irp, STATUS_BUFFER_TOO_SMALL, 0);

            RtlZeroMemory(Attr, sizeof(*Attr));
            Attr->Size = sizeof(HID_DEVICE_ATTRIBUTES);
            Attr->VendorID = Dev->Desc.wVendorID;
            Attr->ProductID = Dev->Desc.wProductID;
            Attr->VersionNumber = Dev->Desc.wVersionID;
            return HidI2cComplete(Irp, STATUS_SUCCESS, sizeof(HID_DEVICE_ATTRIBUTES));
        }

        case IOCTL_HID_READ_REPORT:
            return HidI2cReadReport(Dev, Irp);

        case IOCTL_HID_WRITE_REPORT:
        case IOCTL_HID_GET_FEATURE:
        case IOCTL_HID_SET_FEATURE:
        case IOCTL_HID_GET_INPUT_REPORT:
        case IOCTL_HID_SET_OUTPUT_REPORT:
            if (!Dev->Started)
                return HidI2cComplete(Irp, STATUS_DEVICE_NOT_READY, 0);
            return HidI2cXfer(Dev, Irp, Code);

        case IOCTL_HID_ACTIVATE_DEVICE:
        case IOCTL_HID_DEACTIVATE_DEVICE:
            return HidI2cComplete(Irp, STATUS_SUCCESS, 0);

        default:
            return HidI2cComplete(Irp, STATUS_NOT_SUPPORTED, 0);
    }
}

static
NTSTATUS
NTAPI
HidI2cSyncCompletion(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_opt_ PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);

    KeSetEvent(Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static
NTSTATUS
HidI2cForwardAndWait(PHIDI2C_DEVICE Dev, PIRP Irp)
{
    KEVENT Event;
    NTSTATUS Status;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, HidI2cSyncCompletion, &Event, TRUE, TRUE, TRUE);

    Status = IoCallDriver(Dev->Lower, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = Irp->IoStatus.Status;
    }
    return Status;
}

static
NTSTATUS
NTAPI
HidI2cPnp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PHIDI2C_DEVICE Dev = HIDI2C_EXT(DeviceObject);
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;

    switch (Stack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
            Status = HidI2cForwardAndWait(Dev, Irp);
            if (NT_SUCCESS(Status))
                Status = HidI2cStart(Dev);
            return HidI2cComplete(Irp, Status, 0);

        case IRP_MN_STOP_DEVICE:
            HidI2cStop(Dev);
            Status = HidI2cForwardAndWait(Dev, Irp);
            return HidI2cComplete(Irp, Status, 0);

        case IRP_MN_SURPRISE_REMOVAL:
        case IRP_MN_REMOVE_DEVICE:
            HidI2cStop(Dev);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_QUERY_STOP_DEVICE:
        case IRP_MN_QUERY_REMOVE_DEVICE:
        case IRP_MN_CANCEL_STOP_DEVICE:
        case IRP_MN_CANCEL_REMOVE_DEVICE:
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        default:
            break;
    }

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Dev->Lower, Irp);
}

static
NTSTATUS
NTAPI
HidI2cPower(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PHIDI2C_DEVICE Dev = HIDI2C_EXT(DeviceObject);

    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(Dev->Lower, Irp);
}

static
NTSTATUS
NTAPI
HidI2cPassThrough(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PHIDI2C_DEVICE Dev = HIDI2C_EXT(DeviceObject);

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Dev->Lower, Irp);
}

static
NTSTATUS
NTAPI
HidI2cCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    return HidI2cComplete(Irp, STATUS_SUCCESS, 0);
}

static
NTSTATUS
NTAPI
HidI2cAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT FunctionalDeviceObject)
{
    PHID_DEVICE_EXTENSION HidExt = FunctionalDeviceObject->DeviceExtension;
    PHIDI2C_DEVICE Dev = HidExt->MiniDeviceExtension;

    UNREFERENCED_PARAMETER(DriverObject);

    RtlZeroMemory(Dev, sizeof(*Dev));
    Dev->Self = FunctionalDeviceObject;
    Dev->Lower = HidExt->NextDeviceObject;
    Dev->Pdo = HidExt->PhysicalDeviceObject;
    KeInitializeSpinLock(&Dev->QueueLock);
    InitializeListHead(&Dev->ReadQueue);
    KeInitializeEvent(&Dev->StopEvent, NotificationEvent, FALSE);
    return STATUS_SUCCESS;
}

static
VOID
NTAPI
HidI2cUnload(_In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
    DwI2cCleanup();
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    HID_MINIDRIVER_REGISTRATION Registration;

    DwI2cInitialize();

    DriverObject->MajorFunction[IRP_MJ_CREATE] = HidI2cCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = HidI2cCreateClose;
    DriverObject->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = HidI2cInternalIoctl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = HidI2cPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = HidI2cPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = HidI2cPassThrough;
    DriverObject->DriverExtension->AddDevice = HidI2cAddDevice;
    DriverObject->DriverUnload = HidI2cUnload;

    RtlZeroMemory(&Registration, sizeof(Registration));
    Registration.Revision = HID_REVISION;
    Registration.DriverObject = DriverObject;
    Registration.RegistryPath = RegistryPath;
    Registration.DeviceExtensionSize = sizeof(HIDI2C_DEVICE);
    Registration.DevicesArePolled = FALSE;

    return HidRegisterMinidriver(&Registration);
}
