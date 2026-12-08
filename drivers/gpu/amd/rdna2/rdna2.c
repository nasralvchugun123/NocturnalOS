/*
 * PROJECT:     NocturnalOS AMD RDNA2 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Driver entry, PnP, settings, the log and the bring up
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "rdna2.h"

/*
 * Bring up runs in a work item, in three steps:
 *
 *   1. read only: the IP discovery table, the carve-out layout and the pipe
 *      the firmware lit; the mode device for gopdevice comes up
 *   2. wait for dxgkrnl: once it is there the registry and the disk take
 *      writes, so the stage marks and the log survive a hang
 *   3. GFXHUB, SMU, PSP, SDMA, then the scheduler and the present
 *
 * A stage that leaves its mark behind (the machine died in it) is off from
 * the next start on: Parameters\DisabledStages, a bit per stage.
 */

RDNA2_CONFIG Rdna2Config;

static const struct { USHORT DeviceId; PCWSTR Name; } Rdna2Devices[] =
{
    { 0x1506, L"AMD Radeon 610M (Mendocino)" },
};

/* LOG ************************************************************************/

static PCHAR Rdna2LogBuffer;
static ULONG Rdna2LogUsed;
static KSPIN_LOCK Rdna2LogLock;
static BOOLEAN Rdna2LogWrapped;

VOID
Rdna2Log(
    _In_z_ _Printf_format_string_ PCSTR Format,
    ...)
{
    CHAR Line[512];
    va_list Args;
    KIRQL OldIrql;
    SIZE_T Length;

    va_start(Args, Format);
    RtlStringCbVPrintfA(Line, sizeof(Line), Format, Args);
    va_end(Args);

    DbgPrint("%s", Line);

    if (!Rdna2LogBuffer)
        return;

    RtlStringCbLengthA(Line, sizeof(Line), &Length);

    KeAcquireSpinLock(&Rdna2LogLock, &OldIrql);
    if (Rdna2LogUsed + Length > RDNA2_LOG_SIZE)
    {
        /* Keeps the start, where the bring up is; drops the middle */
        Rdna2LogUsed = RDNA2_LOG_SIZE / 2;
        Rdna2LogWrapped = TRUE;
    }
    RtlCopyMemory(Rdna2LogBuffer + Rdna2LogUsed, Line, Length);
    Rdna2LogUsed += (ULONG)Length;
    KeReleaseSpinLock(&Rdna2LogLock, OldIrql);
}

/* HELPERS ********************************************************************/

VOID
Rdna2SleepMs(
    _In_ ULONG Ms)
{
    LARGE_INTEGER Due;

    if (KeGetCurrentIrql() >= DISPATCH_LEVEL)
    {
        KeStallExecutionProcessor(Ms * 1000);
        return;
    }

    Due.QuadPart = -10000LL * Ms;
    KeDelayExecutionThread(KernelMode, FALSE, &Due);
}

