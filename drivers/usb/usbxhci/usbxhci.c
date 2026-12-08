/*
 * PROJECT:     NocturnalOS USB xHCI Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Driver entry point, controller device (FDO) PnP and power
 * COPYRIGHT:   Copyright 2026 nasralvchugun
 */

#include "usbxhci.h"

#define NDEBUG
#include <debug.h>
#define XHCI_DIAG_SOURCE_CATEGORY XHCI_DIAG_CAT_CONTROLLER
#undef DPRINT
#undef DPRINT1
#define DPRINT(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_TRACE, __VA_ARGS__)
#define DPRINT1(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_INFO, __VA_ARGS__)


static UNICODE_STRING XhciRegistryPath;

/* ---------------------------------------------------------------------- */
/* Helpers                                                                */
/* ---------------------------------------------------------------------- */

NTSTATUS
XhciCompleteIrp(
    _In_ PIRP Irp,
    _In_ NTSTATUS Status,
    _In_ ULONG_PTR Information)
{
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
NTSTATUS
NTAPI
XhciSetEventCompletion(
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
XhciForwardAndWait(
    _In_ PDEVICE_OBJECT Lower,
    _In_ PIRP Irp)
{
    KEVENT Event;
    NTSTATUS Status;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, XhciSetEventCompletion, &Event, TRUE, TRUE, TRUE);

    Status = IoCallDriver(Lower, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = Irp->IoStatus.Status;
    }

    return Status;
}

static
NTSTATUS
XhciPassDown(
    _In_ PXHCI_FDO Fdo,
    _In_ PIRP Irp)
{
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Fdo->Lower, Irp);
}

/* "ForcePolling" (REG_DWORD) under the service's Parameters key skips the IRQ entirely */
static
BOOLEAN
XhciQueryForcePolling(VOID)
{
    RTL_QUERY_REGISTRY_TABLE Table[2];
    ULONG Value = 0, Default = 0;
    PWCHAR Path;
    SIZE_T Bytes;

    if (!XhciRegistryPath.Buffer)
        return FALSE;

    Bytes = XhciRegistryPath.Length + 32 * sizeof(WCHAR);
    Path = ExAllocatePoolWithTag(PagedPool, Bytes, XHCI_TAG);
    if (!Path)
        return FALSE;

    RtlZeroMemory(Path, Bytes);
    RtlCopyMemory(Path, XhciRegistryPath.Buffer, XhciRegistryPath.Length);
    RtlStringCbCatW(Path, Bytes, L"\\Parameters");

    RtlZeroMemory(Table, sizeof(Table));
    Table[0].Flags = RTL_QUERY_REGISTRY_DIRECT;
    Table[0].Name = L"ForcePolling";
    Table[0].EntryContext = &Value;
    Table[0].DefaultType = REG_DWORD;
    Table[0].DefaultData = &Default;
    Table[0].DefaultLength = sizeof(Default);

    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, Path, Table, NULL, NULL)))
        Value = 0;

    ExFreePoolWithTag(Path, XHCI_TAG);
    return Value != 0;
}

/* ---------------------------------------------------------------------- */
/* PCI                                                                    */
/* ---------------------------------------------------------------------- */

#ifdef _M_AMD64
#include <drivers/pcimsi.h>
#endif

static
NTSTATUS
XhciQueryBusInterface(
    _In_ PXHCI_FDO Fdo,
    _Out_ PBUS_INTERFACE_STANDARD Interface)
{
    KEVENT Event;
    IO_STATUS_BLOCK IoStatus;
    PIRP Irp;
    PIO_STACK_LOCATION Stack;
    NTSTATUS Status;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);

    Irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, Fdo->Lower, NULL, 0, NULL, &Event, &IoStatus);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;

    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;

    Stack = IoGetNextIrpStackLocation(Irp);
    Stack->MajorFunction = IRP_MJ_PNP;
    Stack->MinorFunction = IRP_MN_QUERY_INTERFACE;
    Stack->Parameters.QueryInterface.Size = sizeof(BUS_INTERFACE_STANDARD);
    Stack->Parameters.QueryInterface.Version = 1;
    Stack->Parameters.QueryInterface.InterfaceType = (LPGUID)&GUID_BUS_INTERFACE_STANDARD;
    Stack->Parameters.QueryInterface.Interface = (PINTERFACE)Interface;
    Stack->Parameters.QueryInterface.InterfaceSpecificData = NULL;

    Status = IoCallDriver(Fdo->Lower, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    return Status;
}

