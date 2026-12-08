/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Display port interface: adapter PnP and interrupt
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "dpi.h"

#define NDEBUG
#include <debug.h>

#ifdef _M_AMD64
#include <drivers/pcimsi.h>

NTHALAPI ULONG NTAPI HalAllocateMessageVector(PKIRQL Irql, PKAFFINITY Affinity,
                                              PULONG MessageAddress, PULONG MessageData);
NTHALAPI VOID NTAPI HalFreeMessageVector(ULONG Vector);
#endif

/* RESOURCES ******************************************************************/

static
SIZE_T
DpiResourceListSize(
    _In_ PCM_RESOURCE_LIST List)
{
    PCM_FULL_RESOURCE_DESCRIPTOR Full = List->List;
    ULONG i;

    for (i = 0; i < List->Count; i++)
    {
        Full = (PCM_FULL_RESOURCE_DESCRIPTOR)
            &Full->PartialResourceList.PartialDescriptors[Full->PartialResourceList.Count];
    }

    return (ULONG_PTR)Full - (ULONG_PTR)List;
}

static
PCM_RESOURCE_LIST
DpiCopyResourceList(
    _In_opt_ PCM_RESOURCE_LIST List)
{
    PCM_RESOURCE_LIST Copy;
    SIZE_T Size;

    if (!List)
        return NULL;

    Size = DpiResourceListSize(List);
    Copy = ExAllocatePoolWithTag(NonPagedPool, Size, DXGK_TAG_DPI);
    if (Copy)
        RtlCopyMemory(Copy, List, Size);
    return Copy;
}

static
VOID
DpiLogResources(
    _In_ PDPI_ADAPTER Adapter)
{
    PCM_RESOURCE_LIST List = Adapter->TranslatedResources;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc;
    ULONG i;

    if (!List || !List->Count)
    {
        DPRINT1("DXGK: adapter %p has no resources\n", Adapter);
        return;
    }

    for (i = 0; i < List->List[0].PartialResourceList.Count; i++)
    {
        Desc = &List->List[0].PartialResourceList.PartialDescriptors[i];
        switch (Desc->Type)
        {
            case CmResourceTypeMemory:
                DPRINT1("DXGK:   memory %I64x, %lx bytes\n",
                        Desc->u.Memory.Start.QuadPart, Desc->u.Memory.Length);
                break;
            case CmResourceTypePort:
                DPRINT1("DXGK:   ports %I64x, %lx\n",
                        Desc->u.Port.Start.QuadPart, Desc->u.Port.Length);
                break;
            case CmResourceTypeInterrupt:
                DPRINT1("DXGK:   interrupt vector %lx, level %lx%s\n",
                        Desc->u.Interrupt.Vector, Desc->u.Interrupt.Level,
                        (Desc->Flags & CM_RESOURCE_INTERRUPT_MESSAGE) ? ", message" : "");
                break;
            default:
                break;
        }
    }
}

/* INTERRUPT ******************************************************************/

static
BOOLEAN
NTAPI
DpiInterruptService(
    _In_ PKINTERRUPT Interrupt,
    _In_ PVOID ServiceContext)
{
    PDPI_ADAPTER Adapter = ServiceContext;

    UNREFERENCED_PARAMETER(Interrupt);

    if (Adapter->State != DpiAdapterStarted)
        return FALSE;

    return Adapter->Driver->Ddi.DxgkDdiInterruptRoutine(Adapter->MiniportContext, 0);
}

VOID
NTAPI
DpiDpcRoutine(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PDPI_ADAPTER Adapter = DeferredContext;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    InterlockedIncrement(&Adapter->DpcCount);
    if (Adapter->State == DpiAdapterStarted)
        Adapter->Driver->Ddi.DxgkDdiDpcRoutine(Adapter->MiniportContext);
}