NTSTATUS
Rdna2LoadFirmware(
    _In_z_ PCWSTR Name,
    _Out_ PRDNA2_FIRMWARE Firmware)
{
    WCHAR Path[128];
    FILE_STANDARD_INFORMATION Info;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK IoStatus;
    UNICODE_STRING String;
    HANDLE File;
    NTSTATUS Status;

    PAGED_CODE();

    RtlZeroMemory(Firmware, sizeof(*Firmware));
    RtlStringCbPrintfW(Path, sizeof(Path), L"\\SystemRoot\\System32\\drivers\\%s", Name);
    RtlInitUnicodeString(&String, Path);
    InitializeObjectAttributes(&Attributes, &String, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

    Status = ZwCreateFile(&File, GENERIC_READ | SYNCHRONIZE, &Attributes, &IoStatus, NULL, FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(Status))
    {
        Rdna2Log("rdna2: no firmware %S (0x%lx)\n", Path, Status);
        return Status;
    }

    Status = ZwQueryInformationFile(File, &IoStatus, &Info, sizeof(Info), FileStandardInformation);
    if (!NT_SUCCESS(Status) || Info.EndOfFile.QuadPart < sizeof(FW_COMMON_HEADER) ||
        Info.EndOfFile.QuadPart > 4 * 1024 * 1024)
    {
        ZwClose(File);
        return NT_SUCCESS(Status) ? STATUS_INVALID_IMAGE_FORMAT : Status;
    }

    Firmware->Size = (ULONG)Info.EndOfFile.QuadPart;
    Firmware->Data = ExAllocatePoolWithTag(PagedPool, Firmware->Size, RDNA2_TAG);
    if (!Firmware->Data)
    {
        ZwClose(File);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = ZwReadFile(File, NULL, NULL, NULL, &IoStatus, Firmware->Data, Firmware->Size, NULL, NULL);
    ZwClose(File);
    if (!NT_SUCCESS(Status) || IoStatus.Information != Firmware->Size)
    {
        Rdna2FreeFirmware(Firmware);
        return NT_SUCCESS(Status) ? STATUS_END_OF_FILE : Status;
    }

    Rdna2Log("rdna2: firmware %S, %lu bytes, ucode version 0x%08lx\n", Name, Firmware->Size,
             ((FW_COMMON_HEADER *)Firmware->Data)->UcodeVersion);
    return STATUS_SUCCESS;
}

VOID
Rdna2FreeFirmware(
    _Inout_ PRDNA2_FIRMWARE Firmware)
{
    if (Firmware->Data)
        ExFreePoolWithTag(Firmware->Data, RDNA2_TAG);
    RtlZeroMemory(Firmware, sizeof(*Firmware));
}

/* SETTINGS AND STAGES ********************************************************/

static
VOID
Rdna2FlushParameters(VOID)
{
    OBJECT_ATTRIBUTES Attributes;
    HANDLE Key;

    InitializeObjectAttributes(&Attributes, &Rdna2Config.ParametersPath,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&Key, KEY_WRITE, &Attributes)))
    {
        ZwFlushKey(Key);
        ZwClose(Key);
    }
}

static
VOID
Rdna2WriteParameter(
    _In_z_ PCWSTR Name,
    _In_ ULONG Value)
{
    if (!Rdna2Config.ParametersPath.Buffer)
        return;

    RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, Rdna2Config.ParametersPath.Buffer);
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, Rdna2Config.ParametersPath.Buffer, (PWSTR)Name,
                          REG_DWORD, &Value, sizeof(Value));
    Rdna2FlushParameters();
}

static PCSTR const Rdna2StageNames[Rdna2StageCount] = { "none", "GFXHUB", "PSP", "SDMA", "mode set" };

BOOLEAN
Rdna2StageAllowed(
    _In_ RDNA2_STAGE Stage)
{
    return !(Rdna2Config.DisabledStages & (1UL << Stage));
}

VOID
Rdna2StageEnter(
    _In_ RDNA2_STAGE Stage)
{
    Rdna2Log("rdna2: stage %s begins\n", Rdna2StageNames[Stage]);
    
    Rdna2WriteParameter(L"StageInProgress", Stage);
}

VOID
Rdna2StageLeave(
    _In_ RDNA2_STAGE Stage)
{
    Rdna2WriteParameter(L"StageInProgress", 0);
    Rdna2Log("rdna2: stage %s done\n", Rdna2StageNames[Stage]);
    
}

