/*
 * PROJECT:     NocturnalOS Intel Gen9 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Driver entry, PnP and the link to dxgkrnl
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "gen9.h"

#define NDEBUG
#include <debug.h>

GEN9_CONFIG Gen9Config;

/* DEVICES ********************************************************************/

typedef struct _GEN9_DEVICE
{
    USHORT DeviceId;
    PCWSTR Name;
} GEN9_DEVICE;

/* Gen9.5 GT2 parts, the IDs as i915 lists them (INTEL_CFL_*_GT2_IDS, INTEL_CML_GT2_IDS) */
static const GEN9_DEVICE Gen9Devices[] =
{
    { 0x3E91, L"Intel UHD Graphics 630 (Coffee Lake-S GT2)"  },
    { 0x3E92, L"Intel UHD Graphics 630 (Coffee Lake-S GT2)"  },
    { 0x3E98, L"Intel UHD Graphics 630 (Coffee Lake-S GT2)"  },
    { 0x3E96, L"Intel UHD Graphics P630 (Coffee Lake-S GT2)" },
    { 0x3E9A, L"Intel UHD Graphics P630 (Coffee Lake-S GT2)" },
    { 0x3E9B, L"Intel UHD Graphics 630 (Coffee Lake-H GT2)"  },
    { 0x3E94, L"Intel UHD Graphics P630 (Coffee Lake-H GT2)" },
    { 0x9BC5, L"Intel UHD Graphics 630 (Comet Lake-S GT2)"   },
    { 0x9BC8, L"Intel UHD Graphics 630 (Comet Lake-S GT2)"   },
    { 0x9BC2, L"Intel UHD Graphics (Comet Lake GT2)"         },
    { 0x9BC4, L"Intel UHD Graphics (Comet Lake-H GT2)"       },
    { 0x9BC6, L"Intel UHD Graphics P630 (Comet Lake GT2)"    },
    { 0x9BE6, L"Intel UHD Graphics P630 (Comet Lake GT2)"    },
    { 0x9BF6, L"Intel UHD Graphics P630 (Comet Lake GT2)"    },
};

PCWSTR
Gen9LookupDevice(
    _In_ USHORT DeviceId)
{
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(Gen9Devices); i++)
    {
        if (Gen9Devices[i].DeviceId == DeviceId)
            return Gen9Devices[i].Name;
    }

    return NULL;
}

/* IRP HELPERS ****************************************************************/