#ifdef _M_AMD64
static
ULONG
NTAPI
DpiPciRead(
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
DpiPciWrite(
    _In_ PVOID Context,
    _Inout_ PVOID Buffer,
    _In_ ULONG Offset,
    _In_ ULONG Length)
{
    PBUS_INTERFACE_STANDARD Bus = Context;

    return Bus->SetBusData(Bus->Context, PCI_WHICHSPACE_CONFIG, Buffer, Offset, Length);
}

/* One MSI or MSI-X vector, programmed by the port as Windows does for the miniport */
static
BOOLEAN
DpiConnectMessageInterrupt(
    _In_ PDPI_ADAPTER Adapter)
{
    ULONG Vector, Address, Data, Kind;
    KAFFINITY Affinity;
    KIRQL Irql;
    NTSTATUS Status;

    if (!Adapter->HasBusInterface)
        return FALSE;

    Vector = HalAllocateMessageVector(&Irql, &Affinity, &Address, &Data);
    if (!Vector)
        return FALSE;

    Status = IoConnectInterrupt(&Adapter->Interrupt, DpiInterruptService, Adapter, NULL,
                                Vector, Irql, Irql, Latched, FALSE, Affinity, FALSE);
    if (!NT_SUCCESS(Status))
    {
        Adapter->Interrupt = NULL;
        HalFreeMessageVector(Vector);
        return FALSE;
    }

    Kind = PciMsiEnable(&Adapter->Bus, DpiPciRead, DpiPciWrite, Address, Data);
    if (Kind == PCI_MSI_NONE)
    {
        IoDisconnectInterrupt(Adapter->Interrupt);
        Adapter->Interrupt = NULL;
        HalFreeMessageVector(Vector);
        return FALSE;
    }

    DPRINT1("DXGK: adapter %p uses %s, vector 0x%lx\n",
            Adapter, (Kind == PCI_MSI_MSIX) ? "MSI-X" : "MSI", Vector);
    Adapter->MessageVector = Vector;
    Adapter->InterruptMode = DpiInterruptMessage;
    return TRUE;
}
#endif /* _M_AMD64 */

static
VOID
DpiConnectInterrupt(
    _In_ PDPI_ADAPTER Adapter)
{
    PCM_RESOURCE_LIST List = Adapter->TranslatedResources;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc;
    NTSTATUS Status;
    ULONG i;

    Adapter->InterruptMode = DpiInterruptNone;

#ifdef _M_AMD64
    if (DpiConnectMessageInterrupt(Adapter))
        return;
#endif

    if (!List || !List->Count)
        goto NoInterrupt;

    for (i = 0; i < List->List[0].PartialResourceList.Count; i++)
    {
        Desc = &List->List[0].PartialResourceList.PartialDescriptors[i];
        if (Desc->Type != CmResourceTypeInterrupt)
            continue;

        Status = IoConnectInterrupt(&Adapter->Interrupt,
                                    DpiInterruptService,
                                    Adapter,
                                    NULL,
                                    Desc->u.Interrupt.Vector,
                                    (KIRQL)Desc->u.Interrupt.Level,
                                    (KIRQL)Desc->u.Interrupt.Level,
                                    (Desc->Flags & CM_RESOURCE_INTERRUPT_LATCHED) ? Latched : LevelSensitive,
                                    Desc->ShareDisposition == CmResourceShareShared,
                                    Desc->u.Interrupt.Affinity,
                                    FALSE);
        if (NT_SUCCESS(Status))
        {
            DPRINT1("DXGK: adapter %p uses the line interrupt, vector 0x%lx\n",
                    Adapter, Desc->u.Interrupt.Vector);
            Adapter->InterruptMode = DpiInterruptLine;
            return;
        }

        DPRINT1("DXGK: cannot connect vector 0x%lx, status 0x%lx\n",
                Desc->u.Interrupt.Vector, Status);
        Adapter->Interrupt = NULL;
    }

NoInterrupt:
    DPRINT1("DXGK: adapter %p has no interrupt, the miniport gets no ISR calls\n", Adapter);
}

static
VOID
DpiDisconnectInterrupt(
    _In_ PDPI_ADAPTER Adapter)
{
    if (!Adapter->Interrupt)
        return;

#ifdef _M_AMD64
    if (Adapter->InterruptMode == DpiInterruptMessage && Adapter->HasBusInterface)
        PciMsiDisable(&Adapter->Bus, DpiPciRead, DpiPciWrite);
#endif

    IoDisconnectInterrupt(Adapter->Interrupt);
    Adapter->Interrupt = NULL;

#ifdef _M_AMD64
    if (Adapter->MessageVector)
    {
        HalFreeMessageVector(Adapter->MessageVector);
        Adapter->MessageVector = 0;
    }
#endif

    Adapter->InterruptMode = DpiInterruptNone;
    KeRemoveQueueDpc(&Adapter->Dpc);
    KeFlushQueuedDpcs();
}

/* START AND STOP *************************************************************/

/* What dxgkrnl asks first of a started adapter, logged for bring-up */
static
VOID
DpiProbeAdapter(
    _In_ PDPI_ADAPTER Adapter)
{
    PDRIVER_INITIALIZATION_DATA Ddi = &Adapter->Driver->Ddi;
    PDXGK_CHILD_DESCRIPTOR Children;
    /* A newer miniport reads past the WDDM 2.3 arguments: let it read zeroes */
    struct
    {
        DXGKARG_QUERYADAPTERINFO Query;
        UCHAR Newer[64];
    } Args;
    PULONG Caps;
    ULONG Count, Size, i;
    NTSTATUS Status;

    Count = Adapter->NumberOfChildren + 1;
    Size = Count * sizeof(DXGK_CHILD_DESCRIPTOR);
    Children = ExAllocatePoolWithTag(PagedPool, Size, DXGK_TAG_DPI);
    if (Children)
    {
        RtlZeroMemory(Children, Size);
        Status = Ddi->DxgkDdiQueryChildRelations(Adapter->MiniportContext, Children, Size);
        DPRINT1("DXGK: DxgkDdiQueryChildRelations: 0x%lx\n", Status);
        for (i = 0; NT_SUCCESS(Status) && i < Adapter->NumberOfChildren; i++)
        {
            DPRINT1("DXGK:   child %lu: type %d, uid %lx, acpi uid %lx\n",
                    i, Children[i].ChildDeviceType, Children[i].ChildUid, Children[i].AcpiUid);
        }
        ExFreePoolWithTag(Children, DXGK_TAG_DPI);
    }

    /* The capabilities are read raw: their layout is the miniport's revision */
    Size = PAGE_SIZE;
    Caps = ExAllocatePoolWithTag(NonPagedPool, Size, DXGK_TAG_DPI);
    if (!Caps)
        return;

    RtlZeroMemory(Caps, Size);
    RtlZeroMemory(&Args, sizeof(Args));
    Args.Query.Type = DXGKQAITYPE_DRIVERCAPS;
    Args.Query.pOutputData = Caps;
    Args.Query.OutputDataSize = Size;
    Status = Ddi->DxgkDdiQueryAdapterInfo(Adapter->MiniportContext, &Args.Query);
    DPRINT1("DXGK: DxgkDdiQueryAdapterInfo(DRIVERCAPS): 0x%lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        for (i = 0; i < 32; i += 8)
        {
            DPRINT1("DXGK:   caps +%03lx: %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx\n",
                    i * 4, Caps[i], Caps[i + 1], Caps[i + 2], Caps[i + 3],
                    Caps[i + 4], Caps[i + 5], Caps[i + 6], Caps[i + 7]);
        }
    }

    ExFreePoolWithTag(Caps, DXGK_TAG_DPI);
}

static
NTSTATUS
DpiStartAdapter(
    _In_ PDPI_ADAPTER Adapter,
    _In_opt_ PCM_RESOURCE_LIST RawResources,
    _In_opt_ PCM_RESOURCE_LIST TranslatedResources)
{
    ULONG Ids = 0;
    NTSTATUS Status;

    Adapter->RawResources = DpiCopyResourceList(RawResources);
    Adapter->TranslatedResources = DpiCopyResourceList(TranslatedResources);
    if ((RawResources && !Adapter->RawResources) ||
        (TranslatedResources && !Adapter->TranslatedResources))
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }

    /* Config space and MSI go through the bus driver */
    RtlZeroMemory(&Adapter->Bus, sizeof(Adapter->Bus));
    Status = DpiQueryLowerInterface(Adapter,
                                    &GUID_BUS_INTERFACE_STANDARD,
                                    (PINTERFACE)&Adapter->Bus,
                                    sizeof(Adapter->Bus),
                                    1);
    if (NT_SUCCESS(Status))
    {
        Adapter->HasBusInterface = TRUE;
        if (Adapter->Bus.GetBusData(Adapter->Bus.Context, PCI_WHICHSPACE_CONFIG, &Ids, 0, 4) == 4)
        {
            Adapter->VendorId = (USHORT)Ids;
            Adapter->DeviceId = (USHORT)(Ids >> 16);
        }
    }
    else
    {
        DPRINT1("DXGK: no bus interface, status 0x%lx\n", Status);
    }

    DPRINT1("DXGK: starting adapter %p, PCI %04x:%04x\n",
            Adapter, Adapter->VendorId, Adapter->DeviceId);
    DpiLogResources(Adapter);

    RtlZeroMemory(&Adapter->StartInfo, sizeof(Adapter->StartInfo));
    Adapter->StartInfo.AdapterGuid = Adapter->AdapterGuid;
    Adapter->StartInfo.AdapterLuid = Adapter->AdapterLuid;
    DpiBuildKernelInterface(Adapter, &Adapter->Interface);

    Adapter->NumberOfVideoPresentSources = 0;
    Adapter->NumberOfChildren = 0;
    Status = Adapter->Driver->Ddi.DxgkDdiStartDevice(Adapter->MiniportContext,
                                                     &Adapter->StartInfo,
                                                     &Adapter->Interface,
                                                     &Adapter->NumberOfVideoPresentSources,
                                                     &Adapter->NumberOfChildren);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("DXGK: DxgkDdiStartDevice failed, status 0x%lx\n", Status);
        goto Fail;
    }

    DPRINT1("DXGK: adapter %p started: %lu sources, %lu children\n",
            Adapter, Adapter->NumberOfVideoPresentSources, Adapter->NumberOfChildren);

    Adapter->State = DpiAdapterStarted;
    DpiPowerAdapterStarted(Adapter);
    DpiConnectInterrupt(Adapter);
    DpiProbeAdapter(Adapter);
    return STATUS_SUCCESS;