static
VOID
Rdna2ReadConfig(
    _In_ PUNICODE_STRING RegistryPath)
{
    RTL_QUERY_REGISTRY_TABLE Table[7];
    ULONG One = 1, Zero = 0, Stage = 0;
    PUNICODE_STRING Path = &Rdna2Config.ParametersPath;

    Rdna2Config.Engines = 1;
    Rdna2Config.Accel = 1;
    Rdna2Config.Flip = 1;
    /* Off until the DSCL path shows a picture on the Lenovo: a stale 800x600 default picked it at boot */
    Rdna2Config.Modes = 0;
    Rdna2Config.DisabledStages = 0;

    Path->Length = 0;
    Path->MaximumLength = RegistryPath->Length + sizeof(L"\\Parameters");
    Path->Buffer = ExAllocatePoolWithTag(PagedPool, Path->MaximumLength, RDNA2_TAG);
    if (!Path->Buffer)
        return;

    RtlCopyUnicodeString(Path, RegistryPath);
    RtlAppendUnicodeToString(Path, L"\\Parameters");
    Path->Buffer[Path->Length / sizeof(WCHAR)] = UNICODE_NULL;

    RtlZeroMemory(Table, sizeof(Table));
    Table[0].Flags = RTL_QUERY_REGISTRY_DIRECT;
    Table[0].Name = L"EnableEngines";
    Table[0].EntryContext = &Rdna2Config.Engines;
    Table[0].DefaultType = REG_DWORD;
    Table[0].DefaultData = &One;
    Table[0].DefaultLength = sizeof(ULONG);
    Table[1] = Table[0];
    Table[1].Name = L"EnableAccel";
    Table[1].EntryContext = &Rdna2Config.Accel;
    Table[2] = Table[0];
    Table[2].Name = L"EnableModes";
    Table[2].EntryContext = &Rdna2Config.Modes;
    Table[2].DefaultData = &Zero;
    Table[3] = Table[0];
    Table[3].Name = L"DisabledStages";
    Table[3].EntryContext = &Rdna2Config.DisabledStages;
    Table[3].DefaultData = &Zero;
    Table[4] = Table[0];
    Table[4].Name = L"StageInProgress";
    Table[4].EntryContext = &Stage;
    Table[4].DefaultData = &Zero;
    Table[5] = Table[0];
    Table[5].Name = L"EnableFlip";
    Table[5].EntryContext = &Rdna2Config.Flip;

    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE | RTL_REGISTRY_OPTIONAL, Path->Buffer, Table, NULL, NULL);

    if (Stage > Rdna2StageNone && Stage < Rdna2StageCount)
    {
        /* The last start died in it */
        Rdna2Config.DisabledStages |= 1UL << Stage;
        Rdna2WriteParameter(L"DisabledStages", Rdna2Config.DisabledStages);
        Rdna2WriteParameter(L"StageInProgress", 0);
        Rdna2Log("rdna2: the last start never left stage %s: it stays off (DisabledStages 0x%lx)\n",
                 Rdna2StageNames[Stage], Rdna2Config.DisabledStages);
    }
}

/* PCI ************************************************************************/

static
NTSTATUS
NTAPI
Rdna2SetEventCompletion(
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
Rdna2ForwardAndWait(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ PIRP Irp)
{
    KEVENT Event;
    NTSTATUS Status;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, Rdna2SetEventCompletion, &Event, TRUE, TRUE, TRUE);

    Status = IoCallDriver(Adapter->Lower, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = Irp->IoStatus.Status;
    }
    return Status;
}