static
NTSTATUS
Gen9CompleteIrp(
    _In_ PIRP Irp,
    _In_ NTSTATUS Status)
{
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
NTSTATUS
NTAPI
Gen9SetEventCompletion(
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
Gen9ForwardAndWait(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ PIRP Irp)
{
    KEVENT Event;
    NTSTATUS Status;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, Gen9SetEventCompletion, &Event, TRUE, TRUE, TRUE);

    Status = IoCallDriver(Adapter->Lower, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = Irp->IoStatus.Status;
    }

    return Status;
}

/* PCI ************************************************************************/

NTSTATUS
Gen9QueryBusInterface(
    _In_ PGEN9_ADAPTER Adapter,
    _Out_ PBUS_INTERFACE_STANDARD Interface)
{
    IO_STATUS_BLOCK IoStatus;
    PIO_STACK_LOCATION Stack;
    KEVENT Event;
    NTSTATUS Status;
    PIRP Irp;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, Adapter->Lower, NULL, 0, NULL, &Event, &IoStatus);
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

    Status = IoCallDriver(Adapter->Lower, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    return Status;
}

static
PHYSICAL_ADDRESS
Gen9ReadBar(
    _In_reads_(0x60) const UCHAR *Config,
    _In_ ULONG Offset)
{
    PHYSICAL_ADDRESS Address;
    ULONG Low, High = 0;

    RtlCopyMemory(&Low, &Config[Offset], sizeof(ULONG));
    if ((Low & 0x6) == 0x4)
        RtlCopyMemory(&High, &Config[Offset + 4], sizeof(ULONG));

    Address.QuadPart = ((LONGLONG)High << 32) | (Low & ~0xFUL);
    return Address;
}

static
NTSTATUS
Gen9ReadPciConfig(
    _In_ PGEN9_ADAPTER Adapter)
{
    BUS_INTERFACE_STANDARD Bus;
    UCHAR Config[0x60];
    USHORT Command, NewCommand;
    NTSTATUS Status;

    RtlZeroMemory(&Bus, sizeof(Bus));
    Status = Gen9QueryBusInterface(Adapter, &Bus);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Gen9: no PCI bus interface (0x%lx)\n", Status);
        return Status;
    }

    if (Bus.GetBusData(Bus.Context, PCI_WHICHSPACE_CONFIG, Config, 0, sizeof(Config)) != sizeof(Config))
    {
        Status = STATUS_DEVICE_DATA_ERROR;
        goto Done;
    }

    RtlCopyMemory(&Adapter->VendorId, &Config[0x00], sizeof(USHORT));
    RtlCopyMemory(&Adapter->DeviceId, &Config[0x02], sizeof(USHORT));
    Adapter->RevisionId = Config[0x08];

    if (Adapter->VendorId == GEN9_SIM_HOST_VENDOR && Adapter->DeviceId == GEN9_SIM_HOST_DEVICE)
    {
        /* QEMU's edu device: none of its registers are used, sim.c plays the GT */
        Adapter->Simulated = TRUE;
        Status = STATUS_SUCCESS;
        goto Done;
    }

    RtlCopyMemory(&Adapter->Ggc, &Config[GEN9_PCI_GGC], sizeof(USHORT));
    RtlCopyMemory(&Adapter->Bdsm, &Config[GEN9_PCI_BDSM], sizeof(ULONG));

    /* GTTMMADR and GMADR are 64 bit memory BARs */
    Adapter->Bar0 = Gen9ReadBar(Config, GEN9_PCI_BAR0);
    Adapter->Gmadr = Gen9ReadBar(Config, GEN9_PCI_BAR2);

    /* The engines fetch from memory: bus mastering on */
    RtlCopyMemory(&Command, &Config[0x04], sizeof(USHORT));
    NewCommand = Command | PCI_ENABLE_MEMORY_SPACE | PCI_ENABLE_BUS_MASTER;
    if (NewCommand != Command)
        Bus.SetBusData(Bus.Context, PCI_WHICHSPACE_CONFIG, &NewCommand, 0x04, sizeof(NewCommand));

    Status = STATUS_SUCCESS;

Done:
    if (Bus.InterfaceDereference)
        Bus.InterfaceDereference(Bus.Context);
    return Status;
}

