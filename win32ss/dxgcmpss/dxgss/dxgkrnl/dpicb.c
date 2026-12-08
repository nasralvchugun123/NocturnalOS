/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Display port interface: the DXGKRNL_INTERFACE services of a miniport
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "dpi.h"

#define NDEBUG
#include <debug.h>

/*
 * The callbacks a miniport gets in DxgkDdiStartDevice. The DeviceHandle in
 * the interface is the DPI_ADAPTER. What needs the video memory manager, the
 * VidPN manager or GPU virtual addressing reports so in the log, once per
 * callback, and fails the way the WDDM contract allows.
 */

#define DpiLogOnce(...)                 \
    do                                  \
    {                                   \
        static BOOLEAN Logged;          \
        if (!Logged)                    \
        {                               \
            Logged = TRUE;              \
            DPRINT1(__VA_ARGS__);       \
        }                               \
    } while (0)

/* ACPI ***********************************************************************/

static
NTSTATUS
APIENTRY
DpiCbEvalAcpiMethod(
    _In_ HANDLE DeviceHandle,
    _In_ ULONG DeviceUid,
    _In_reads_bytes_(AcpiInputSize) PACPI_EVAL_INPUT_BUFFER_COMPLEX AcpiInputBuffer,
    _In_ ULONG AcpiInputSize,
    _Out_writes_bytes_(AcpiOutputSize) PACPI_EVAL_OUTPUT_BUFFER AcpiOutputBuffer,
    _In_ ULONG AcpiOutputSize)
{
    PDPI_ADAPTER Adapter = DpiAdapterFromHandle(DeviceHandle);
    IO_STATUS_BLOCK IoStatus;
    KEVENT Event;
    PIRP Irp;
    NTSTATUS Status;
    CHAR Name[5];

    PAGED_CODE();

    if (!Adapter || !AcpiInputBuffer || AcpiInputSize < sizeof(ACPI_EVAL_INPUT_BUFFER_COMPLEX))
        return STATUS_INVALID_PARAMETER;

    RtlCopyMemory(Name, AcpiInputBuffer->MethodName, 4);
    Name[4] = ANSI_NULL;

    /* The methods of the child devices live in their own ACPI nodes */
    if (DeviceUid != DISPLAY_ADAPTER_HW_ID)
    {
        DPRINT1("DXGK: ACPI %s on child %lx is not supported\n", Name, DeviceUid);
        return STATUS_NOT_SUPPORTED;
    }

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(IOCTL_ACPI_EVAL_METHOD,
                                        Adapter->LowerDevice,
                                        AcpiInputBuffer,
                                        AcpiInputSize,
                                        AcpiOutputBuffer,
                                        AcpiOutputSize,
                                        FALSE,
                                        &Event,
                                        &IoStatus);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = IoCallDriver(Adapter->LowerDevice, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    DPRINT1("DXGK: ACPI %s on the adapter: 0x%lx\n", Name, Status);
    return Status;
}

/* DEVICE *********************************************************************/

static
NTSTATUS
APIENTRY
DpiCbGetDeviceInformation(
    _In_ HANDLE DeviceHandle,
    _Out_ PDXGK_DEVICE_INFO DeviceInfo)
{
    PDPI_ADAPTER Adapter = DpiAdapterFromHandle(DeviceHandle);
    PPHYSICAL_MEMORY_RANGE Ranges;
    ULONGLONG Total = 0, Highest = 0, End;
    ULONG i;

    PAGED_CODE();

    if (!Adapter || !DeviceInfo)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(DeviceInfo, sizeof(*DeviceInfo));
    DeviceInfo->MiniportDeviceContext = Adapter->MiniportContext;
    DeviceInfo->PhysicalDeviceObject = Adapter->Pdo;
    DeviceInfo->DeviceRegistryPath = Adapter->DeviceRegistryPath;
    DeviceInfo->TranslatedResourceList = Adapter->TranslatedResources;
    DeviceInfo->DockingState = DockStateUnsupported;

    Ranges = MmGetPhysicalMemoryRanges();
    if (Ranges)
    {
        for (i = 0; Ranges[i].NumberOfBytes.QuadPart; i++)
        {
            Total += Ranges[i].NumberOfBytes.QuadPart;
            End = Ranges[i].BaseAddress.QuadPart + Ranges[i].NumberOfBytes.QuadPart;
            if (End > Highest)
                Highest = End;
        }
        ExFreePool(Ranges);
    }

    DeviceInfo->SystemMemorySize.QuadPart = Total;
    DeviceInfo->HighestPhysicalAddress.QuadPart = Highest ? Highest - 1 : 0;
    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
DpiCbIndicateChildStatus(
    _In_ HANDLE DeviceHandle,
    _In_ PDXGK_CHILD_STATUS ChildStatus)
{
    PDPI_ADAPTER Adapter = DpiAdapterFromHandle(DeviceHandle);

    if (!Adapter || !ChildStatus)
        return STATUS_INVALID_PARAMETER;

    DPRINT1("DXGK: adapter %p, child %lx: status type %d\n",
            Adapter, ChildStatus->ChildUid, ChildStatus->Type);
    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
DpiCbMapMemory(
    _In_ HANDLE DeviceHandle,
    _In_ PHYSICAL_ADDRESS TranslatedAddress,
    _In_ ULONG Length,
    _In_ BOOLEAN InIoSpace,
    _In_ BOOLEAN MapToUserMode,
    _In_ MEMORY_CACHING_TYPE CacheType,
    _Outptr_ PVOID *VirtualAddress)
{
    PDPI_ADAPTER Adapter = DpiAdapterFromHandle(DeviceHandle);
    PDPI_MAPPING Mapping;
    KIRQL OldIrql;

    if (!Adapter || !VirtualAddress || !Length)
        return STATUS_INVALID_PARAMETER;

    *VirtualAddress = NULL;

    if (MapToUserMode)
    {
        DPRINT1("DXGK: a user mode mapping of %I64x is not supported\n", TranslatedAddress.QuadPart);
        return STATUS_NOT_SUPPORTED;
    }

    /* Ports are addressed as they are */
    if (InIoSpace)
    {
        *VirtualAddress = (PVOID)(ULONG_PTR)TranslatedAddress.QuadPart;
        return STATUS_SUCCESS;
    }

    Mapping = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Mapping), DXGK_TAG_DPI_MAP);
    if (!Mapping)
        return STATUS_INSUFFICIENT_RESOURCES;

    Mapping->VirtualAddress = MmMapIoSpace(TranslatedAddress, Length, CacheType);
    if (!Mapping->VirtualAddress)
    {
        DPRINT1("DXGK: cannot map %I64x, %lx bytes\n", TranslatedAddress.QuadPart, Length);
        ExFreePoolWithTag(Mapping, DXGK_TAG_DPI_MAP);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Mapping->Length = Length;

    KeAcquireSpinLock(&Adapter->MappingLock, &OldIrql);
    InsertTailList(&Adapter->MappingList, &Mapping->Link);
    KeReleaseSpinLock(&Adapter->MappingLock, OldIrql);

    DPRINT1("DXGK: mapped %I64x, %lx bytes, cache %d at %p\n",
            TranslatedAddress.QuadPart, Length, CacheType, Mapping->VirtualAddress);
    *VirtualAddress = Mapping->VirtualAddress;
    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
DpiCbUnmapMemory(
    _In_ HANDLE DeviceHandle,
    _In_ PVOID VirtualAddress)
{
    PDPI_ADAPTER Adapter = DpiAdapterFromHandle(DeviceHandle);
    PDPI_MAPPING Mapping = NULL;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    if (!Adapter)
        return STATUS_INVALID_PARAMETER;

    KeAcquireSpinLock(&Adapter->MappingLock, &OldIrql);
    for (Entry = Adapter->MappingList.Flink; Entry != &Adapter->MappingList; Entry = Entry->Flink)
    {
        if (CONTAINING_RECORD(Entry, DPI_MAPPING, Link)->VirtualAddress == VirtualAddress)
        {
            Mapping = CONTAINING_RECORD(Entry, DPI_MAPPING, Link);
            RemoveEntryList(&Mapping->Link);
            break;
        }
    }
    KeReleaseSpinLock(&Adapter->MappingLock, OldIrql);

    /* What is not in the list was a port range, never mapped */
    if (!Mapping)
        return STATUS_SUCCESS;

    MmUnmapIoSpace(Mapping->VirtualAddress, Mapping->Length);
    ExFreePoolWithTag(Mapping, DXGK_TAG_DPI_MAP);
    return STATUS_SUCCESS;
}

/* What the miniport left mapped when it stopped */
VOID
DpiUnmapAllMemory(
    _In_ PDPI_ADAPTER Adapter)
{
    PDPI_MAPPING Mapping;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    for (;;)
    {
        KeAcquireSpinLock(&Adapter->MappingLock, &OldIrql);
        if (IsListEmpty(&Adapter->MappingList))
        {
            KeReleaseSpinLock(&Adapter->MappingLock, OldIrql);
            return;
        }
        Entry = RemoveHeadList(&Adapter->MappingList);
        KeReleaseSpinLock(&Adapter->MappingLock, OldIrql);

        Mapping = CONTAINING_RECORD(Entry, DPI_MAPPING, Link);
        MmUnmapIoSpace(Mapping->VirtualAddress, Mapping->Length);
        ExFreePoolWithTag(Mapping, DXGK_TAG_DPI_MAP);
    }
}

static
BOOLEAN
APIENTRY
DpiCbQueueDpc(
    _In_ HANDLE DeviceHandle)
{
    PDPI_ADAPTER Adapter = DpiAdapterFromHandle(DeviceHandle);

    if (!Adapter)
        return FALSE;
    return KeInsertQueueDpc(&Adapter->Dpc, NULL, NULL);
}

/* SERVICES *******************************************************************/

static
VOID
NTAPI
DpiInterfaceNoReference(
    _In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
}

/* Timeouts are kept as positive intervals in 100 ns units */
static
LONGLONG
DpiIntervalOf(
    _In_ const LARGE_INTEGER *Value)
{
    return (Value->QuadPart < 0) ? -Value->QuadPart : Value->QuadPart;
}

static
LONGLONG
DpiTimedOperationRemaining(
    _In_ const DXGK_TIMED_OPERATION *Op)
{
    return Op->Timeout.QuadPart - (LONGLONG)(KeQueryInterruptTime() - Op->StartTick.QuadPart);
}

static
NTSTATUS
NTAPI
DpiTimedOperationStart(
    _Out_ DXGK_TIMED_OPERATION *Op,
    _In_ const LARGE_INTEGER *Timeout,
    _In_ BOOLEAN OsHandled)
{
    LONGLONG Interval;

    if (!Op || !Timeout)
        return STATUS_INVALID_PARAMETER;

    Interval = DpiIntervalOf(Timeout);
    if (!Interval || Interval > DXGK_TIMED_OPERATION_TIMEOUT_MAX_SECONDS * 10000000LL)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(Op, sizeof(*Op));
    Op->Size = sizeof(*Op);
    Op->OwnerTag = (ULONG_PTR)KeGetCurrentThread();
    Op->OsHandled = OsHandled;
    Op->Timeout.QuadPart = Interval;
    Op->StartTick.QuadPart = KeQueryInterruptTime();
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
DpiTimedOperationDelay(
    _Inout_ DXGK_TIMED_OPERATION *Op,
    _In_ KPROCESSOR_MODE WaitMode,
    _In_ BOOLEAN Alertable,
    _In_opt_ const LARGE_INTEGER *Interval)
{
    LONGLONG Remaining, Wait;
    BOOLEAN Bounded;
    LARGE_INTEGER Due;
    NTSTATUS Status;

    if (!Op || Op->OwnerTag != (ULONG_PTR)KeGetCurrentThread())
        return STATUS_INVALID_PARAMETER;

    Remaining = DpiTimedOperationRemaining(Op);
    if (Remaining <= 0)
    {
        Op->TimeoutTriggered = TRUE;
        return STATUS_TIMEOUT;
    }

    Wait = Interval ? DpiIntervalOf(Interval) : Remaining;
    Bounded = (Wait >= Remaining);
    if (Bounded)
        Wait = Remaining;

    Due.QuadPart = -Wait;
    Status = KeDelayExecutionThread(WaitMode, Alertable, &Due);
    if (Status == STATUS_SUCCESS && Bounded)
    {
        Op->TimeoutTriggered = TRUE;
        if (Op->OsHandled)
            DPRINT1("DXGK: a timed operation of the miniport ran out\n");
        return STATUS_TIMEOUT;
    }

    return Status;
}

static
NTSTATUS
NTAPI
DpiTimedOperationWait(
    _Inout_ DXGK_TIMED_OPERATION *Op,
    _In_ PVOID Object,
    _In_ KWAIT_REASON WaitReason,
    _In_ KPROCESSOR_MODE WaitMode,
    _In_ BOOLEAN Alertable,
    _In_opt_ const LARGE_INTEGER *Timeout)
{
    LONGLONG Remaining, Wait;
    BOOLEAN Bounded;
    LARGE_INTEGER Due;
    NTSTATUS Status;

    if (!Op || !Object || Op->OwnerTag != (ULONG_PTR)KeGetCurrentThread())
        return STATUS_INVALID_PARAMETER;

    Remaining = DpiTimedOperationRemaining(Op);
    if (Remaining <= 0)
    {
        Op->TimeoutTriggered = TRUE;
        return STATUS_TIMEOUT;
    }

    Wait = Timeout ? DpiIntervalOf(Timeout) : Remaining;
    Bounded = (Wait >= Remaining);
    if (Bounded)
        Wait = Remaining;

    Due.QuadPart = -Wait;
    Status = KeWaitForSingleObject(Object, WaitReason, WaitMode, Alertable, &Due);
    if (Status == STATUS_TIMEOUT && Bounded)
    {
        Op->TimeoutTriggered = TRUE;
        if (Op->OsHandled)
            DPRINT1("DXGK: a timed wait of the miniport ran out\n");
    }

    return Status;
}

/* A debug report is written to the kernel log */
typedef struct _DPI_DEBUG_REPORT
{
    ULONG Code;
    ULONG_PTR Arg[4];
    ULONG SecondaryBytes;
} DPI_DEBUG_REPORT, *PDPI_DEBUG_REPORT;

static
DXGK_DEBUG_REPORT_HANDLE
NTAPI
DpiDebugReportCreate(
    _In_ HANDLE DeviceHandle,
    _In_ ULONG Code,
    _In_ ULONG_PTR Arg1,
    _In_ ULONG_PTR Arg2,
    _In_ ULONG_PTR Arg3,
    _In_ ULONG_PTR Arg4)
{
    PDPI_DEBUG_REPORT Report;

    UNREFERENCED_PARAMETER(DeviceHandle);

    Report = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Report), DXGK_TAG_DPI);
    if (!Report)
        return NULL;

    Report->Code = Code;
    Report->Arg[0] = Arg1;
    Report->Arg[1] = Arg2;
    Report->Arg[2] = Arg3;
    Report->Arg[3] = Arg4;
    Report->SecondaryBytes = 0;
    return (DXGK_DEBUG_REPORT_HANDLE)Report;
}

static
BOOLEAN
NTAPI
DpiDebugReportSecondaryData(
    _Inout_ DXGK_DEBUG_REPORT_HANDLE Handle,
    _In_reads_bytes_(DataSize) PVOID Data,
    _In_ ULONG DataSize)
{
    PDPI_DEBUG_REPORT Report = (PDPI_DEBUG_REPORT)Handle;

    UNREFERENCED_PARAMETER(Data);

    if (!Report || Report->SecondaryBytes + DataSize > DXGK_DEBUG_REPORT_MAX_SIZE)
        return FALSE;

    Report->SecondaryBytes += DataSize;
    return TRUE;
}

static
VOID
NTAPI
DpiDebugReportComplete(
    _Inout_ DXGK_DEBUG_REPORT_HANDLE Handle)
{
    PDPI_DEBUG_REPORT Report = (PDPI_DEBUG_REPORT)Handle;

    if (!Report)
        return;

    DPRINT1("DXGK: miniport debug report %lx (%p, %p, %p, %p), %lu bytes of data\n",
            Report->Code, (PVOID)Report->Arg[0], (PVOID)Report->Arg[1],
            (PVOID)Report->Arg[2], (PVOID)Report->Arg[3], Report->SecondaryBytes);
    ExFreePoolWithTag(Report, DXGK_TAG_DPI);
}

static
NTSTATUS
APIENTRY
DpiCbQueryServices(
    _In_ HANDLE DeviceHandle,
    _In_ DXGK_SERVICES ServicesType,
    _Inout_ PINTERFACE Interface)
{
    PDPI_ADAPTER Adapter = DpiAdapterFromHandle(DeviceHandle);

    if (!Adapter || !Interface)
        return STATUS_INVALID_PARAMETER;

    switch (ServicesType)
    {
        case DxgkServicesTimedOperation:
        {
            PDXGK_TIMED_OPERATION_INTERFACE Timed = (PDXGK_TIMED_OPERATION_INTERFACE)Interface;

            if (Interface->Size < sizeof(*Timed) ||
                Interface->Version != DXGK_TIMED_OPERATION_INTERFACE_VERSION_1)
            {
                return STATUS_NOT_SUPPORTED;
            }

            Timed->Size = sizeof(*Timed);
            Timed->Version = DXGK_TIMED_OPERATION_INTERFACE_VERSION_1;
            Timed->Context = Adapter;
            Timed->InterfaceReference = DpiInterfaceNoReference;
            Timed->InterfaceDereference = DpiInterfaceNoReference;
            Timed->TimedOperationStart = DpiTimedOperationStart;
            Timed->TimedOperationDelay = DpiTimedOperationDelay;
            Timed->TimedOperationWaitForSingleObject = DpiTimedOperationWait;
            return STATUS_SUCCESS;
        }

        case DxgkServicesDebugReport:
        {
            PDXGK_DEBUG_REPORT_INTERFACE Report = (PDXGK_DEBUG_REPORT_INTERFACE)Interface;

            if (Interface->Size < sizeof(*Report) ||
                Interface->Version != DXGK_DEBUG_REPORT_INTERFACE_VERSION_1)
            {
                return STATUS_NOT_SUPPORTED;
            }

            Report->Size = sizeof(*Report);
            Report->Version = DXGK_DEBUG_REPORT_INTERFACE_VERSION_1;
            Report->Context = Adapter;
            Report->InterfaceReference = DpiInterfaceNoReference;
            Report->InterfaceDereference = DpiInterfaceNoReference;
            Report->DbgReportCreate = DpiDebugReportCreate;
            Report->DbgReportSecondaryData = DpiDebugReportSecondaryData;
            Report->DbgReportComplete = DpiDebugReportComplete;
            return STATUS_SUCCESS;
        }

        default:
            DPRINT1("DXGK: service %d is not provided\n", ServicesType);
            return STATUS_NOT_SUPPORTED;
    }
}

/* CONFIGURATION SPACE ********************************************************/

static
NTSTATUS
APIENTRY
DpiCbReadDeviceSpace(
    _In_ HANDLE DeviceHandle,
    _In_ ULONG DataType,
    _Out_writes_bytes_to_(Length, *BytesRead) PVOID Buffer,
    _In_ ULONG Offset,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead)
{
    PDPI_ADAPTER Adapter = DpiAdapterFromHandle(DeviceHandle);

    if (!Adapter || !Buffer || !BytesRead)
        return STATUS_INVALID_PARAMETER;

    *BytesRead = 0;

    if (DataType != DXGK_WHICHSPACE_CONFIG && DataType != DXGK_WHICHSPACE_ROM)
    {
        DPRINT1("DXGK: device space %lx is not readable\n", DataType);
        return STATUS_NOT_SUPPORTED;
    }
    if (!Adapter->HasBusInterface)
        return STATUS_NOT_SUPPORTED;

    *BytesRead = Adapter->Bus.GetBusData(Adapter->Bus.Context, DataType, Buffer, Offset, Length);
    if (*BytesRead != Length)
    {
        DPRINT1("DXGK: read of space %lx at %lx: %lu of %lu bytes\n",
                DataType, Offset, *BytesRead, Length);
        return STATUS_UNSUCCESSFUL;
    }

    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
DpiCbWriteDeviceSpace(
    _In_ HANDLE DeviceHandle,
    _In_ ULONG DataType,
    _In_reads_bytes_(Length) PVOID Buffer,
    _In_ ULONG Offset,
    _In_ ULONG Length,
    _Out_ PULONG BytesWritten)
{
    PDPI_ADAPTER Adapter = DpiAdapterFromHandle(DeviceHandle);

    if (!Adapter || !Buffer || !BytesWritten)
        return STATUS_INVALID_PARAMETER;

    *BytesWritten = 0;

    if (DataType != DXGK_WHICHSPACE_CONFIG)
    {
        DPRINT1("DXGK: device space %lx is not writable\n", DataType);
        return STATUS_NOT_SUPPORTED;
    }
    if (!Adapter->HasBusInterface)
        return STATUS_NOT_SUPPORTED;

    *BytesWritten = Adapter->Bus.SetBusData(Adapter->Bus.Context, DataType, Buffer, Offset, Length);
    return (*BytesWritten == Length) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

static
NTSTATUS
APIENTRY
DpiCbIsDevicePresent(
    _In_ HANDLE DeviceHandle,
    _In_ PPCI_DEVICE_PRESENCE_PARAMETERS DevicePresenceParameters,
    _Out_ PBOOLEAN DevicePresent)
{
    PDPI_ADAPTER Adapter = DpiAdapterFromHandle(DeviceHandle);
    PCI_DEVICE_PRESENT_INTERFACE Present;
    NTSTATUS Status;

    PAGED_CODE();

    if (!Adapter || !DevicePresenceParameters || !DevicePresent)
        return STATUS_INVALID_PARAMETER;

    *DevicePresent = FALSE;

    RtlZeroMemory(&Present, sizeof(Present));
    Status = DpiQueryLowerInterface(Adapter,
                                    &GUID_PCI_DEVICE_PRESENT_INTERFACE,
                                    (PINTERFACE)&Present,
                                    sizeof(Present),
                                    PCI_DEVICE_PRESENT_INTERFACE_VERSION);
    if (!NT_SUCCESS(Status))
    {
        DpiLogOnce("DXGK: the bus answers no device presence queries (0x%lx)\n", Status);
        return STATUS_NOT_SUPPORTED;
    }

    if (Present.IsDevicePresentEx)
        *DevicePresent = Present.IsDevicePresentEx(Present.Context, DevicePresenceParameters);
    else
        Status = STATUS_NOT_SUPPORTED;

    if (Present.InterfaceDereference)
        Present.InterfaceDereference(Present.Context);
    return Status;
}

/* INTERRUPTS *****************************************************************/

static
NTSTATUS
APIENTRY
DpiCbSynchronizeExecution(
    _In_ HANDLE DeviceHandle,
    _In_ PKSYNCHRONIZE_ROUTINE SynchronizeRoutine,
    _In_ PVOID Context,
    _In_ ULONG MessageNumber,
    _Out_ PBOOLEAN ReturnValue)
{
    PDPI_ADAPTER Adapter = DpiAdapterFromHandle(DeviceHandle);
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(MessageNumber);

    if (!Adapter || !SynchronizeRoutine || !ReturnValue)
        return STATUS_INVALID_PARAMETER;

    if (Adapter->Interrupt)
    {
        *ReturnValue = KeSynchronizeExecution(Adapter->Interrupt, SynchronizeRoutine, Context);
        return STATUS_SUCCESS;
    }

    /* Without an interrupt object nothing runs at device level: keep everything out */
    KeRaiseIrql(HIGH_LEVEL, &OldIrql);
    KeAcquireSpinLockAtDpcLevel(&Adapter->InterruptLock);
    *ReturnValue = SynchronizeRoutine(Context);
    KeReleaseSpinLockFromDpcLevel(&Adapter->InterruptLock);
    KeLowerIrql(OldIrql);
    return STATUS_SUCCESS;
}

/* At device IRQL, from the interrupt routine of the miniport */
static
VOID
APIENTRY
DpiCbNotifyInterrupt(
    _In_ const HANDLE hAdapter,
    IN_CONST_PDXGKARGCB_NOTIFY_INTERRUPT_DATA pArgs)
{
    PDPI_ADAPTER Adapter = DpiAdapterFromHandle(hAdapter);
    ULONG Node;

    if (!Adapter || !pArgs)
        return;

    InterlockedIncrement(&Adapter->InterruptCount);

    switch (pArgs->InterruptType)
    {
        case DXGK_INTERRUPT_DMA_COMPLETED:
            Node = pArgs->DmaCompleted.NodeOrdinal;
            if (Node < DPI_MAX_NODES)
                InterlockedExchange(&Adapter->Node[Node].LastCompletedFence,
                                    (LONG)pArgs->DmaCompleted.SubmissionFenceId);
            break;

        case DXGK_INTERRUPT_DMA_PREEMPTED:
            Node = pArgs->DmaPreempted.NodeOrdinal;
            if (Node < DPI_MAX_NODES)
            {
                InterlockedExchange(&Adapter->Node[Node].LastPreemptedFence,
                                    (LONG)pArgs->DmaPreempted.PreemptionFenceId);
                InterlockedExchange(&Adapter->Node[Node].LastCompletedFence,
                                    (LONG)pArgs->DmaPreempted.LastCompletedFenceId);
            }
            break;

        case DXGK_INTERRUPT_DMA_FAULTED:
            Node = pArgs->DmaFaulted.NodeOrdinal;
            if (Node < DPI_MAX_NODES)
            {
                InterlockedExchange(&Adapter->Node[Node].LastFaultedFence,
                                    (LONG)pArgs->DmaFaulted.FaultedFenceId);
                InterlockedExchange(&Adapter->Node[Node].FaultStatus, pArgs->DmaFaulted.Status);
            }
            break;

        case DXGK_INTERRUPT_CRTC_VSYNC:
        case DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY:
        case DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2:
            InterlockedIncrement(&Adapter->VSyncCount);
            break;

        default:
            break;
    }
}

/* From the DPC routine of the miniport, after the interrupts above */
static
VOID
APIENTRY
DpiCbNotifyDpc(
    _In_ const HANDLE hAdapter)
{
    PDPI_ADAPTER Adapter = DpiAdapterFromHandle(hAdapter);
    ULONG Node;

    if (!Adapter)
        return;

    for (Node = 0; Node < DPI_MAX_NODES; Node++)
    {
        if (Adapter->Node[Node].FaultStatus)
        {
            DPRINT1("DXGK: adapter %p, node %lu faulted at fence %lu, status 0x%lx\n",
                    Adapter, Node, Adapter->Node[Node].LastFaultedFence,
                    Adapter->Node[Node].FaultStatus);
            InterlockedExchange(&Adapter->Node[Node].FaultStatus, 0);
        }
    }
}

/* HANDLES, VIDPN AND MONITORS ************************************************/

static
VOID*
APIENTRY
DpiCbGetHandleData(
    IN_CONST_PDXGKARGCB_GETHANDLEDATA pArgs)
{
    UNREFERENCED_PARAMETER(pArgs);
    DpiLogOnce("DXGK: DxgkCbGetHandleData without a video memory manager for the adapter\n");
    return NULL;
}

static
D3DKMT_HANDLE
APIENTRY
DpiCbGetHandleParent(
    _In_ D3DKMT_HANDLE hAllocation)
{
    UNREFERENCED_PARAMETER(hAllocation);
    DpiLogOnce("DXGK: DxgkCbGetHandleParent without a video memory manager for the adapter\n");
    return 0;
}

static
D3DKMT_HANDLE
APIENTRY
DpiCbEnumHandleChildren(
    IN_CONST_PDXGKARGCB_ENUMHANDLECHILDREN pArgs)
{
    UNREFERENCED_PARAMETER(pArgs);
    DpiLogOnce("DXGK: DxgkCbEnumHandleChildren without a video memory manager for the adapter\n");
    return 0;
}

static
NTSTATUS
APIENTRY
DpiCbQueryVidPnInterface(
    _In_ const D3DKMDT_HVIDPN hVidPn,
    _In_ const DXGK_VIDPN_INTERFACE_VERSION VidPnInterfaceVersion,
    _Outptr_ const DXGK_VIDPN_INTERFACE **ppVidPnInterface)
{
    UNREFERENCED_PARAMETER(hVidPn);

    if (ppVidPnInterface)
        *ppVidPnInterface = NULL;
    DpiLogOnce("DXGK: no VidPN manager yet, interface %d refused\n", VidPnInterfaceVersion);
    return STATUS_NOT_SUPPORTED;
}

static
NTSTATUS
APIENTRY
DpiCbQueryMonitorInterface(
    _In_ const HANDLE hAdapter,
    _In_ const DXGK_MONITOR_INTERFACE_VERSION MonitorInterfaceVersion,
    _Outptr_ const DXGK_MONITOR_INTERFACE **ppMonitorInterface)
{
    UNREFERENCED_PARAMETER(hAdapter);

    if (ppMonitorInterface)
        *ppMonitorInterface = NULL;
    DpiLogOnce("DXGK: no monitor manager yet, interface %d refused\n", MonitorInterfaceVersion);
    return STATUS_NOT_SUPPORTED;
}

static
NTSTATUS
APIENTRY
DpiCbGetCaptureAddress(
    _Inout_ PDXGKARGCB_GETCAPTUREADDRESS pArgs)
{
    UNREFERENCED_PARAMETER(pArgs);
    return STATUS_NOT_SUPPORTED;
}

static
VOID
APIENTRY
DpiCbLogEtwEvent(
    _In_ CONST LPCGUID EventGuid,
    _In_ UCHAR Type,
    _In_ USHORT EventBufferSize,
    _In_reads_bytes_(EventBufferSize) PVOID EventBuffer)
{
    /* No event tracing session listens */
    UNREFERENCED_PARAMETER(EventGuid);
    UNREFERENCED_PARAMETER(Type);
    UNREFERENCED_PARAMETER(EventBufferSize);
    UNREFERENCED_PARAMETER(EventBuffer);
}

/* Nothing is scheduled on the adapter by the port yet: access is already exclusive */
static
NTSTATUS
APIENTRY
DpiCbExcludeAdapterAccess(
    _In_ HANDLE DeviceHandle,
    _In_ ULONG Attributes,
    _In_ DXGKDDI_PROTECTED_CALLBACK DxgkProtectedCallback,
    _In_ PVOID ProtectedCallbackContext)
{
    PDPI_ADAPTER Adapter = DpiAdapterFromHandle(DeviceHandle);

    UNREFERENCED_PARAMETER(Attributes);

    if (!Adapter || !DxgkProtectedCallback)
        return STATUS_INVALID_PARAMETER;

    DxgkProtectedCallback(Adapter->MiniportContext, ProtectedCallbackContext, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

/* POWER AND DISPLAY OWNERSHIP ************************************************/

static
NTSTATUS
APIENTRY
DpiCbCreateContextAllocation(
    _Inout_ PDXGKARGCB_CREATECONTEXTALLOCATION pArgs)
{
    UNREFERENCED_PARAMETER(pArgs);
    DpiLogOnce("DXGK: DxgkCbCreateContextAllocation without a video memory manager\n");
    return STATUS_NOT_SUPPORTED;
}

static
NTSTATUS
APIENTRY
DpiCbDestroyContextAllocation(
    _In_ const HANDLE hAdapter,
    _In_ const HANDLE hAllocation)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(hAllocation);
    return STATUS_INVALID_PARAMETER;
}

static
VOID
APIENTRY
DpiCbSetPowerComponentActive(
    _In_ const HANDLE hAdapter,
    _In_ UINT ComponentIndex)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(ComponentIndex);
}

static
VOID
APIENTRY
DpiCbSetPowerComponentIdle(
    _In_ const HANDLE hAdapter,
    _In_ UINT ComponentIndex)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(ComponentIndex);
}

/* The adapter did not drive a display before the miniport: nothing to hand over */
static
NTSTATUS
APIENTRY
DpiCbAcquirePostDisplayOwnership(
    _In_ HANDLE DeviceHandle,
    _Out_ PDXGK_DISPLAY_INFORMATION DisplayInfo)
{
    UNREFERENCED_PARAMETER(DeviceHandle);

    if (!DisplayInfo)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(DisplayInfo, sizeof(*DisplayInfo));
    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
DpiCbPowerRuntimeControlRequest(
    _In_ const HANDLE hAdapter,
    _In_ const LPCGUID PowerControlCode,
    _In_opt_ PVOID InBuffer,
    _In_ SIZE_T InBufferSize,
    _Out_opt_ PVOID OutBuffer,
    _In_ SIZE_T OutBufferSize,
    _Out_opt_ PSIZE_T BytesReturned)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(PowerControlCode);
    UNREFERENCED_PARAMETER(InBuffer);
    UNREFERENCED_PARAMETER(InBufferSize);
    UNREFERENCED_PARAMETER(OutBuffer);
    UNREFERENCED_PARAMETER(OutBufferSize);

    if (BytesReturned)
        *BytesReturned = 0;
    return STATUS_NOT_SUPPORTED;
}

static
VOID
APIENTRY
DpiCbSetPowerComponentLatency(
    _In_ const HANDLE hAdapter,
    _In_ UINT ComponentIndex,
    _In_ ULONGLONG Latency)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(ComponentIndex);
    UNREFERENCED_PARAMETER(Latency);
}

static
VOID
APIENTRY
DpiCbSetPowerComponentResidency(
    _In_ const HANDLE hAdapter,
    _In_ UINT ComponentIndex,
    _In_ ULONGLONG Residency)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(ComponentIndex);
    UNREFERENCED_PARAMETER(Residency);
}

static
VOID
APIENTRY
DpiCbCompleteFStateTransition(
    _In_ const HANDLE hAdapter,
    _In_ UINT ComponentIndex)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(ComponentIndex);
}

