/*
 * PROJECT:     NocturnalOS USB xHCI Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Diagnostic log ring and its control device
 * COPYRIGHT:   Copyright 2026 nasralvchugun
 */

#include "usbxhci.h"

static UNICODE_STRING XhciDiagDeviceName = RTL_CONSTANT_STRING(L"\\Device\\NocturnalXhciDiag");
static UNICODE_STRING XhciDiagLinkName = RTL_CONSTANT_STRING(L"\\DosDevices\\NocturnalXhciDiag");
static KSPIN_LOCK XhciDiagLock;
static XHCI_DIAG_RECORD XhciDiagRing[XHCI_DIAG_MAX_RECORDS];
static ULONGLONG XhciDiagLastSequence;
static ULONG XhciDiagCount;
static volatile LONG XhciDiagReady;
static PDEVICE_OBJECT XhciDiagDeviceObject;

static
SIZE_T
XhciDiagStringLength(
    _In_z_ PCSTR Text)
{
    SIZE_T Length = 0;
    while (Text[Length] != '\0')
        Length++;
    return Length;
}

static
BOOLEAN
XhciDiagContains(
    _In_z_ PCSTR Text,
    _In_z_ PCSTR Needle)
{
    SIZE_T TextLength = XhciDiagStringLength(Text);
    SIZE_T NeedleLength = XhciDiagStringLength(Needle);
    SIZE_T i;
    SIZE_T j;

    if (NeedleLength == 0 || TextLength < NeedleLength)
        return FALSE;

    for (i = 0; i <= TextLength - NeedleLength; i++)
    {
        for (j = 0; j < NeedleLength; j++)
        {
            CHAR A = Text[i + j];
            CHAR B = Needle[j];

            if (A >= 'A' && A <= 'Z')
                A = (CHAR)(A + ('a' - 'A'));
            if (B >= 'A' && B <= 'Z')
                B = (CHAR)(B + ('a' - 'A'));
            if (A != B)
                break;
        }
        if (j == NeedleLength)
            return TRUE;
    }
    return FALSE;
}

static
ULONG
XhciDiagClassifyLevel(
    _In_ ULONG Level,
    _In_z_ PCSTR Text)
{
    if (Level == XHCI_DIAG_LEVEL_INFO &&
        (XhciDiagContains(Text, "failed") ||
         XhciDiagContains(Text, "error") ||
         XhciDiagContains(Text, "timed out") ||
         XhciDiagContains(Text, "cannot") ||
         XhciDiagContains(Text, "bad ") ||
         XhciDiagContains(Text, "unsupported") ||
         XhciDiagContains(Text, "not enabled") ||
         XhciDiagContains(Text, "not running") ||
         XhciDiagContains(Text, "not supported") ||
         XhciDiagContains(Text, "not implemented") ||
         XhciDiagContains(Text, "did not") ||
         XhciDiagContains(Text, "no interrupt") ||
         XhciDiagContains(Text, "not found") ||
         XhciDiagContains(Text, "no memory") ||
         XhciDiagContains(Text, "stray")))
        return XHCI_DIAG_LEVEL_ERROR;

    return Level;
}

VOID
XhciDiagPrint(
    _In_ ULONG Category,
    _In_ ULONG Level,
    _In_z_ PCSTR Format,
    ...)
{
    CHAR Text[XHCI_DIAG_TEXT_BYTES];
    va_list Args;
    NTSTATUS FormatStatus;
    KIRQL OldIrql;
    LARGE_INTEGER TickCount;
    ULONG TickMs;
    ULONG Index;
    PXHCI_DIAG_RECORD Record;

    Text[0] = '\0';
    va_start(Args, Format);
    FormatStatus = RtlStringCbVPrintfA(Text, sizeof(Text), Format, Args);
    va_end(Args);
    if (!NT_SUCCESS(FormatStatus))
        Text[sizeof(Text) - 1] = '\0';

    Level = XhciDiagClassifyLevel(Level, Text);
    KeQueryTickCount(&TickCount);
    TickMs = (ULONG)((TickCount.QuadPart * KeQueryTimeIncrement()) / 10000);

    if (InterlockedCompareExchange(&XhciDiagReady, 0, 0) == 0)
    {
        DbgPrint("%s", Text);
        return;
    }

    KeAcquireSpinLock(&XhciDiagLock, &OldIrql);
    XhciDiagLastSequence++;
    Index = (ULONG)((XhciDiagLastSequence - 1) % XHCI_DIAG_MAX_RECORDS);
    Record = &XhciDiagRing[Index];
    RtlZeroMemory(Record, sizeof(*Record));
    Record->Sequence = XhciDiagLastSequence;
    Record->TickMs = TickMs;
    Record->Category = Category;
    Record->Level = Level;
    RtlStringCbCopyA(Record->Text, sizeof(Record->Text), Text);
    Record->Length = (ULONG)XhciDiagStringLength(Record->Text);
    if (XhciDiagCount < XHCI_DIAG_MAX_RECORDS)
        XhciDiagCount++;
    KeReleaseSpinLock(&XhciDiagLock, OldIrql);

    if (Level != XHCI_DIAG_LEVEL_TRACE)
        DbgPrint("%s", Text);
}