Fail:
    DpiUnmapAllMemory(Adapter);
    if (Adapter->HasBusInterface && Adapter->Bus.InterfaceDereference)
        Adapter->Bus.InterfaceDereference(Adapter->Bus.Context);
    Adapter->HasBusInterface = FALSE;
    if (Adapter->RawResources)
        ExFreePoolWithTag(Adapter->RawResources, DXGK_TAG_DPI);
    if (Adapter->TranslatedResources)
        ExFreePoolWithTag(Adapter->TranslatedResources, DXGK_TAG_DPI);
    Adapter->RawResources = NULL;
    Adapter->TranslatedResources = NULL;
    return Status;
}

static
VOID
DpiStopAdapter(
    _In_ PDPI_ADAPTER Adapter,
    _In_ DPI_ADAPTER_STATE NewState)
{
    NTSTATUS Status;

    if (Adapter->State == DpiAdapterStarted)
    {
        /* No ISR or DPC reaches the miniport past this point */
        Adapter->State = NewState;
        DpiDisconnectInterrupt(Adapter);

        Status = Adapter->Driver->Ddi.DxgkDdiStopDevice(Adapter->MiniportContext);
        DPRINT1("DXGK: adapter %p stopped, status 0x%lx\n", Adapter, Status);
    }
    else
    {
        Adapter->State = NewState;
    }

    DpiUnmapAllMemory(Adapter);

    if (Adapter->HasBusInterface && Adapter->Bus.InterfaceDereference)
        Adapter->Bus.InterfaceDereference(Adapter->Bus.Context);
    Adapter->HasBusInterface = FALSE;

    if (Adapter->RawResources)
        ExFreePoolWithTag(Adapter->RawResources, DXGK_TAG_DPI);
    if (Adapter->TranslatedResources)
        ExFreePoolWithTag(Adapter->TranslatedResources, DXGK_TAG_DPI);
    Adapter->RawResources = NULL;
    Adapter->TranslatedResources = NULL;
}