static
VOID
APIENTRY
DpiCbCompletePStateTransition(
    _In_ const HANDLE hAdapter,
    _In_ UINT ComponentIndex,
    _In_ UINT CompletedPState)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(ComponentIndex);
    UNREFERENCED_PARAMETER(CompletedPState);
}

/* GPU VIRTUAL ADDRESSING *****************************************************/

static
D3DGPU_VIRTUAL_ADDRESS
APIENTRY
DpiCbMapContextAllocation(
    _In_ const HANDLE hAdapter,
    _In_ const DXGKARGCB_MAPCONTEXTALLOCATION *pArgs)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pArgs);
    DpiLogOnce("DXGK: DxgkCbMapContextAllocation without GPU virtual addressing\n");
    return 0;
}

static
NTSTATUS
APIENTRY
DpiCbUpdateContextAllocation(
    _In_ const HANDLE hAdapter,
    _In_ const DXGKARGCB_UPDATECONTEXTALLOCATION *pArgs)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pArgs);
    return STATUS_NOT_SUPPORTED;
}

static
NTSTATUS
APIENTRY
DpiCbReserveGpuVirtualAddressRange(
    _In_ const HANDLE hAdapter,
    _Inout_ DXGKARGCB_RESERVEGPUVIRTUALADDRESSRANGE *pArgs)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pArgs);
    DpiLogOnce("DXGK: DxgkCbReserveGpuVirtualAddressRange without GPU virtual addressing\n");
    return STATUS_NOT_SUPPORTED;
}