/* Reads the PCI identity and makes sure the device can master the bus */
static
VOID
XhciPciSetup(
    _In_ PXHCI_FDO Fdo)
{
    BUS_INTERFACE_STANDARD Bus;
    USHORT Id[2], Command;
    UCHAR Revision;
    NTSTATUS Status;

    RtlZeroMemory(&Bus, sizeof(Bus));
    Status = XhciQueryBusInterface(Fdo, &Bus);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("xHCI: no PCI bus interface (%lx), assuming the firmware enabled bus mastering\n", Status);
        return;
    }

    if (Bus.GetBusData(Bus.Context, PCI_WHICHSPACE_CONFIG, Id, 0, sizeof(Id)) == sizeof(Id))
    {
        Fdo->VendorId = Id[0];
        Fdo->DeviceId = Id[1];
    }

    if (Bus.GetBusData(Bus.Context, PCI_WHICHSPACE_CONFIG, &Revision, 8, 1) == 1)
        Fdo->RevisionId = Revision;

    if (Bus.GetBusData(Bus.Context, PCI_WHICHSPACE_CONFIG, &Command, 4, sizeof(Command)) == sizeof(Command))
    {
        USHORT New = (Command | PCI_ENABLE_BUS_MASTER | PCI_ENABLE_MEMORY_SPACE) & ~0x0400 /* INTx disable */;

        if (New != Command)
            Bus.SetBusData(Bus.Context, PCI_WHICHSPACE_CONFIG, &New, 4, sizeof(New));
    }

    if (Bus.InterfaceDereference)
        Bus.InterfaceDereference(Bus.Context);
}

#ifdef _M_AMD64
NTHALAPI ULONG NTAPI HalAllocateMessageVector(PKIRQL Irql, PKAFFINITY Affinity, PULONG MessageAddress, PULONG MessageData);
NTHALAPI VOID NTAPI HalFreeMessageVector(ULONG Vector);

static
ULONG
NTAPI
XhciPciRead(
    _In_ PVOID Context,
    _Inout_ PVOID Buffer,
    _In_ ULONG Offset,
    _In_ ULONG Length)
{
    PBUS_INTERFACE_STANDARD Bus = Context;

    return Bus->GetBusData(Bus->Context, PCI_WHICHSPACE_CONFIG, Buffer, Offset, Length);
}

static
ULONG
NTAPI
XhciPciWrite(
    _In_ PVOID Context,
    _Inout_ PVOID Buffer,
    _In_ ULONG Offset,
    _In_ ULONG Length)
{
    PBUS_INTERFACE_STANDARD Bus = Context;

    return Bus->SetBusData(Bus->Context, PCI_WHICHSPACE_CONFIG, Buffer, Offset, Length);
}

/* A message reaches us even where firmware routed no line for the controller */
static
BOOLEAN
XhciConnectMessageInterrupt(
    _In_ PXHCI_FDO Fdo)
{
    BUS_INTERFACE_STANDARD Bus;
    ULONG Vector, Address, Data, Kind;
    KAFFINITY Affinity;
    KIRQL Irql;
    NTSTATUS Status;

    RtlZeroMemory(&Bus, sizeof(Bus));
    if (!NT_SUCCESS(XhciQueryBusInterface(Fdo, &Bus)))
        return FALSE;

    Vector = HalAllocateMessageVector(&Irql, &Affinity, &Address, &Data);
    if (!Vector)
        goto Done;

    Status = IoConnectInterrupt(&Fdo->Interrupt, XhciIsr, Fdo, NULL, Vector,
                                Irql, Irql, Latched, FALSE, Affinity, FALSE);
    if (!NT_SUCCESS(Status))
    {
        Fdo->Interrupt = NULL;
        HalFreeMessageVector(Vector);
        Vector = 0;
        goto Done;
    }

    Kind = PciMsiEnable(&Bus, XhciPciRead, XhciPciWrite, Address, Data);
    if (Kind == PCI_MSI_NONE)
    {
        IoDisconnectInterrupt(Fdo->Interrupt);
        Fdo->Interrupt = NULL;
        HalFreeMessageVector(Vector);
        Vector = 0;
        goto Done;
    }

    DPRINT1("xHCI: %s, vector 0x%lx\n", (Kind == PCI_MSI_MSIX) ? "MSI-X" : "MSI", Vector);
    Fdo->MessageVector = Vector;
    Fdo->HasInterrupt = TRUE;

Done:
    if (Bus.InterfaceDereference)
        Bus.InterfaceDereference(Bus.Context);
    return Vector != 0;
}