NTSTATUS
XhciDiagInitialize(
    _In_ PDRIVER_OBJECT DriverObject)
{
    NTSTATUS Status;
    PDEVICE_OBJECT DeviceObject = NULL;

    KeInitializeSpinLock(&XhciDiagLock);
    RtlZeroMemory(XhciDiagRing, sizeof(XhciDiagRing));
    XhciDiagLastSequence = 0;
    XhciDiagCount = 0;
    InterlockedExchange(&XhciDiagReady, 1);

    Status = IoCreateDevice(DriverObject,
                            0,
                            &XhciDiagDeviceName,
                            FILE_DEVICE_UNKNOWN,
                            FILE_DEVICE_SECURE_OPEN,
                            FALSE,
                            &DeviceObject);
    if (!NT_SUCCESS(Status))
        return Status;

    XhciDiagDeviceObject = DeviceObject;
    Status = IoCreateSymbolicLink(&XhciDiagLinkName, &XhciDiagDeviceName);
    if (!NT_SUCCESS(Status))
    {
        XhciDiagDeviceObject = NULL;
        IoDeleteDevice(DeviceObject);
        return Status;
    }

    DeviceObject->Flags |= DO_BUFFERED_IO;
    DeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

VOID
XhciDiagUninitialize(VOID)
{
    InterlockedExchange(&XhciDiagReady, 0);
    if (XhciDiagDeviceObject)
    {
        IoDeleteSymbolicLink(&XhciDiagLinkName);
        IoDeleteDevice(XhciDiagDeviceObject);
        XhciDiagDeviceObject = NULL;
    }
}

BOOLEAN
XhciDiagIsDeviceObject(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    return DeviceObject != NULL && DeviceObject == XhciDiagDeviceObject;
}

static
NTSTATUS
XhciDiagReadLogs(
    _In_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IoStack)
{
    ULONG OutputLength = IoStack->Parameters.DeviceIoControl.OutputBufferLength;
    ULONG HeaderLength = FIELD_OFFSET(XHCI_DIAG_SNAPSHOT, Records);
    ULONG Capacity;
    ULONG Count;
    ULONG i;
    ULONGLONG FirstSequence;
    KIRQL OldIrql;
    PXHCI_DIAG_SNAPSHOT Snapshot;

    if (Irp->AssociatedIrp.SystemBuffer == NULL || OutputLength < HeaderLength)
        return XhciCompleteIrp(Irp, STATUS_BUFFER_TOO_SMALL, 0);

    Capacity = (OutputLength - HeaderLength) / sizeof(XHCI_DIAG_RECORD);
    if (Capacity > XHCI_DIAG_MAX_RECORDS)
        Capacity = XHCI_DIAG_MAX_RECORDS;

    Snapshot = Irp->AssociatedIrp.SystemBuffer;
    Snapshot->Count = 0;
    Snapshot->Capacity = Capacity;

    KeAcquireSpinLock(&XhciDiagLock, &OldIrql);
    Count = min(XhciDiagCount, Capacity);
    FirstSequence = XhciDiagLastSequence - Count + 1;
    for (i = 0; i < Count; i++)
    {
        ULONGLONG Sequence = FirstSequence + i;
        ULONG Index = (ULONG)((Sequence - 1) % XHCI_DIAG_MAX_RECORDS);
        PXHCI_DIAG_RECORD Source = &XhciDiagRing[Index];

        if (Source->Sequence == Sequence)
            RtlCopyMemory(&Snapshot->Records[i], Source, sizeof(*Source));
        else
            RtlZeroMemory(&Snapshot->Records[i], sizeof(Snapshot->Records[i]));
    }
    Snapshot->Count = Count;
    KeReleaseSpinLock(&XhciDiagLock, OldIrql);

    return XhciCompleteIrp(Irp,
                           STATUS_SUCCESS,
                           HeaderLength + Count * sizeof(XHCI_DIAG_RECORD));
}

NTSTATUS
XhciDiagDispatch(
    _In_ PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);

    switch (IoStack->MajorFunction)
    {
        case IRP_MJ_CREATE:
        case IRP_MJ_CLOSE:
        case IRP_MJ_CLEANUP:
            return XhciCompleteIrp(Irp, STATUS_SUCCESS, 0);

        case IRP_MJ_DEVICE_CONTROL:
            if (IoStack->Parameters.DeviceIoControl.IoControlCode == XHCI_DIAG_IOCTL_GET_LOGS)
                return XhciDiagReadLogs(Irp, IoStack);
            return XhciCompleteIrp(Irp, STATUS_INVALID_DEVICE_REQUEST, 0);

        default:
            return XhciCompleteIrp(Irp, STATUS_NOT_SUPPORTED, 0);
    }
}