static
VOID*
APIENTRY
DpiCbAcquireHandleData(
    _In_ const PDXGKARGCB_GETHANDLEDATA pGetHandleData,
    _Out_ PDXGKARG_RELEASE_HANDLE pReleaseHandle)
{
    UNREFERENCED_PARAMETER(pGetHandleData);

    if (pReleaseHandle)
        *pReleaseHandle = NULL;
    DpiLogOnce("DXGK: DxgkCbAcquireHandleData without a video memory manager\n");
    return NULL;
}

static
VOID
APIENTRY
DpiCbReleaseHandleData(
    _In_ const DXGKARGCB_RELEASEHANDLEDATA pArgs)
{
    UNREFERENCED_PARAMETER(pArgs);
}

static
VOID
APIENTRY
DpiCbHardwareContentProtectionTeardown(
    _In_ const HANDLE hAdapter,
    _In_ UINT Flags)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(Flags);
}

static
VOID
APIENTRY
DpiCbMultiPlaneOverlayDisabled(
    _In_ const HANDLE hAdapter,
    _In_ UINT32 VidPnSourceId)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(VidPnSourceId);
}

static
NTSTATUS
APIENTRY
DpiCbMitigatedRangeUpdate(
    _In_ const HANDLE hAdapter,
    _In_ ULONG VirtualFunctionIndex)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(VirtualFunctionIndex);
    return STATUS_NOT_SUPPORTED;
}