static
NTSTATUS
DpiRemoveAdapter(
    _In_ PDPI_ADAPTER Adapter,
    _Inout_ PIRP Irp)
{
    PDEVICE_OBJECT LowerDevice = Adapter->LowerDevice;
    NTSTATUS Status;

    DpiStopAdapter(Adapter, DpiAdapterRemoved);

    Status = Adapter->Driver->Ddi.DxgkDdiRemoveDevice(Adapter->MiniportContext);
    DPRINT1("DXGK: adapter %p removed, status 0x%lx\n", Adapter, Status);

    ExAcquireFastMutex(&DpiAdapterListLock);
    RemoveEntryList(&Adapter->Link);
    ExReleaseFastMutex(&DpiAdapterListLock);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    IoSkipCurrentIrpStackLocation(Irp);
    Status = IoCallDriver(LowerDevice, Irp);

    IoReleaseRemoveLockAndWait(&Adapter->RemoveLock, Irp);

    IoDetachDevice(LowerDevice);
    if (Adapter->DeviceRegistryPath.Buffer)
        ExFreePoolWithTag(Adapter->DeviceRegistryPath.Buffer, DXGK_TAG_DPI);
    Adapter->Signature = 0;
    IoDeleteDevice(Adapter->Fdo);
    return Status;
}