static
NTSTATUS
Gen9ParseResources(
    _In_ PGEN9_ADAPTER Adapter,
    _In_opt_ PCM_RESOURCE_LIST Translated)
{
    BOOLEAN HaveBar0 = FALSE;
    ULONG i, j;

    if (!Translated || !Translated->Count)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    for (i = 0; i < Translated->Count; i++)
    {
        PCM_PARTIAL_RESOURCE_LIST Partial = &Translated->List[i].PartialResourceList;

        for (j = 0; j < Partial->Count; j++)
        {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc = &Partial->PartialDescriptors[j];

            switch (Desc->Type)
            {
                case CmResourceTypeMemory:
                    /* GTTMMADR: the one at BAR 0, or failing that the 16 MB one */
                    if (Desc->u.Memory.Start.QuadPart == Adapter->Bar0.QuadPart ||
                        (!HaveBar0 && Desc->u.Memory.Length == GEN9_GTTMMADR_SIZE))
                    {
                        if (Desc->u.Memory.Length >= GEN9_GTTMMADR_SIZE)
                        {
                            Adapter->Bar0 = Desc->u.Memory.Start;
                            HaveBar0 = TRUE;
                        }
                    }
                    /* GMADR: the aperture the firmware frame buffer is seen through */
                    else if (Adapter->Gmadr.QuadPart &&
                             Desc->u.Memory.Start.QuadPart == Adapter->Gmadr.QuadPart)
                    {
                        Adapter->GmadrSize = Desc->u.Memory.Length;
                    }
                    break;

                case CmResourceTypeInterrupt:
                    if (!Adapter->HasLineInterrupt)
                    {
                        Adapter->IntVector = Desc->u.Interrupt.Vector;
                        Adapter->IntIrql = (KIRQL)Desc->u.Interrupt.Level;
                        Adapter->IntAffinity = Desc->u.Interrupt.Affinity;
                        Adapter->IntMode = (Desc->Flags & CM_RESOURCE_INTERRUPT_LATCHED) ? Latched : LevelSensitive;
                        Adapter->IntShared = (Desc->ShareDisposition == CmResourceShareShared);
                        Adapter->HasLineInterrupt = TRUE;
                    }
                    break;

                default:
                    break;
            }
        }
    }

    if (!HaveBar0)
    {
        DPRINT1("Gen9: no 16 MB GTTMMADR among the resources\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (!Adapter->GmadrSize)
    {
        /* The blitter will not reach the firmware frame buffer then */
        DPRINT1("Gen9: no aperture (GMADR) among the resources\n");
        Adapter->Gmadr.QuadPart = 0;
    }

    return STATUS_SUCCESS;
}

/* DXGKRNL ********************************************************************/

static
NTSTATUS
Gen9RegisterScheduler(
    _In_ PGEN9_ADAPTER Adapter)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(RXGK_DEVICE_NAME);
    PRXGK_KMD_REGISTRATION Registration;
    PDEVICE_OBJECT Device;
    PFILE_OBJECT File;
    IO_STATUS_BLOCK IoStatus;
    KEVENT Event;
    NTSTATUS Status;
    PIRP Irp;

    PAGED_CODE();

    Status = IoGetDeviceObjectPointer(&Name, FILE_READ_ATTRIBUTES, &File, &Device);
    if (!NT_SUCCESS(Status))
        return Status;

    Registration = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Registration), GEN9_TAG);
    if (!Registration)
    {
        ObDereferenceObject(File);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(Registration, sizeof(*Registration));
    Gen9FillKmdFunctions(Adapter, &Registration->Kmd);

    /* Internal, METHOD_NEITHER, from kernel mode: dxgkrnl reads the structure in place */
    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(IOCTL_RXGK_REGISTER_KMD, Device,
                                        Registration, sizeof(*Registration),
                                        NULL, 0, TRUE, &Event, &IoStatus);
    if (!Irp)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Exit;
    }

    Status = IoCallDriver(Device, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    if (NT_SUCCESS(Status))
    {
        if (Registration->Scheduler.Size != sizeof(RXGK_SCHEDULER_INTERFACE) ||
            Registration->Scheduler.Version != RXGK_KMD_INTERFACE_VERSION)
        {
            /* Nothing to undo with: an older dxgkrnl would not have taken it */
            Status = STATUS_REVISION_MISMATCH;
            goto Exit;
        }

        Adapter->Sched = Registration->Scheduler;
        Adapter->DxgkFile = File;
        File = NULL;
        Adapter->Registered = TRUE;
    }

Exit:
    ExFreePoolWithTag(Registration, GEN9_TAG);
    if (File)
        ObDereferenceObject(File);
    return Status;
}

static
VOID
NTAPI
Gen9WorkRoutine(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_opt_ PVOID Context)
{
    PGEN9_ADAPTER Adapter = Context;
    LARGE_INTEGER Due;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (Adapter->StopRequested)
        goto Done;

    if (!Adapter->Registered)
    {
        Status = Gen9RegisterScheduler(Adapter);

        /* dxgkrnl may simply not be there yet */
        if ((Status == STATUS_OBJECT_NAME_NOT_FOUND || Status == STATUS_OBJECT_PATH_NOT_FOUND ||
             Status == STATUS_NO_SUCH_DEVICE) &&
            ++Adapter->RetryCount < GEN9_REGISTER_RETRIES)
        {
            Due.QuadPart = -10000LL * GEN9_REGISTER_RETRY_MS;
            KeSetTimer(&Adapter->RetryTimer, Due, &Adapter->RetryDpc);
            return;
        }

        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Gen9: the GPU scheduler did not take the engines (0x%lx)\n", Status);
            goto Done;
        }

        DPRINT1("Gen9: RCS and BCS are with the GPU scheduler\n");
    }

    if (Gen9Config.Accel && !Adapter->StopRequested)
    {
        Status = Gen9AccelInitialize(Adapter);
        if (!NT_SUCCESS(Status))
            DPRINT1("Gen9: no blitter for the present (0x%lx)\n", Status);
    }

Done:
    KeSetEvent(&Adapter->WorkIdle, IO_NO_INCREMENT, FALSE);
}

static
VOID
NTAPI
Gen9RetryDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PGEN9_ADAPTER Adapter = DeferredContext;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    IoQueueWorkItem(Adapter->WorkItem, Gen9WorkRoutine, DelayedWorkQueue, Adapter);
}

/* START AND STOP *************************************************************/