static
VOID
APIENTRY
DpiCbInvalidateHwContext(
    _In_ const DXGKARGCB_INVALIDATEHWCONTEXT *pArgs)
{
    UNREFERENCED_PARAMETER(pArgs);
}

static
NTSTATUS
APIENTRY
DpiCbIndicateConnectorChange(
    _In_ const HANDLE hAdapter)
{
    DPRINT1("DXGK: adapter %p reports a connector change\n", hAdapter);
    return STATUS_SUCCESS;
}

static
VOID
APIENTRY
DpiCbUnblockUEFIFrameBufferRanges(
    _In_ const HANDLE hAdapter,
    _In_ const struct _DXGK_SEGMENTMEMORYSTATE *pSegmentMemoryState)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pSegmentMemoryState);
}

static
NTSTATUS
APIENTRY
DpiCbAcquirePostDisplayOwnership2(
    _In_ HANDLE DeviceHandle,
    _Out_ PDXGK_DISPLAY_INFORMATION DisplayInfo,
    _Out_ PDXGK_DISPLAY_OWNERSHIP_FLAGS Flags)
{
    if (Flags)
        Flags->Value = 0;
    return DpiCbAcquirePostDisplayOwnership(DeviceHandle, DisplayInfo);
}

static
VOID
APIENTRY
DpiCbSetProtectedSessionStatus(
    _In_ const struct _DXGKARGCB_PROTECTEDSESSIONSTATUS *pArgs)
{
    UNREFERENCED_PARAMETER(pArgs);
}