/* A brightness or other interface the miniport offers through DxgkDdiQueryInterface */
static
BOOLEAN
DpiQueryMiniportInterface(
    _In_ PDPI_ADAPTER Adapter,
    _In_ PIO_STACK_LOCATION IoStack,
    _Out_ PNTSTATUS Status)
{
    QUERY_INTERFACE Query;

    if (!Adapter->Driver->Ddi.DxgkDdiQueryInterface || Adapter->State != DpiAdapterStarted)
        return FALSE;

    Query.InterfaceType = IoStack->Parameters.QueryInterface.InterfaceType;
    Query.Size = IoStack->Parameters.QueryInterface.Size;
    Query.Version = IoStack->Parameters.QueryInterface.Version;
    Query.Interface = IoStack->Parameters.QueryInterface.Interface;
    Query.InterfaceSpecificData = IoStack->Parameters.QueryInterface.InterfaceSpecificData;
    *Status = Adapter->Driver->Ddi.DxgkDdiQueryInterface(Adapter->MiniportContext, &Query);
    return NT_SUCCESS(*Status);
}

/* DISPATCH *******************************************************************/

NTSTATUS
NTAPI
DpiDispatchPnp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PDPI_ADAPTER Adapter = DeviceObject->DeviceExtension;
    NTSTATUS Status;

    if (!Adapter || Adapter->Signature != DPI_ADAPTER_SIGNATURE || Adapter->Fdo != DeviceObject)
    {
        Status = Irp->IoStatus.Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    Status = IoAcquireRemoveLock(&Adapter->RemoveLock, Irp);
    if (!NT_SUCCESS(Status))
    {
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    switch (IoStack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
            Status = DpiForwardIrpSynchronous(Adapter->LowerDevice, Irp);
            if (NT_SUCCESS(Status))
            {
                Status = DpiStartAdapter(Adapter,
                                         IoStack->Parameters.StartDevice.AllocatedResources,
                                         IoStack->Parameters.StartDevice.AllocatedResourcesTranslated);
            }
            Irp->IoStatus.Status = Status;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            IoReleaseRemoveLock(&Adapter->RemoveLock, Irp);
            return Status;

        case IRP_MN_QUERY_STOP_DEVICE:
            /* A running display does not move its resources */
            Status = (Adapter->State == DpiAdapterStarted) ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
            if (!NT_SUCCESS(Status))
            {
                Irp->IoStatus.Status = Status;
                IoCompleteRequest(Irp, IO_NO_INCREMENT);
                IoReleaseRemoveLock(&Adapter->RemoveLock, Irp);
                return Status;
            }
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_STOP_DEVICE:
            DpiStopAdapter(Adapter, DpiAdapterStopped);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_QUERY_REMOVE_DEVICE:
        case IRP_MN_CANCEL_REMOVE_DEVICE:
        case IRP_MN_CANCEL_STOP_DEVICE:
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_SURPRISE_REMOVAL:
            DpiStopAdapter(Adapter, DpiAdapterSurpriseRemoved);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_REMOVE_DEVICE:
            return DpiRemoveAdapter(Adapter, Irp);

        case IRP_MN_QUERY_CAPABILITIES:
            /* The bus says which device state each system state allows */
            Status = DpiForwardIrpSynchronous(Adapter->LowerDevice, Irp);
            if (NT_SUCCESS(Status))
                DpiPowerCaptureCapabilities(Adapter, IoStack->Parameters.DeviceCapabilities.Capabilities);
            Irp->IoStatus.Status = Status;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            IoReleaseRemoveLock(&Adapter->RemoveLock, Irp);
            return Status;

        case IRP_MN_QUERY_INTERFACE:
            if (DpiQueryMiniportInterface(Adapter, IoStack, &Status))
            {
                Irp->IoStatus.Status = Status;
                IoCompleteRequest(Irp, IO_NO_INCREMENT);
                IoReleaseRemoveLock(&Adapter->RemoveLock, Irp);
                return Status;
            }
            break;

        default:
            break;
    }

    IoSkipCurrentIrpStackLocation(Irp);
    Status = IoCallDriver(Adapter->LowerDevice, Irp);
    IoReleaseRemoveLock(&Adapter->RemoveLock, Irp);
    return Status;
}