VOID
XhciDisconnectMessageInterrupt(
    _In_ PXHCI_FDO Fdo)
{
    BUS_INTERFACE_STANDARD Bus;

    if (!Fdo->MessageVector)
        return;

    RtlZeroMemory(&Bus, sizeof(Bus));
    if (!Fdo->Removed && NT_SUCCESS(XhciQueryBusInterface(Fdo, &Bus)))
    {
        PciMsiDisable(&Bus, XhciPciRead, XhciPciWrite);
        if (Bus.InterfaceDereference)
            Bus.InterfaceDereference(Bus.Context);
    }

    HalFreeMessageVector(Fdo->MessageVector);
    Fdo->MessageVector = 0;
}
#else
VOID
XhciDisconnectMessageInterrupt(
    _In_ PXHCI_FDO Fdo)
{
    UNREFERENCED_PARAMETER(Fdo);
}
#endif // _M_AMD64

/* ---------------------------------------------------------------------- */
/* Start                                                                  */
/* ---------------------------------------------------------------------- */

static
NTSTATUS
XhciFdoStart(
    _In_ PXHCI_FDO Fdo,
    _In_opt_ PCM_RESOURCE_LIST Translated)
{
    BOOLEAN HaveMemory = FALSE;
    ULONG i, j;
    NTSTATUS Status;

    PAGED_CODE();

    if (!Translated || !Translated->Count)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Fdo->MmioLength = 0;
    Fdo->MmioPhys.QuadPart = 0;
    Fdo->HasInterrupt = FALSE;
    Fdo->Interrupt = NULL;

    DPRINT("xHCI: translated resource list=%p count=%lu\n",
           Translated, Translated->Count);

    for (i = 0; i < Translated->Count; i++)
    {
        PCM_FULL_RESOURCE_DESCRIPTOR Full = &Translated->List[i];
        PCM_PARTIAL_RESOURCE_LIST Partial = &Full->PartialResourceList;
        ULONG MemoryIndex = 0;
        ULONG InterruptIndex = 0;

        DPRINT("xHCI: resource[%lu] interface=%lu bus=%lu descriptors=%lu\n",
               i,
               Full->InterfaceType,
               Full->BusNumber,
               Partial->Count);

        for (j = 0; j < Partial->Count; j++)
        {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc =
                &Partial->PartialDescriptors[j];

            switch (Desc->Type)
            {
                case CmResourceTypeMemory:
                    DPRINT(
                        "xHCI: MEM[%lu] start=%I64x length=%lx flags=%x\n",
                        MemoryIndex++,
                        Desc->u.Memory.Start.QuadPart,
                        Desc->u.Memory.Length,
                        Desc->Flags);

                    if (Desc->u.Memory.Length >= 0x40 &&
                        (!HaveMemory || Desc->u.Memory.Length > Fdo->MmioLength))
                    {
                        Fdo->MmioPhys = Desc->u.Memory.Start;
                        Fdo->MmioLength = Desc->u.Memory.Length;
                        HaveMemory = TRUE;
                    }
                    break;

                case CmResourceTypeInterrupt:
                    DPRINT(
                        "xHCI: IRQ[%lu] level=%lu vector=%lu affinity=%Ix flags=%x share=%u\n",
                        InterruptIndex++,
                        Desc->u.Interrupt.Level,
                        Desc->u.Interrupt.Vector,
                        Desc->u.Interrupt.Affinity,
                        Desc->Flags,
                        Desc->ShareDisposition);

                    if (!Fdo->HasInterrupt)
                    {
                        Fdo->IntVector = Desc->u.Interrupt.Vector;
                        Fdo->IntIrql = (KIRQL)Desc->u.Interrupt.Level;
                        Fdo->IntAffinity = Desc->u.Interrupt.Affinity;
                        Fdo->IntMode =
                            (Desc->Flags & CM_RESOURCE_INTERRUPT_LATCHED)
                            ? Latched : LevelSensitive;
                        Fdo->IntShared =
                            (Desc->ShareDisposition == CmResourceShareShared);
                        Fdo->HasInterrupt = TRUE;
                    }
                    break;

                default:
                    DPRINT("xHCI: resource[%lu].desc[%lu] type=%u flags=%x\n",
                           i, j, Desc->Type, Desc->Flags);
                    break;
            }
        }
    }

    if (!HaveMemory)
    {
        DPRINT1("xHCI: no memory resource\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    DPRINT("xHCI: selected MMIO start=%I64x length=%lx\n",
           Fdo->MmioPhys.QuadPart,
           Fdo->MmioLength);

    XhciPciSetup(Fdo);

    Fdo->ForcePolling = XhciQueryForcePolling();

#ifdef _M_AMD64
    if (!Fdo->ForcePolling && XhciConnectMessageInterrupt(Fdo))
    {
        /* the No-Op self test still falls back to polling if nothing arrives */
    }
    else
#endif
    if (Fdo->HasInterrupt && !Fdo->ForcePolling)
    {
        Status = IoConnectInterrupt(&Fdo->Interrupt, XhciIsr, Fdo, NULL, Fdo->IntVector,
                                    Fdo->IntIrql, Fdo->IntIrql, Fdo->IntMode, Fdo->IntShared,
                                    Fdo->IntAffinity, FALSE);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("xHCI: cannot connect the interrupt (%lx), polling instead\n", Status);
            Fdo->Interrupt = NULL;
            Fdo->HasInterrupt = FALSE;
        }
    }

    return XhciHwStart(Fdo);
}