static
NTSTATUS
Rdna2CompleteIrp(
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
Rdna2QueryBusInterface(
    _In_ PRDNA2_ADAPTER Adapter,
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
ULONGLONG
Rdna2ReadBar(
    _In_reads_(0x40) const UCHAR *Config,
    _In_ ULONG Offset)
{
    ULONG Low, High = 0;

    RtlCopyMemory(&Low, &Config[Offset], sizeof(ULONG));
    if ((Low & 0x6) == 0x4)
        RtlCopyMemory(&High, &Config[Offset + 4], sizeof(ULONG));
    return ((ULONGLONG)High << 32) | (Low & ~0xFUL);
}

static
NTSTATUS
Rdna2ReadPciConfig(
    _In_ PRDNA2_ADAPTER Adapter)
{
    BUS_INTERFACE_STANDARD Bus;
    UCHAR Config[0x40];
    USHORT Command, NewCommand;
    NTSTATUS Status;

    RtlZeroMemory(&Bus, sizeof(Bus));
    Status = Rdna2QueryBusInterface(Adapter, &Bus);
    if (!NT_SUCCESS(Status))
        return Status;

    if (Bus.GetBusData(Bus.Context, PCI_WHICHSPACE_CONFIG, Config, 0, sizeof(Config)) != sizeof(Config))
    {
        Status = STATUS_DEVICE_DATA_ERROR;
        goto Done;
    }

    RtlCopyMemory(&Adapter->VendorId, &Config[0x00], sizeof(USHORT));
    RtlCopyMemory(&Adapter->DeviceId, &Config[0x02], sizeof(USHORT));
    Adapter->RevisionId = Config[0x08];
    Adapter->VramBar.QuadPart = (LONGLONG)Rdna2ReadBar(Config, 0x10);
    Adapter->MmioBar.QuadPart = (LONGLONG)Rdna2ReadBar(Config, 0x24);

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
Rdna2ParseResources(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_opt_ PCM_RESOURCE_LIST Translated)
{
    ULONG i, j;

    if (!Translated)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    for (i = 0; i < Translated->Count; i++)
    {
        PCM_PARTIAL_RESOURCE_LIST Partial = &Translated->List[i].PartialResourceList;

        for (j = 0; j < Partial->Count; j++)
        {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc = &Partial->PartialDescriptors[j];
            ULONGLONG Length;

            if (Desc->Type != CmResourceTypeMemory && Desc->Type != CmResourceTypeMemoryLarge)
                continue;

            Length = Desc->u.Memory.Length;
            if (Desc->Flags & CM_RESOURCE_MEMORY_LARGE_40)
                Length <<= 8;
            else if (Desc->Flags & CM_RESOURCE_MEMORY_LARGE_48)
                Length <<= 16;
            else if (Desc->Flags & CM_RESOURCE_MEMORY_LARGE_64)
                Length <<= 32;

            if (Desc->u.Memory.Start.QuadPart == Adapter->MmioBar.QuadPart)
                Adapter->MmioSize = (ULONG)min(Length, 0x100000);
            else if (Desc->u.Memory.Start.QuadPart == Adapter->VramBar.QuadPart)
                Adapter->VramBarSize = Length;
        }
    }

    if (Adapter->MmioSize < RDNA2_MMIO_MIN)
    {
        Rdna2Log("rdna2: no register BAR among the resources (BAR 5 at 0x%I64x)\n", Adapter->MmioBar.QuadPart);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    return STATUS_SUCCESS;
}

/* DXGKRNL ********************************************************************/

static
BOOLEAN
Rdna2DxgkrnlPresent(VOID)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(RXGK_DEVICE_NAME);
    PDEVICE_OBJECT Device;
    PFILE_OBJECT File;

    if (!NT_SUCCESS(IoGetDeviceObjectPointer(&Name, FILE_READ_ATTRIBUTES, &File, &Device)))
        return FALSE;
    ObDereferenceObject(File);
    return TRUE;
}

static
NTSTATUS
Rdna2RegisterScheduler(
    _In_ PRDNA2_ADAPTER Adapter)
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

    Registration = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Registration), RDNA2_TAG);
    if (!Registration)
    {
        ObDereferenceObject(File);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(Registration, sizeof(*Registration));
    Rdna2FillKmdFunctions(Adapter, &Registration->Kmd);

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(IOCTL_RXGK_REGISTER_KMD, Device, Registration, sizeof(*Registration),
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
            Status = STATUS_REVISION_MISMATCH;
            goto Exit;
        }

        Adapter->Sched = Registration->Scheduler;
        Adapter->DxgkFile = File;
        File = NULL;
        Adapter->Registered = TRUE;
    }

Exit:
    ExFreePoolWithTag(Registration, RDNA2_TAG);
    if (File)
        ObDereferenceObject(File);
    return Status;
}

/* BRING UP *******************************************************************/

typedef enum _RDNA2_PHASE
{
    Rdna2PhaseProbe = 0,
    Rdna2PhaseWaitSystem,
    Rdna2PhaseEngines,
    Rdna2PhaseDone
} RDNA2_PHASE;

static
VOID
Rdna2Probe(
    _In_ PRDNA2_ADAPTER Adapter)
{
    NTSTATUS Status;

    Status = Rdna2Discover(Adapter);
    if (NT_SUCCESS(Status))
        Status = Rdna2GmcReadLayout(Adapter);
    if (!NT_SUCCESS(Status))
    {
        Rdna2Log("rdna2: probe failed (0x%lx), the GPU is left alone\n", Status);
        return;
    }

    Status = Rdna2DcnInitialize(Adapter);
    if (NT_SUCCESS(Status))
    {
        Adapter->HardwareUp = TRUE;
        Status = Rdna2ModeDeviceCreate(Adapter);
        Rdna2Log("rdna2: %lu modes for gopdevice (0x%lx)\n", Adapter->Display.ModeCount, Status);
    }
}