/* THE INTERFACE **************************************************************/

VOID
DpiBuildKernelInterface(
    _In_ PDPI_ADAPTER Adapter,
    _Out_ PDXGKRNL_INTERFACE Interface)
{
    RtlZeroMemory(Interface, sizeof(*Interface));
    Interface->Size = sizeof(*Interface);
    Interface->Version = DPI_KERNEL_INTERFACE_VERSION;
    Interface->DeviceHandle = Adapter;

    Interface->DxgkCbEvalAcpiMethod = DpiCbEvalAcpiMethod;
    Interface->DxgkCbGetDeviceInformation = DpiCbGetDeviceInformation;
    Interface->DxgkCbIndicateChildStatus = DpiCbIndicateChildStatus;
    Interface->DxgkCbMapMemory = DpiCbMapMemory;
    Interface->DxgkCbQueueDpc = DpiCbQueueDpc;
    Interface->DxgkCbQueryServices = DpiCbQueryServices;
    Interface->DxgkCbReadDeviceSpace = DpiCbReadDeviceSpace;
    Interface->DxgkCbSynchronizeExecution = DpiCbSynchronizeExecution;
    Interface->DxgkCbUnmapMemory = DpiCbUnmapMemory;
    Interface->DxgkCbWriteDeviceSpace = DpiCbWriteDeviceSpace;
    Interface->DxgkCbIsDevicePresent = DpiCbIsDevicePresent;
    Interface->DxgkCbGetHandleData = DpiCbGetHandleData;
    Interface->DxgkCbGetHandleParent = DpiCbGetHandleParent;
    Interface->DxgkCbEnumHandleChildren = DpiCbEnumHandleChildren;
    Interface->DxgkCbNotifyInterrupt = DpiCbNotifyInterrupt;
    Interface->DxgkCbNotifyDpc = DpiCbNotifyDpc;
    Interface->DxgkCbQueryVidPnInterface = DpiCbQueryVidPnInterface;
    Interface->DxgkCbQueryMonitorInterface = DpiCbQueryMonitorInterface;
    Interface->DxgkCbGetCaptureAddress = DpiCbGetCaptureAddress;
    Interface->DxgkCbLogEtwEvent = DpiCbLogEtwEvent;
    Interface->DxgkCbExcludeAdapterAccess = DpiCbExcludeAdapterAccess;

    Interface->DxgkCbCreateContextAllocation = DpiCbCreateContextAllocation;
    Interface->DxgkCbDestroyContextAllocation = DpiCbDestroyContextAllocation;
    Interface->DxgkCbSetPowerComponentActive = DpiCbSetPowerComponentActive;
    Interface->DxgkCbSetPowerComponentIdle = DpiCbSetPowerComponentIdle;
    Interface->DxgkCbAcquirePostDisplayOwnership = DpiCbAcquirePostDisplayOwnership;
    Interface->DxgkCbPowerRuntimeControlRequest = DpiCbPowerRuntimeControlRequest;
    Interface->DxgkCbSetPowerComponentLatency = DpiCbSetPowerComponentLatency;
    Interface->DxgkCbSetPowerComponentResidency = DpiCbSetPowerComponentResidency;
    Interface->DxgkCbCompleteFStateTransition = DpiCbCompleteFStateTransition;

    Interface->DxgkCbCompletePStateTransition = DpiCbCompletePStateTransition;

    Interface->DxgkCbMapContextAllocation = DpiCbMapContextAllocation;
    Interface->DxgkCbUpdateContextAllocation = DpiCbUpdateContextAllocation;
    Interface->DxgkCbReserveGpuVirtualAddressRange = DpiCbReserveGpuVirtualAddressRange;
    Interface->DxgkCbAcquireHandleData = DpiCbAcquireHandleData;
    Interface->DxgkCbReleaseHandleData = DpiCbReleaseHandleData;
    Interface->DxgkCbHardwareContentProtectionTeardown = DpiCbHardwareContentProtectionTeardown;

    Interface->DxgkCbMultiPlaneOverlayDisabled = DpiCbMultiPlaneOverlayDisabled;
    Interface->DxgkCbMitigatedRangeUpdate = DpiCbMitigatedRangeUpdate;

    Interface->DxgkCbInvalidateHwContext = DpiCbInvalidateHwContext;
    Interface->DxgkCbIndicateConnectorChange = DpiCbIndicateConnectorChange;
    Interface->DxgkCbUnblockUEFIFrameBufferRanges = DpiCbUnblockUEFIFrameBufferRanges;
    Interface->DxgkCbAcquirePostDisplayOwnership2 = DpiCbAcquirePostDisplayOwnership2;

    Interface->DxgkCbSetProtectedSessionStatus = DpiCbSetProtectedSessionStatus;
}