/* ---------------------------------------------------------------------- */
/* Bus relations                                                          */
/* ---------------------------------------------------------------------- */

NTSTATUS
XhciFdoQueryBusRelations(
    _In_ PXHCI_FDO Fdo,
    _In_ PIRP Irp)
{
    PDEVICE_RELATIONS Old = (PDEVICE_RELATIONS)Irp->IoStatus.Information;
    PDEVICE_RELATIONS New;
    ULONG OldCount = Old ? Old->Count : 0;
    ULONG Total = 0, n = 0, i;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Fdo->SlotLock, &OldIrql);
    for (Entry = Fdo->ChildList.Flink; Entry != &Fdo->ChildList; Entry = Entry->Flink)
        Total++;
    KeReleaseSpinLock(&Fdo->SlotLock, OldIrql);

    New = ExAllocatePoolWithTag(PagedPool,
                                sizeof(DEVICE_RELATIONS) + (OldCount + Total) * sizeof(PDEVICE_OBJECT),
                                XHCI_TAG);
    if (!New)
    {
        Irp->IoStatus.Status = STATUS_INSUFFICIENT_RESOURCES;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    for (i = 0; i < OldCount; i++)
        New->Objects[n++] = Old->Objects[i];

    KeAcquireSpinLock(&Fdo->SlotLock, &OldIrql);
    for (Entry = Fdo->ChildList.Flink; Entry != &Fdo->ChildList && n < OldCount + Total; Entry = Entry->Flink)
    {
        PXHCI_PDO Pdo = CONTAINING_RECORD(Entry, XHCI_PDO, Link);

        if (Pdo->Present)
        {
            ObReferenceObject(Pdo->Self);
            New->Objects[n++] = Pdo->Self;
        }
        else
        {
            /* not reported any more: PnP will remove it */
            Pdo->ReportedMissing = TRUE;
        }
    }
    KeReleaseSpinLock(&Fdo->SlotLock, OldIrql);

    New->Count = n;
    if (Old)
        ExFreePool(Old);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = (ULONG_PTR)New;
    return XhciPassDown(Fdo, Irp);
}

/* ---------------------------------------------------------------------- */
/* FDO dispatch                                                           */
/* ---------------------------------------------------------------------- */

static
NTSTATUS
XhciFdoRemove(
    _In_ PXHCI_FDO Fdo,
    _In_ PIRP Irp)
{
    NTSTATUS Status;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    Fdo->Started = FALSE;

    /* waits for the enumeration worker and every other user of the device */
    IoReleaseRemoveLockAndWait(&Fdo->RemoveLock, Irp);

    XhciHwStop(Fdo);

    /* detach every child device object */
    for (;;)
    {
        PXHCI_PDO Pdo;

        KeAcquireSpinLock(&Fdo->SlotLock, &OldIrql);
        if (IsListEmpty(&Fdo->ChildList))
        {
            KeReleaseSpinLock(&Fdo->SlotLock, OldIrql);
            break;
        }
        Entry = Fdo->ChildList.Flink;
        Pdo = CONTAINING_RECORD(Entry, XHCI_PDO, Link);
        Pdo->Present = FALSE;
        KeReleaseSpinLock(&Fdo->SlotLock, OldIrql);

        XhciPdoDelete(Pdo);
    }

    Irp->IoStatus.Status = STATUS_SUCCESS;
    IoSkipCurrentIrpStackLocation(Irp);
    Status = IoCallDriver(Fdo->Lower, Irp);

    IoDetachDevice(Fdo->Lower);
    if (Fdo->WorkItem)
        IoFreeWorkItem(Fdo->WorkItem);
    IoDeleteDevice(Fdo->Self);
    return Status;
}