static
VOID
Rdna2BringUpEngines(
    _In_ PRDNA2_ADAPTER Adapter)
{
    NTSTATUS Status;

    if (!Rdna2Config.Engines || !Adapter->Discovered)
    {
        Rdna2Log("rdna2: engines off (EnableEngines %lu)\n", Rdna2Config.Engines);
        return;
    }

    if (!Rdna2StageAllowed(Rdna2StageGmc) || !Rdna2StageAllowed(Rdna2StagePsp) ||
        !Rdna2StageAllowed(Rdna2StageSdma))
    {
        Rdna2Log("rdna2: engines off: a stage hung before (DisabledStages 0x%lx)\n", Rdna2Config.DisabledStages);
        return;
    }

    /* First: with GFXOFF allowed the GC registers could be powered down under the writes */
    Status = Rdna2SmuInitialize(Adapter);
    if (!NT_SUCCESS(Status))
    {
        Rdna2Log("rdna2: no SMU (0x%lx), engines off\n", Status);
        return;
    }

    Rdna2StageEnter(Rdna2StageGmc);
    Status = Rdna2GmcInitialize(Adapter);
    Rdna2StageLeave(Rdna2StageGmc);
    if (!NT_SUCCESS(Status))
    {
        Rdna2Log("rdna2: GFXHUB setup failed (0x%lx)\n", Status);
        return;
    }

    Rdna2StageEnter(Rdna2StagePsp);
    Status = Rdna2PspLoadFirmware(Adapter);
    Rdna2StageLeave(Rdna2StagePsp);
    if (!NT_SUCCESS(Status))
    {
        Rdna2Log("rdna2: microcode loading failed (0x%lx)\n", Status);
        return;
    }

    Rdna2StageEnter(Rdna2StageSdma);
    Status = Rdna2SdmaInitialize(Adapter);
    Rdna2StageLeave(Rdna2StageSdma);
    if (!NT_SUCCESS(Status))
    {
        Rdna2Log("rdna2: SDMA0 did not come up (0x%lx)\n", Status);
        return;
    }

    Status = Rdna2RegisterScheduler(Adapter);
    if (!NT_SUCCESS(Status))
    {
        Rdna2Log("rdna2: the GPU scheduler did not take SDMA0 (0x%lx)\n", Status);
        return;
    }
    Rdna2Log("rdna2: SDMA0 is with the GPU scheduler\n");

    if (Rdna2Config.Accel)
    {
        Status = Rdna2AccelInitialize(Adapter);
        if (!NT_SUCCESS(Status))
            Rdna2Log("rdna2: no SDMA for the present (0x%lx)\n", Status);
    }
}

static ULONG Rdna2Phase;

static
VOID
NTAPI
Rdna2WorkRoutine(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_opt_ PVOID Context)
{
    PRDNA2_ADAPTER Adapter = Context;
    LARGE_INTEGER Due;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (Adapter->StopRequested)
        goto Done;

    if (Rdna2Phase == Rdna2PhaseProbe)
    {
        Rdna2Probe(Adapter);
        
        Rdna2Phase = Adapter->Discovered ? Rdna2PhaseWaitSystem : Rdna2PhaseDone;
    }

    if (Rdna2Phase == Rdna2PhaseWaitSystem)
    {
        if (!Rdna2DxgkrnlPresent() && ++Adapter->RetryCount < RDNA2_REGISTER_RETRIES)
        {
            Due.QuadPart = -10000LL * RDNA2_REGISTER_RETRY_MS;
            KeSetTimer(&Adapter->RetryTimer, Due, &Adapter->RetryDpc);
            return;
        }
        Rdna2Phase = Rdna2PhaseEngines;
    }

    if (Rdna2Phase == Rdna2PhaseEngines)
    {
        Rdna2BringUpEngines(Adapter);
        Rdna2Phase = Rdna2PhaseDone;
        
    }

Done:
    KeSetEvent(&Adapter->WorkIdle, IO_NO_INCREMENT, FALSE);
}

static
VOID
NTAPI
Rdna2RetryDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PRDNA2_ADAPTER Adapter = DeferredContext;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    IoQueueWorkItem(Adapter->WorkItem, Rdna2WorkRoutine, DelayedWorkQueue, Adapter);
}

/* START AND STOP *************************************************************/