static
VOID
Gen9StopDevice(
    _In_ PGEN9_ADAPTER Adapter)
{
    PAGED_CODE();

    /* The registration and self-test work item first */
    Adapter->StopRequested = TRUE;
    if (KeCancelTimer(&Adapter->RetryTimer))
        KeSetEvent(&Adapter->WorkIdle, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(&Adapter->WorkIdle, Executive, KernelMode, FALSE, NULL);

    /*
     * The scheduler takes the present back from win32k (it unbinds the
     * primary) and drains the engines; they keep reporting until it is done
     */
    if (Adapter->Registered)
        Adapter->Sched.StopAdapter(Adapter->Sched.Adapter);

    /* The context of the present goes while the scheduler still has the adapter */
    if (Adapter->Registered)
        Gen9AccelShutdown(Adapter);

    Gen9IrqDisconnect(Adapter);

    if (Adapter->Registered)
    {
        Adapter->Registered = FALSE;
        Adapter->Sched.CloseAdapter(Adapter->Sched.Adapter);
        RtlZeroMemory(&Adapter->Sched, sizeof(Adapter->Sched));
    }

    if (Adapter->DxgkFile)
    {
        ObDereferenceObject(Adapter->DxgkFile);
        Adapter->DxgkFile = NULL;
    }

    if (Gen9HasRegisters(Adapter))
    {
        Gen9EnginesShutdown(Adapter);
        Gen9GttShutdown(Adapter);
        Gen9ForcewakePut(Adapter);

        if (Adapter->Mmio)
        {
            MmUnmapIoSpace(Adapter->Mmio, GEN9_MMIO_SIZE);
            Adapter->Mmio = NULL;
        }

#if GEN9_SIMULATOR
        if (Adapter->Sim)
            Gen9SimDestroy(Adapter);
#endif
    }

    Adapter->Started = FALSE;
}

static
NTSTATUS
Gen9StartDevice(
    _In_ PGEN9_ADAPTER Adapter,
    _In_opt_ PCM_RESOURCE_LIST Translated)
{
    NTSTATUS Status;

    PAGED_CODE();

    Status = Gen9ReadPciConfig(Adapter);
    if (!NT_SUCCESS(Status))
        return Status;

    if (Adapter->Simulated)
    {
#if GEN9_SIMULATOR
        DPRINT1("Gen9: %04x:%04x is QEMU's edu device, the GT behind it is simulated\n",
                Adapter->VendorId, Adapter->DeviceId);

        /* What the simulated part looks like in its PCI configuration space */
        Adapter->VendorId = 0x8086;
        Adapter->DeviceId = GEN9_SIM_DEVICE_ID;
        Adapter->Ggc = GEN9_SIM_GGC;
        Adapter->Bdsm = 0;
        Adapter->Bar0.QuadPart = 0;
        Adapter->Gmadr.QuadPart = 0;
        Adapter->GmadrSize = 0;
        Adapter->Name = L"Intel UHD Graphics 630 (simulated)";
#else
        DPRINT1("Gen9: built without the simulator, nothing to do with the edu device\n");
        return STATUS_NOT_SUPPORTED;
#endif
    }
    else
    {
        Adapter->Name = (Adapter->VendorId == 0x8086) ? Gen9LookupDevice(Adapter->DeviceId) : NULL;
        if (!Adapter->Name)
        {
            DPRINT1("Gen9: %04x:%04x is not a GT this driver knows\n", Adapter->VendorId, Adapter->DeviceId);
            return STATUS_NOT_SUPPORTED;
        }

        Status = Gen9ParseResources(Adapter, Translated);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    DPRINT1("Gen9: %S, %04x:%04x rev %02x, GTTMMADR 0x%I64x, GMADR 0x%I64x (%I64u MB), GGC 0x%04x\n",
            Adapter->Name, Adapter->VendorId, Adapter->DeviceId, Adapter->RevisionId,
            Adapter->Bar0.QuadPart, Adapter->Gmadr.QuadPart, Adapter->GmadrSize >> 20, Adapter->Ggc);

    Adapter->StopRequested = FALSE;
    Adapter->RetryCount = 0;

#if GEN9_SIMULATOR
    if (Adapter->Simulated)
    {
        Status = Gen9SimCreate(Adapter);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    else
#endif
    {
        Adapter->Mmio = MmMapIoSpace(Adapter->Bar0, GEN9_MMIO_SIZE, MmNonCached);
        if (!Adapter->Mmio)
            return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = Gen9ForcewakeGet(Adapter);
    if (!NT_SUCCESS(Status))
        goto Fail;

    Gen9IrqReset(Adapter);

    Status = Gen9GttInitialize(Adapter);
    if (!NT_SUCCESS(Status))
        goto Fail;

    Status = Gen9EnginesInitialize(Adapter);
    if (!NT_SUCCESS(Status))
        goto Fail;

    Gen9IrqConnect(Adapter, TRUE);
    Gen9IrqEnable(Adapter);

    Adapter->Started = TRUE;

    /* dxgkrnl and the self-test at PASSIVE_LEVEL, out of the PnP thread */
    KeClearEvent(&Adapter->WorkIdle);
    IoQueueWorkItem(Adapter->WorkItem, Gen9WorkRoutine, DelayedWorkQueue, Adapter);
    return STATUS_SUCCESS;

Fail:
    Gen9StopDevice(Adapter);
    return Status;
}

/* DISPATCH *******************************************************************/

static
NTSTATUS
Gen9DispatchPnp(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;

    PAGED_CODE();

    Status = IoAcquireRemoveLock(&Adapter->RemoveLock, Irp);
    if (!NT_SUCCESS(Status))
        return Gen9CompleteIrp(Irp, Status);

    switch (IoStack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
            Status = Gen9ForwardAndWait(Adapter, Irp);
            if (NT_SUCCESS(Status))
            {
                Status = Gen9StartDevice(Adapter, IoStack->Parameters.StartDevice.AllocatedResourcesTranslated);
                if (!NT_SUCCESS(Status))
                    DPRINT1("Gen9: start failed (0x%lx)\n", Status);
            }
            Gen9CompleteIrp(Irp, Status);
            IoReleaseRemoveLock(&Adapter->RemoveLock, Irp);
            return Status;

        case IRP_MN_QUERY_STOP_DEVICE:
            /* No rebalancing: the GGTT region and the engines would have to move */
            Status = Gen9CompleteIrp(Irp, STATUS_UNSUCCESSFUL);
            IoReleaseRemoveLock(&Adapter->RemoveLock, Irp);
            return Status;

        case IRP_MN_QUERY_REMOVE_DEVICE:
        case IRP_MN_CANCEL_REMOVE_DEVICE:
        case IRP_MN_CANCEL_STOP_DEVICE:
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_STOP_DEVICE:
        case IRP_MN_SURPRISE_REMOVAL:
            if (IoStack->MinorFunction == IRP_MN_SURPRISE_REMOVAL)
                Adapter->Removed = TRUE;
            if (Adapter->Started)
                Gen9StopDevice(Adapter);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_REMOVE_DEVICE:
            IoReleaseRemoveLockAndWait(&Adapter->RemoveLock, Irp);

            if (Adapter->Started)
                Gen9StopDevice(Adapter);

            Irp->IoStatus.Status = STATUS_SUCCESS;
            IoSkipCurrentIrpStackLocation(Irp);
            Status = IoCallDriver(Adapter->Lower, Irp);

            IoDetachDevice(Adapter->Lower);
            IoFreeWorkItem(Adapter->WorkItem);
            IoDeleteDevice(Adapter->Self);
            return Status;

        default:
            break;
    }

    IoSkipCurrentIrpStackLocation(Irp);
    Status = IoCallDriver(Adapter->Lower, Irp);
    IoReleaseRemoveLock(&Adapter->RemoveLock, Irp);
    return Status;
}

static
NTSTATUS
NTAPI
Gen9Dispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PGEN9_ADAPTER Adapter = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);

    switch (IoStack->MajorFunction)
    {
        case IRP_MJ_PNP:
            return Gen9DispatchPnp(Adapter, Irp);

        case IRP_MJ_POWER:
            /* TODO: on D3 the GT loses everything, bring the engines back on D0 */
            PoStartNextPowerIrp(Irp);
            IoSkipCurrentIrpStackLocation(Irp);
            return PoCallDriver(Adapter->Lower, Irp);

        case IRP_MJ_SYSTEM_CONTROL:
            IoSkipCurrentIrpStackLocation(Irp);
            return IoCallDriver(Adapter->Lower, Irp);

        default:
            /* No user mode interface: everything goes through dxgkrnl */
            return Gen9CompleteIrp(Irp, STATUS_INVALID_DEVICE_REQUEST);
    }
}

static
NTSTATUS
NTAPI
Gen9AddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    PDEVICE_OBJECT Device;
    PGEN9_ADAPTER Adapter;
    NTSTATUS Status;

    PAGED_CODE();

    Status = IoCreateDevice(DriverObject, sizeof(GEN9_ADAPTER), NULL, FILE_DEVICE_VIDEO,
                            FILE_DEVICE_SECURE_OPEN, FALSE, &Device);
    if (!NT_SUCCESS(Status))
        return Status;

    Adapter = Device->DeviceExtension;
    RtlZeroMemory(Adapter, sizeof(*Adapter));
    Adapter->Self = Device;
    Adapter->Pdo = PhysicalDeviceObject;

    Adapter->WorkItem = IoAllocateWorkItem(Device);
    if (!Adapter->WorkItem)
    {
        IoDeleteDevice(Device);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Adapter->Lower = IoAttachDeviceToDeviceStack(Device, PhysicalDeviceObject);
    if (!Adapter->Lower)
    {
        IoFreeWorkItem(Adapter->WorkItem);
        IoDeleteDevice(Device);
        return STATUS_NO_SUCH_DEVICE;
    }

    IoInitializeRemoveLock(&Adapter->RemoveLock, GEN9_TAG, 0, 0);
    ExInitializeFastMutex(&Adapter->RegionLock);
    KeInitializeDpc(&Adapter->IrqDpc, Gen9IrqDpc, Adapter);
    KeInitializeDpc(&Adapter->PollDpc, Gen9PollDpc, Adapter);
    KeInitializeTimerEx(&Adapter->PollTimer, NotificationTimer);
    KeInitializeDpc(&Adapter->RetryDpc, Gen9RetryDpc, Adapter);
    KeInitializeTimerEx(&Adapter->RetryTimer, NotificationTimer);
    KeInitializeEvent(&Adapter->WorkIdle, NotificationEvent, TRUE);
    Gen9AccelPrepare(Adapter);

    Device->Flags |= (Adapter->Lower->Flags & DO_POWER_PAGABLE);
    Device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static
VOID
NTAPI
Gen9Unload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
}

/* HKLM\System\CurrentControlSet\Services\intelgen9\Parameters */
static
VOID
Gen9ReadConfig(
    _In_ PUNICODE_STRING RegistryPath)
{
    RTL_QUERY_REGISTRY_TABLE Table[2];
    ULONG DefaultAccel = 1;
    UNICODE_STRING Path;
    NTSTATUS Status;

    Gen9Config.Accel = DefaultAccel;

    Path.Length = 0;
    Path.MaximumLength = RegistryPath->Length + sizeof(L"\\Parameters");
    Path.Buffer = ExAllocatePoolWithTag(PagedPool, Path.MaximumLength, GEN9_TAG);
    if (!Path.Buffer)
        return;

    RtlCopyUnicodeString(&Path, RegistryPath);
    RtlAppendUnicodeToString(&Path, L"\\Parameters");
    Path.Buffer[Path.Length / sizeof(WCHAR)] = UNICODE_NULL;

    RtlZeroMemory(Table, sizeof(Table));
    Table[0].Flags = RTL_QUERY_REGISTRY_DIRECT;
    Table[0].Name = L"EnableAccel";
    Table[0].EntryContext = &Gen9Config.Accel;
    Table[0].DefaultType = REG_DWORD;
    Table[0].DefaultData = &DefaultAccel;
    Table[0].DefaultLength = sizeof(ULONG);

    Status = RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE | RTL_REGISTRY_OPTIONAL,
                                    Path.Buffer, Table, NULL, NULL);
    if (!NT_SUCCESS(Status))
        Gen9Config.Accel = DefaultAccel;

    ExFreePoolWithTag(Path.Buffer, GEN9_TAG);
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    ULONG i;

    Gen9ReadConfig(RegistryPath);

    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        DriverObject->MajorFunction[i] = Gen9Dispatch;
    DriverObject->DriverExtension->AddDevice = Gen9AddDevice;
    DriverObject->DriverUnload = Gen9Unload;

    DPRINT1("NocturnalOS Intel Gen9 graphics driver (UHD Graphics 630 family), blitter for the present %s\n",
            Gen9Config.Accel ? "on" : "off");
    return STATUS_SUCCESS;
}