static
NTSTATUS
XhciFdoDispatchPnp(
    _In_ PXHCI_FDO Fdo,
    _In_ PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;

    PAGED_CODE();

    Status = IoAcquireRemoveLock(&Fdo->RemoveLock, Irp);
    if (!NT_SUCCESS(Status))
        return XhciCompleteIrp(Irp, Status, 0);

    switch (IoStack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
            Status = XhciForwardAndWait(Fdo->Lower, Irp);
            if (NT_SUCCESS(Status))
            {
                Status = XhciFdoStart(Fdo, IoStack->Parameters.StartDevice.AllocatedResourcesTranslated);
                if (!NT_SUCCESS(Status))
                    DPRINT1("xHCI: start failed (%lx)\n", Status);
            }
            XhciCompleteIrp(Irp, Status, 0);
            IoReleaseRemoveLock(&Fdo->RemoveLock, Irp);
            return Status;

        case IRP_MN_QUERY_STOP_DEVICE:
            /* no resource rebalancing: tearing the controller down live is not worth it */
            Status = XhciCompleteIrp(Irp, STATUS_UNSUCCESSFUL, 0);
            IoReleaseRemoveLock(&Fdo->RemoveLock, Irp);
            return Status;

        case IRP_MN_QUERY_REMOVE_DEVICE:
        case IRP_MN_CANCEL_REMOVE_DEVICE:
        case IRP_MN_CANCEL_STOP_DEVICE:
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_SURPRISE_REMOVAL:
            Fdo->Removed = TRUE;
            Fdo->Started = FALSE;
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_REMOVE_DEVICE:
            return XhciFdoRemove(Fdo, Irp);

        case IRP_MN_QUERY_DEVICE_RELATIONS:
            if (IoStack->Parameters.QueryDeviceRelations.Type == BusRelations)
            {
                Status = XhciFdoQueryBusRelations(Fdo, Irp);
                IoReleaseRemoveLock(&Fdo->RemoveLock, Irp);
                return Status;
            }
            break;

        default:
            break;
    }

    Status = XhciPassDown(Fdo, Irp);
    IoReleaseRemoveLock(&Fdo->RemoveLock, Irp);
    return Status;
}

static
NTSTATUS
XhciFdoDispatchPower(
    _In_ PXHCI_FDO Fdo,
    _In_ PIRP Irp)
{
    /* TODO: stop the controller on D3/S3 and bring it back (reset + re-enumerate) on D0 */
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(Fdo->Lower, Irp);
}

/* ---------------------------------------------------------------------- */
/* Driver entry                                                           */
/* ---------------------------------------------------------------------- */

static
NTSTATUS
NTAPI
XhciDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PXHCI_COMMON Common;
    PIO_STACK_LOCATION IoStack;
    BOOLEAN IsFdo;

    if (XhciDiagIsDeviceObject(DeviceObject))
        return XhciDiagDispatch(Irp);

    Common = DeviceObject->DeviceExtension;
    IoStack = IoGetCurrentIrpStackLocation(Irp);
    IsFdo = Common->IsFdo;

    switch (IoStack->MajorFunction)
    {
        case IRP_MJ_PNP:
            return IsFdo ? XhciFdoDispatchPnp((PXHCI_FDO)Common, Irp)
                         : XhciPdoDispatchPnp((PXHCI_PDO)Common, Irp);

        case IRP_MJ_POWER:
            return IsFdo ? XhciFdoDispatchPower((PXHCI_FDO)Common, Irp)
                         : XhciPdoDispatchPower((PXHCI_PDO)Common, Irp);

        case IRP_MJ_INTERNAL_DEVICE_CONTROL:
            if (!IsFdo)
                return XhciPdoDispatchInternalIoctl((PXHCI_PDO)Common, Irp);
            return XhciCompleteIrp(Irp, STATUS_NOT_SUPPORTED, 0);

        case IRP_MJ_DEVICE_CONTROL:
            return XhciCompleteIrp(Irp, STATUS_NOT_SUPPORTED, 0);

        case IRP_MJ_SYSTEM_CONTROL:
            if (IsFdo)
            {
                IoSkipCurrentIrpStackLocation(Irp);
                return IoCallDriver(((PXHCI_FDO)Common)->Lower, Irp);
            }
            return XhciCompleteIrp(Irp, Irp->IoStatus.Status, Irp->IoStatus.Information);

        case IRP_MJ_CREATE:
        case IRP_MJ_CLOSE:
        case IRP_MJ_CLEANUP:
            return XhciCompleteIrp(Irp, STATUS_SUCCESS, 0);

        default:
            return XhciCompleteIrp(Irp, STATUS_NOT_SUPPORTED, 0);
    }
}