static
VOID
Rdna2StopDevice(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PAGED_CODE();

    Adapter->StopRequested = TRUE;
    if (KeCancelTimer(&Adapter->RetryTimer))
        KeSetEvent(&Adapter->WorkIdle, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(&Adapter->WorkIdle, Executive, KernelMode, FALSE, NULL);

    if (Adapter->Registered)
        Adapter->Sched.StopAdapter(Adapter->Sched.Adapter);
    if (Adapter->Registered)
        Rdna2AccelShutdown(Adapter);

    Rdna2SdmaShutdown(Adapter);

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

    Rdna2ModeDeviceDelete(Adapter);
    Rdna2DcnShutdown(Adapter);
    Rdna2GmcShutdown(Adapter);
    Adapter->HardwareUp = FALSE;

    if (Adapter->Mmio)
    {
        MmUnmapIoSpace(Adapter->Mmio, Adapter->MmioSize);
        Adapter->Mmio = NULL;
    }

    
    Adapter->Started = FALSE;
}

static
NTSTATUS
Rdna2StartDevice(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_opt_ PCM_RESOURCE_LIST Translated)
{
    NTSTATUS Status;
    ULONG i;

    PAGED_CODE();

    Status = Rdna2ReadPciConfig(Adapter);
    if (!NT_SUCCESS(Status))
        return Status;

    Adapter->Name = NULL;
    for (i = 0; Adapter->VendorId == 0x1002 && i < RTL_NUMBER_OF(Rdna2Devices); i++)
    {
        if (Rdna2Devices[i].DeviceId == Adapter->DeviceId)
            Adapter->Name = Rdna2Devices[i].Name;
    }
    if (!Adapter->Name)
    {
        Rdna2Log("rdna2: %04x:%04x is not a GPU this driver knows\n", Adapter->VendorId, Adapter->DeviceId);
        return STATUS_NOT_SUPPORTED;
    }

    Status = Rdna2ParseResources(Adapter, Translated);
    if (!NT_SUCCESS(Status))
        return Status;

    Rdna2Log("rdna2: %S, %04x:%04x rev %02x, VRAM BAR 0x%I64x (%I64u MB), registers 0x%I64x (%lu KB)\n",
             Adapter->Name, Adapter->VendorId, Adapter->DeviceId, Adapter->RevisionId,
             Adapter->VramBar.QuadPart, Adapter->VramBarSize >> 20, Adapter->MmioBar.QuadPart,
             Adapter->MmioSize >> 10);

    Adapter->Mmio = MmMapIoSpace(Adapter->MmioBar, Adapter->MmioSize, MmNonCached);
    if (!Adapter->Mmio)
        return STATUS_INSUFFICIENT_RESOURCES;

    Adapter->StopRequested = FALSE;
    Adapter->RetryCount = 0;
    Adapter->Started = TRUE;
    Rdna2Phase = Rdna2PhaseProbe;

    KeClearEvent(&Adapter->WorkIdle);
    IoQueueWorkItem(Adapter->WorkItem, Rdna2WorkRoutine, DelayedWorkQueue, Adapter);
    return STATUS_SUCCESS;
}

/* DISPATCH *******************************************************************/

static
NTSTATUS
Rdna2DispatchPnp(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;

    PAGED_CODE();

    Status = IoAcquireRemoveLock(&Adapter->RemoveLock, Irp);
    if (!NT_SUCCESS(Status))
        return Rdna2CompleteIrp(Irp, Status);

    switch (IoStack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
            Status = Rdna2ForwardAndWait(Adapter, Irp);
            if (NT_SUCCESS(Status))
            {
                Status = Rdna2StartDevice(Adapter, IoStack->Parameters.StartDevice.AllocatedResourcesTranslated);
                if (!NT_SUCCESS(Status))
                    Rdna2Log("rdna2: start failed (0x%lx)\n", Status);
            }
            Rdna2CompleteIrp(Irp, Status);
            IoReleaseRemoveLock(&Adapter->RemoveLock, Irp);
            return Status;

        case IRP_MN_QUERY_STOP_DEVICE:
        case IRP_MN_QUERY_REMOVE_DEVICE:
            /* The PSP holds the TMR and the display the carve-out: no rebalancing */
            Status = Rdna2CompleteIrp(Irp, STATUS_UNSUCCESSFUL);
            IoReleaseRemoveLock(&Adapter->RemoveLock, Irp);
            return Status;

        case IRP_MN_CANCEL_REMOVE_DEVICE:
        case IRP_MN_CANCEL_STOP_DEVICE:
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_STOP_DEVICE:
        case IRP_MN_SURPRISE_REMOVAL:
            if (IoStack->MinorFunction == IRP_MN_SURPRISE_REMOVAL)
                Adapter->Removed = TRUE;
            if (Adapter->Started)
                Rdna2StopDevice(Adapter);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_REMOVE_DEVICE:
            IoReleaseRemoveLockAndWait(&Adapter->RemoveLock, Irp);

            if (Adapter->Started)
                Rdna2StopDevice(Adapter);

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
Rdna2Dispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PRDNA2_ADAPTER Adapter;
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);

    if (Rdna2IsModeDevice(DeviceObject))
        return Rdna2ModeDispatch(DeviceObject, Irp);

    Adapter = DeviceObject->DeviceExtension;

    switch (IoStack->MajorFunction)
    {
        case IRP_MJ_PNP:
            return Rdna2DispatchPnp(Adapter, Irp);

        case IRP_MJ_POWER:
            /* TODO: on D3 the PSP and SDMA lose everything */
            PoStartNextPowerIrp(Irp);
            IoSkipCurrentIrpStackLocation(Irp);
            return PoCallDriver(Adapter->Lower, Irp);

        case IRP_MJ_SYSTEM_CONTROL:
            IoSkipCurrentIrpStackLocation(Irp);
            return IoCallDriver(Adapter->Lower, Irp);

        default:
            return Rdna2CompleteIrp(Irp, STATUS_INVALID_DEVICE_REQUEST);
    }
}

static
NTSTATUS
NTAPI
Rdna2AddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    PDEVICE_OBJECT Device;
    PRDNA2_ADAPTER Adapter;
    NTSTATUS Status;

    PAGED_CODE();

    Status = IoCreateDevice(DriverObject, sizeof(RDNA2_ADAPTER), NULL, FILE_DEVICE_VIDEO,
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

    IoInitializeRemoveLock(&Adapter->RemoveLock, RDNA2_TAG, 0, 0);
    KeInitializeSpinLock(&Adapter->IndirectLock);
    KeInitializeSpinLock(&Adapter->Sdma.Lock);
    ExInitializeFastMutex(&Adapter->GartLock);
    ExInitializeFastMutex(&Adapter->Display.Lock);
    KeInitializeDpc(&Adapter->PollDpc, Rdna2PollDpc, Adapter);
    KeInitializeTimerEx(&Adapter->PollTimer, NotificationTimer);
    KeInitializeDpc(&Adapter->RetryDpc, Rdna2RetryDpc, Adapter);
    KeInitializeTimerEx(&Adapter->RetryTimer, NotificationTimer);
    KeInitializeEvent(&Adapter->WorkIdle, NotificationEvent, TRUE);
    Rdna2AccelPrepare(Adapter);

    Device->Flags |= (Adapter->Lower->Flags & DO_POWER_PAGABLE);
    Device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static
VOID
NTAPI
Rdna2Unload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    ULONG i;

    KeInitializeSpinLock(&Rdna2LogLock);
    Rdna2LogBuffer = ExAllocatePoolWithTag(NonPagedPool, RDNA2_LOG_SIZE, RDNA2_TAG);
    Rdna2LogUsed = 0;

    Rdna2ReadConfig(RegistryPath);

    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        DriverObject->MajorFunction[i] = Rdna2Dispatch;
    DriverObject->DriverExtension->AddDevice = Rdna2AddDevice;
    DriverObject->DriverUnload = Rdna2Unload;

    Rdna2Log("NocturnalOS AMD RDNA2 graphics driver: engines %s, present %s, modes %s, disabled stages 0x%lx\n",
             Rdna2Config.Engines ? "on" : "off", Rdna2Config.Accel ? "on" : "off",
             Rdna2Config.Modes ? "on" : "off", Rdna2Config.DisabledStages);
    return STATUS_SUCCESS;
}