static
NTSTATUS
NTAPI
XhciAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    PDEVICE_OBJECT Device;
    PXHCI_FDO Fdo;
    NTSTATUS Status;

    PAGED_CODE();

    Status = IoCreateDevice(DriverObject, sizeof(XHCI_FDO), NULL, FILE_DEVICE_BUS_EXTENDER,
                            FILE_DEVICE_SECURE_OPEN, FALSE, &Device);
    if (!NT_SUCCESS(Status))
        return Status;

    Fdo = Device->DeviceExtension;
    RtlZeroMemory(Fdo, sizeof(*Fdo));
    Fdo->Common.IsFdo = TRUE;
    Fdo->Self = Device;
    Fdo->PhysicalDevice = PhysicalDeviceObject;

    Fdo->Lower = IoAttachDeviceToDeviceStack(Device, PhysicalDeviceObject);
    if (!Fdo->Lower)
    {
        IoDeleteDevice(Device);
        return STATUS_NO_SUCH_DEVICE;
    }

    Fdo->WorkItem = IoAllocateWorkItem(Device);
    if (!Fdo->WorkItem)
    {
        IoDetachDevice(Fdo->Lower);
        IoDeleteDevice(Device);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    IoInitializeRemoveLock(&Fdo->RemoveLock, XHCI_TAG, 0, 0);
    KeInitializeSpinLock(&Fdo->CmdLock);
    KeInitializeSpinLock(&Fdo->EvtLock);
    KeInitializeSpinLock(&Fdo->SlotLock);
    ExInitializeFastMutex(&Fdo->CmdMutex);
    KeInitializeEvent(&Fdo->Cmd.Done, NotificationEvent, FALSE);
    InitializeListHead(&Fdo->ChildList);
    KeInitializeDpc(&Fdo->IntDpc, XhciIntDpc, Fdo);
    KeInitializeDpc(&Fdo->PollDpc, XhciPollDpc, Fdo);
    KeInitializeTimer(&Fdo->PollTimer);
    KeInitializeDpc(&Fdo->WatchdogDpc, XhciWatchdogDpc, Fdo);
    KeInitializeTimer(&Fdo->WatchdogTimer);

    Device->Flags |= (Fdo->Lower->Flags & DO_POWER_PAGABLE);
    Device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static
VOID
NTAPI
XhciUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
    XhciDiagUninitialize();
    if (XhciRegistryPath.Buffer)
    {
        ExFreePoolWithTag(XhciRegistryPath.Buffer, XHCI_TAG);
        XhciRegistryPath.Buffer = NULL;
        XhciRegistryPath.Length = 0;
        XhciRegistryPath.MaximumLength = 0;
    }
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    ULONG i;
    NTSTATUS DiagStatus;

    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        DriverObject->MajorFunction[i] = XhciDispatch;
    DriverObject->DriverExtension->AddDevice = XhciAddDevice;
    DriverObject->DriverUnload = XhciUnload;

    DiagStatus = XhciDiagInitialize(DriverObject);
    if (!NT_SUCCESS(DiagStatus))
        DbgPrint("xHCI diagnostic device initialization failed (%lx)\n", DiagStatus);

    DPRINT1("NocturnalOS xHCI driver\n");

    XhciRegistryPath.Length = 0;
    XhciRegistryPath.MaximumLength = RegistryPath->Length + sizeof(WCHAR);
    XhciRegistryPath.Buffer = ExAllocatePoolWithTag(PagedPool, XhciRegistryPath.MaximumLength, XHCI_TAG);
    if (XhciRegistryPath.Buffer)
        RtlCopyUnicodeString(&XhciRegistryPath, RegistryPath);

    return STATUS_SUCCESS;
}
