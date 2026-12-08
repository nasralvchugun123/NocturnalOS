/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The software adapter, its VidPn source and the emulated vertical blank
 * COPYRIGHT:   Copyright 2026 Nasravchugun
 */

#include "dxgkrnl.h"

#define NDEBUG
#include <debug.h>

DXGK_ADAPTER DxgkAdapter;

/* {4E4F4354-5855-524E-414C-4F5344584700} "NOCTURNALOSDXG" */
static const GUID DxgkAdapterGuid =
    { 0x4E4F4354, 0x5855, 0x524E, { 0x41, 0x4C, 0x4F, 0x53, 0x44, 0x58, 0x47, 0x00 } };

/* How many lines the blanking interval is taken to last, in parts of the height */
#define DXGK_VBLANK_LINES(Height)   (((Height) / 22) + 1)

/* VERTICAL BLANK *************************************************************/

VOID
DxgkSourceCatchUp(
    _Inout_ PDXGK_SOURCE Source,
    _In_ LONGLONG NowQpc)
{
    LONGLONG Missed;

    if (!Source->Parked || Source->PeriodQpc <= 0)
        return;

    Missed = (NowQpc - Source->LastVBlankQpc.QuadPart) / Source->PeriodQpc;
    if (Missed > 0)
    {
        Source->VBlankCount += (ULONGLONG)Missed;
        Source->LastVBlankQpc.QuadPart += Missed * Source->PeriodQpc;
    }
}

static
VOID
DxgkSourceArm(
    _In_ PDXGK_SOURCE Source,
    _In_ LONGLONG NowQpc)
{
    LARGE_INTEGER Due;
    LONGLONG Delta;

    /* Keep the phase: the next blank is one period after the last ideal one.
     * When that is already over (a long stall), start over from now */
    Source->NextQpc += Source->PeriodQpc;
    Delta = Source->NextQpc - NowQpc;
    if (Delta <= 0 || Delta > 4 * Source->PeriodQpc)
    {
        Source->NextQpc = NowQpc + Source->PeriodQpc;
        Delta = Source->PeriodQpc;
    }

    Due.QuadPart = -((Delta * 10000000LL) / Source->QpcFrequency.QuadPart);
    if (Due.QuadPart > -10000)
        Due.QuadPart = -10000;

    KeSetTimer(&Source->Timer, Due, &Source->Dpc);
}

static
VOID
NTAPI
DxgkVBlankDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID Arg1,
    _In_opt_ PVOID Arg2)
{
    PDXGK_SOURCE Source = Context;
    LARGE_INTEGER Now;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);

    Now = KeQueryPerformanceCounter(NULL);

    KeAcquireSpinLockAtDpcLevel(&Source->Lock);
    if (!Source->Running)
    {
        KeReleaseSpinLockFromDpcLevel(&Source->Lock);
        return;
    }

    Source->VBlankCount++;
    Source->LastVBlankQpc = Now;

    /* A blank nobody waits for costs a wakeup all the same: after a quarter
     * of a second without a wait the clock parks, the next wait restarts it */
    if (Source->cWaits != Source->cWaitsSeen)
    {
        Source->cWaitsSeen = Source->cWaits;
        Source->cQuietBlanks = 0;
    }

    if (++Source->cQuietBlanks >= Source->cParkAfter)
        Source->Parked = TRUE;
    else
        DxgkSourceArm(Source, Now.QuadPart);
    KeReleaseSpinLockFromDpcLevel(&Source->Lock);

    /* Everybody who waits for this blank goes, late comers take the next */
    KePulseEvent(&Source->VBlankEvent, IO_NO_INCREMENT, FALSE);
}

static
VOID
DxgkSourceStop(
    _In_ PDXGK_SOURCE Source)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&Source->Lock, &OldIrql);
    Source->Running = FALSE;
    KeReleaseSpinLock(&Source->Lock, OldIrql);

    KeCancelTimer(&Source->Timer);
    KeFlushQueuedDpcs();
}

static
VOID
DxgkSourceStart(
    _In_ PDXGK_SOURCE Source)
{
    KIRQL OldIrql;
    LARGE_INTEGER Now;
    ULONG Hz = Source->Mode.RefreshHz;

    if (Hz < 24)
        Hz = 60;
    if (Hz > 360)
        Hz = 360;

    Now = KeQueryPerformanceCounter(&Source->QpcFrequency);

    KeAcquireSpinLock(&Source->Lock, &OldIrql);
    Source->PeriodQpc = Source->QpcFrequency.QuadPart / Hz;
    if (Source->PeriodQpc < 1)
        Source->PeriodQpc = 1;
    Source->NextQpc = Now.QuadPart;
    Source->LastVBlankQpc = Now;
    Source->Parked = FALSE;
    Source->cQuietBlanks = 0;
    Source->cParkAfter = max(Hz / 4, 8);
    Source->Running = TRUE;
    DxgkSourceArm(Source, Now.QuadPart);
    KeReleaseSpinLock(&Source->Lock, OldIrql);
}

VOID
DxgkAdapterInitialize(VOID)
{
    ULONG i;

    RtlZeroMemory(&DxgkAdapter, sizeof(DxgkAdapter));
    /* Unique for this boot is all a LUID has to be */
    {
        LARGE_INTEGER Now = KeQueryPerformanceCounter(NULL);

        DxgkAdapter.Luid.LowPart = Now.LowPart | 1;
        DxgkAdapter.Luid.HighPart = 0x4E4F43; /* 'NOC' */
    }
    RtlStringCbCopyW(DxgkAdapter.Description,
                     sizeof(DxgkAdapter.Description),
                     L"NocturnalOS Software Display Adapter");

    for (i = 0; i < DXGK_MAX_SOURCES; i++)
    {
        PDXGK_SOURCE Source = &DxgkAdapter.Source[i];

        Source->Id = i;
        KeInitializeTimer(&Source->Timer);
        KeInitializeDpc(&Source->Dpc, DxgkVBlankDpc, Source);
        KeInitializeEvent(&Source->VBlankEvent, NotificationEvent, FALSE);
        KeInitializeSpinLock(&Source->Lock);
    }
}

VOID
DxgkAdapterShutdown(VOID)
{
    ULONG i;

    for (i = 0; i < DXGK_MAX_SOURCES; i++)
    {
        if (DxgkAdapter.Source[i].Running)
            DxgkSourceStop(&DxgkAdapter.Source[i]);
    }
}

PDXGK_SOURCE
DxgkGetSource(
    _In_ ULONG VidPnSourceId)
{
    if (VidPnSourceId >= DXGK_MAX_SOURCES)
        return NULL;

    return &DxgkAdapter.Source[VidPnSourceId];
}

/* KERNEL INTERFACE ***********************************************************/

NTSTATUS
NTAPI
DxgkSetDisplayMode(
    _In_ ULONG VidPnSourceId,
    _In_ const RXGK_DISPLAY_MODE *Mode)
{
    PDXGK_SOURCE Source = DxgkGetSource(VidPnSourceId);

    if (!Source || !Mode || !Mode->Width || !Mode->Height)
        return STATUS_INVALID_PARAMETER;

    DxgkLock();

    if (Source->Running)
        DxgkSourceStop(Source);

    Source->Mode = *Mode;
    Source->ModeValid = TRUE;
    DxgkSourceStart(Source);

    DxgkUnlock();

    DPRINT1("DXGK: source %lu is %lux%lu %lu bpp at %lu Hz\n",
            VidPnSourceId, Mode->Width, Mode->Height, Mode->BitsPerPixel, Mode->RefreshHz);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
DxgkWaitForVBlank(
    _In_ ULONG VidPnSourceId,
    _In_ ULONG TimeoutMs)
{
    PDXGK_SOURCE Source = DxgkGetSource(VidPnSourceId);
    LARGE_INTEGER Timeout, Now;
    KIRQL OldIrql;

    if (!Source)
        return STATUS_INVALID_PARAMETER;

    if (!TimeoutMs)
        TimeoutMs = 100;
    Timeout.QuadPart = -(LONGLONG)TimeoutMs * 10000;

    if (!Source->Running)
    {
        /* No clock yet: pace the caller at about 60 Hz all the same */
        Timeout.QuadPart = -166667;
        KeDelayExecutionThread(KernelMode, FALSE, &Timeout);
        return STATUS_SUCCESS;
    }

    KeAcquireSpinLock(&Source->Lock, &OldIrql);
    Source->cWaits++;
    if (Source->Parked && Source->Running)
    {
        /* Same phase as if it had never stopped */
        Now = KeQueryPerformanceCounter(NULL);
        DxgkSourceCatchUp(Source, Now.QuadPart);
        Source->Parked = FALSE;
        Source->cQuietBlanks = 0;
        Source->NextQpc = Source->LastVBlankQpc.QuadPart;
        DxgkSourceArm(Source, Now.QuadPart);
    }
    KeReleaseSpinLock(&Source->Lock, OldIrql);

    return KeWaitForSingleObject(&Source->VBlankEvent, Executive, KernelMode, FALSE, &Timeout);
}

VOID
NTAPI
DxgkNotifyCompose(
    _In_ ULONG VidPnSourceId,
    _In_ ULONGLONG Pixels)
{
    PDXGK_SOURCE Source = DxgkGetSource(VidPnSourceId);
    KIRQL OldIrql;

    if (!Source)
        return;

    KeAcquireSpinLock(&Source->Lock, &OldIrql);
    Source->ComposeCount++;
    Source->PixelsPresented += Pixels;
    KeReleaseSpinLock(&Source->Lock, OldIrql);
}

VOID
NTAPI
DxgkQueryFrameStats(
    _In_ ULONG VidPnSourceId,
    _Out_ PRXGK_FRAME_STATS Stats)
{
    PDXGK_SOURCE Source = DxgkGetSource(VidPnSourceId);
    KIRQL OldIrql;

    RtlZeroMemory(Stats, sizeof(*Stats));
    if (!Source)
        return;

    KeAcquireSpinLock(&Source->Lock, &OldIrql);
    DxgkSourceCatchUp(Source, KeQueryPerformanceCounter(NULL).QuadPart);
    Stats->VBlankCount = Source->VBlankCount;
    Stats->PresentCount = Source->PresentCount;
    Stats->ComposeCount = Source->ComposeCount;
    Stats->PixelsPresented = Source->PixelsPresented;
    Stats->LastVBlankQpc = Source->LastVBlankQpc;
    Stats->RefreshHz = Source->Mode.RefreshHz;
    KeReleaseSpinLock(&Source->Lock, OldIrql);
}

NTSTATUS
NTAPI
DxgkOpenAdapter(
    _In_ ULONG VidPnSourceId,
    _Out_ D3DKMT_HANDLE *phAdapter,
    _Out_ LUID *pLuid)
{
    PDXGK_ADAPTER_HANDLE AdapterHandle;

    *phAdapter = 0;
    *pLuid = DxgkAdapter.Luid;

    if (!DxgkGetSource(VidPnSourceId))
        return STATUS_INVALID_PARAMETER;

    AdapterHandle = ExAllocatePoolWithTag(PagedPool, sizeof(*AdapterHandle), DXGK_TAG_GENERIC);
    if (!AdapterHandle)
        return STATUS_NO_MEMORY;

    RtlZeroMemory(AdapterHandle, sizeof(*AdapterHandle));
    AdapterHandle->Adapter = &DxgkAdapter;
    AdapterHandle->VidPnSourceId = VidPnSourceId;
    InitializeListHead(&AdapterHandle->DeviceList);

    DxgkLock();
    AdapterHandle->Handle = DxgkHmgrAllocate(DxgkHandleAdapter, AdapterHandle);
    if (!AdapterHandle->Handle)
    {
        DxgkUnlock();
        ExFreePoolWithTag(AdapterHandle, DXGK_TAG_GENERIC);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    DxgkAdapter.OpenCount++;
    *phAdapter = AdapterHandle->Handle;
    DxgkUnlock();

    return STATUS_SUCCESS;
}

/* Called with the global lock held */
VOID
DxgkCloseAdapterHandle(
    _In_ PDXGK_ADAPTER_HANDLE AdapterHandle)
{
    while (!IsListEmpty(&AdapterHandle->DeviceList))
    {
        PDXGK_DEVICE Device = CONTAINING_RECORD(AdapterHandle->DeviceList.Flink, DXGK_DEVICE, Link);

        DxgkDestroyDevice(Device);
    }

    DxgkHmgrFree(AdapterHandle->Handle);
    AdapterHandle->Adapter->OpenCount--;
    ExFreePoolWithTag(AdapterHandle, DXGK_TAG_GENERIC);
}

/* D3DKMT THUNKS **************************************************************/

static
VOID
DxgkFillDisplayMode(
    _Out_ D3DKMT_DISPLAYMODE *Out,
    _In_ const RXGK_DISPLAY_MODE *Mode);

NTSTATUS
DxgkCloseAdapter(
    _In_ const D3DKMT_CLOSEADAPTER *UserData)
{
    D3DKMT_CLOSEADAPTER Data;
    PDXGK_ADAPTER_HANDLE AdapterHandle;
    NTSTATUS Status;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    DxgkLock();
    AdapterHandle = DxgkHmgrLookup(Data.hAdapter, DxgkHandleAdapter);
    if (AdapterHandle)
        DxgkCloseAdapterHandle(AdapterHandle);
    DxgkUnlock();

    return AdapterHandle ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

static
VOID
DxgkFillDisplayMode(
    _Out_ D3DKMT_DISPLAYMODE *Out,
    _In_ const RXGK_DISPLAY_MODE *Mode)
{
    RtlZeroMemory(Out, sizeof(*Out));
    Out->Width = Mode->Width;
    Out->Height = Mode->Height;
    Out->Format = Mode->Format;
    Out->IntegerRefreshRate = Mode->RefreshHz;
    Out->RefreshRate.Numerator = Mode->RefreshHz;
    Out->RefreshRate.Denominator = 1;
    Out->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
    Out->DisplayOrientation = D3DDDI_ROTATION_IDENTITY;
}

NTSTATUS
DxgkQueryAdapterInfo(
    _Inout_ const D3DKMT_QUERYADAPTERINFO *UserData)
{
    D3DKMT_QUERYADAPTERINFO Data;
    PDXGK_ADAPTER_HANDLE AdapterHandle;
    PDXGK_SOURCE Source;
    NTSTATUS Status;
    union
    {
        RXGK_SWADAPTER_INFO Private;
        D3DKMT_SEGMENTSIZEINFO Segment;
        GUID Guid;
        D3DKMT_DRIVERVERSION Version;
        D3DKMT_CURRENTDISPLAYMODE Current;
        BOOL Flag;
    } Out;
    SIZE_T OutSize = 0;
    D3DKMT_ADAPTERREGISTRYINFO *RegInfo = NULL;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    if (!Data.pPrivateDriverData)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(&Out, sizeof(Out));

    DxgkLock();

    AdapterHandle = DxgkHmgrLookup(Data.hAdapter, DxgkHandleAdapter);
    if (!AdapterHandle)
    {
        DxgkUnlock();
        return STATUS_INVALID_PARAMETER;
    }

    Source = DxgkGetSource(AdapterHandle->VidPnSourceId);

    switch (Data.Type)
    {
        case KMTQAITYPE_UMDRIVERPRIVATE:
            Out.Private.Magic = RXGK_SWALLOC_MAGIC;
            Out.Private.InterfaceVersion = RXGK_INTERFACE_VERSION;
            Out.Private.Flags = RXGK_SWADAPTER_SOFTWARE |
                                (DxgkWin32kLinked ? RXGK_SWADAPTER_COMPOSITED : 0);
            Out.Private.Mode = Source->Mode;
            RtlStringCbCopyW(Out.Private.Description,
                             sizeof(Out.Private.Description),
                             DxgkAdapter.Description);
            OutSize = sizeof(Out.Private);
            break;

        case KMTQAITYPE_GETSEGMENTSIZE:
        {
            PPHYSICAL_MEMORY_RANGE Ranges = MmGetPhysicalMemoryRanges();
            ULONGLONG Total = 0;
            ULONG i;

            /* No video memory of its own: every surface is system memory */
            if (Ranges)
            {
                for (i = 0; Ranges[i].NumberOfBytes.QuadPart != 0; i++)
                    Total += Ranges[i].NumberOfBytes.QuadPart;
                ExFreePool(Ranges);
            }
            Out.Segment.SharedSystemMemorySize = Total / 2;
            OutSize = sizeof(Out.Segment);
            break;
        }

        case KMTQAITYPE_ADAPTERGUID:
            Out.Guid = DxgkAdapterGuid;
            OutSize = sizeof(Out.Guid);
            break;

        case KMTQAITYPE_DRIVERVERSION:
            Out.Version = KMT_DRIVERVERSION_WDDM_1_0;
            OutSize = sizeof(Out.Version);
            break;

        case KMTQAITYPE_CHECKDRIVERUPDATESTATUS:
            Out.Flag = FALSE;
            OutSize = sizeof(Out.Flag);
            break;

        case KMTQAITYPE_CURRENTDISPLAYMODE:
            if (!Source->ModeValid)
            {
                Status = STATUS_DEVICE_NOT_READY;
                break;
            }
            Out.Current.VidPnSourceId = AdapterHandle->VidPnSourceId;
            DxgkFillDisplayMode(&Out.Current.DisplayMode, &Source->Mode);
            OutSize = sizeof(Out.Current);
            break;

        case KMTQAITYPE_ADAPTERREGISTRYINFO:
            RegInfo = ExAllocatePoolWithTag(PagedPool, sizeof(*RegInfo), DXGK_TAG_GENERIC);
            if (!RegInfo)
            {
                Status = STATUS_NO_MEMORY;
                break;
            }
            RtlZeroMemory(RegInfo, sizeof(*RegInfo));
            RtlStringCbCopyW(RegInfo->AdapterString, sizeof(RegInfo->AdapterString),
                             DxgkAdapter.Description);
            RtlStringCbCopyW(RegInfo->BiosString, sizeof(RegInfo->BiosString), L"Firmware frame buffer");
            RtlStringCbCopyW(RegInfo->DacType, sizeof(RegInfo->DacType), L"Internal");
            {
                ULONG Nodes;
                LONGLONG Unused;

                /* The GPU whose engines the statistics count, when there is one */
                if (!NT_SUCCESS(VidSchQueryNodeTime(MAXULONG, &Nodes, &Unused, RegInfo->ChipType,
                                                    RTL_NUMBER_OF(RegInfo->ChipType))) ||
                    !RegInfo->ChipType[0])
                {
                    RtlStringCbCopyW(RegInfo->ChipType, sizeof(RegInfo->ChipType), L"Processor (software rendering)");
                }
            }
            OutSize = sizeof(*RegInfo);
            break;

        default:
            Status = STATUS_NOT_SUPPORTED;
            break;
    }

    DxgkUnlock();

    if (NT_SUCCESS(Status))
    {
        if (Data.PrivateDriverDataSize < OutSize)
            Status = STATUS_BUFFER_TOO_SMALL;
        else
            Status = DxgkWriteUser(Data.pPrivateDriverData,
                                   RegInfo ? (PVOID)RegInfo : (PVOID)&Out,
                                   OutSize);
    }

    if (RegInfo)
        ExFreePoolWithTag(RegInfo, DXGK_TAG_GENERIC);

    return Status;
}

/*
 * The adapter and node queries of D3DKMTQueryStatistics, enough for a GPU
 * graph: the nodes are those of the hardware driver behind the present,
 * RunningTime is how long each had work on it (100 ns units).
 */
NTSTATUS
DxgkQueryStatistics(
    _Inout_ const D3DKMT_QUERYSTATISTICS *UserData)
{
    D3DKMT_QUERYSTATISTICS *Data;
    LONGLONG Running = 0;
    ULONG Nodes = 0;
    NTSTATUS Status;

    Data = ExAllocatePoolWithTag(PagedPool, sizeof(*Data), DXGK_TAG_GENERIC);
    if (!Data)
        return STATUS_NO_MEMORY;

    Status = DxgkCaptureUser(Data, UserData, sizeof(*Data));
    if (!NT_SUCCESS(Status))
        goto Exit;

    if (Data->AdapterLuid.LowPart != DxgkAdapter.Luid.LowPart ||
        Data->AdapterLuid.HighPart != DxgkAdapter.Luid.HighPart)
    {
        Status = STATUS_INVALID_PARAMETER;
        goto Exit;
    }

    RtlZeroMemory(&Data->QueryResult, sizeof(Data->QueryResult));

    switch (Data->Type)
    {
        case D3DKMT_QUERYSTATISTICS_ADAPTER:
            VidSchQueryNodeTime(MAXULONG, &Nodes, &Running, NULL, 0);
            Data->QueryResult.AdapterInformation.NbSegments = 1;
            Data->QueryResult.AdapterInformation.NodeCount = Nodes;
            Data->QueryResult.AdapterInformation.VidPnSourceCount = 1;
            Status = STATUS_SUCCESS;
            break;

        case D3DKMT_QUERYSTATISTICS_NODE:
            Status = VidSchQueryNodeTime(Data->QueryNode.NodeId, &Nodes, &Running, NULL, 0);
            if (NT_SUCCESS(Status))
            {
                Data->QueryResult.NodeInformation.GlobalInformation.RunningTime.QuadPart = Running;
                Data->QueryResult.NodeInformation.SystemInformation.RunningTime.QuadPart = Running;
            }
            break;

        default:
            Status = STATUS_NOT_SUPPORTED;
            break;
    }

    if (NT_SUCCESS(Status))
        Status = DxgkWriteUser((PVOID)UserData, Data, sizeof(*Data));

Exit:
    ExFreePoolWithTag(Data, DXGK_TAG_GENERIC);
    return Status;
}

NTSTATUS
DxgkGetDisplayModeList(
    _Inout_ D3DKMT_GETDISPLAYMODELIST *UserData)
{
    D3DKMT_GETDISPLAYMODELIST Data;
    D3DKMT_DISPLAYMODE Mode;
    PDXGK_ADAPTER_HANDLE AdapterHandle;
    PDXGK_SOURCE Source;
    NTSTATUS Status;
    BOOLEAN Valid;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    DxgkLock();
    AdapterHandle = DxgkHmgrLookup(Data.hAdapter, DxgkHandleAdapter);
    Source = AdapterHandle ? DxgkGetSource(Data.VidPnSourceId) : NULL;
    Valid = Source && Source->ModeValid;
    if (Valid)
        DxgkFillDisplayMode(&Mode, &Source->Mode);
    DxgkUnlock();

    if (!AdapterHandle || !Source)
        return STATUS_INVALID_PARAMETER;
    if (!Valid)
        return STATUS_DEVICE_NOT_READY;

    /* The firmware frame buffer has the one mode it was left in */
    if (Data.pModeList)
    {
        if (Data.ModeCount < 1)
            return STATUS_BUFFER_TOO_SMALL;

        Status = DxgkWriteUser(Data.pModeList, &Mode, sizeof(Mode));
        if (!NT_SUCCESS(Status))
            return Status;
    }

    Data.ModeCount = 1;
    return DxgkWriteUser(UserData, &Data, sizeof(Data));
}

NTSTATUS
DxgkGetScanLine(
    _Inout_ D3DKMT_GETSCANLINE *UserData)
{
    D3DKMT_GETSCANLINE Data;
    PDXGK_ADAPTER_HANDLE AdapterHandle;
    PDXGK_SOURCE Source;
    LARGE_INTEGER Now;
    LONGLONG Elapsed, Period;
    ULONG Height, Total, Line;
    KIRQL OldIrql;
    NTSTATUS Status;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    DxgkLock();
    AdapterHandle = DxgkHmgrLookup(Data.hAdapter, DxgkHandleAdapter);
    DxgkUnlock();

    Source = DxgkGetSource(Data.VidPnSourceId);
    if (!AdapterHandle || !Source)
        return STATUS_INVALID_PARAMETER;
    if (!Source->Running)
        return STATUS_DEVICE_NOT_READY;

    Now = KeQueryPerformanceCounter(NULL);

    KeAcquireSpinLock(&Source->Lock, &OldIrql);
    Elapsed = Now.QuadPart - Source->LastVBlankQpc.QuadPart;
    Period = Source->PeriodQpc;
    Height = Source->Mode.Height;
    KeReleaseSpinLock(&Source->Lock, OldIrql);

    /* The frame starts with the blank that was just signalled: the blanking
     * lines come first, then the visible ones top to bottom */
    Total = Height + DXGK_VBLANK_LINES(Height);
    if (Elapsed < 0)
        Elapsed = 0;
    Line = (ULONG)(((Elapsed % Period) * Total) / Period);

    if (Line < DXGK_VBLANK_LINES(Height))
    {
        Data.InVerticalBlank = TRUE;
        Data.ScanLine = 0;
    }
    else
    {
        Data.InVerticalBlank = FALSE;
        Data.ScanLine = Line - DXGK_VBLANK_LINES(Height);
    }

    return DxgkWriteUser(UserData, &Data, sizeof(Data));
}

NTSTATUS
DxgkWaitForVerticalBlankEvent(
    _In_ const D3DKMT_WAITFORVERTICALBLANKEVENT *UserData)
{
    D3DKMT_WAITFORVERTICALBLANKEVENT Data;
    PDXGK_ADAPTER_HANDLE AdapterHandle;
    NTSTATUS Status;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    DxgkLock();
    AdapterHandle = DxgkHmgrLookup(Data.hAdapter, DxgkHandleAdapter);
    DxgkUnlock();

    if (!AdapterHandle || !DxgkGetSource(Data.VidPnSourceId))
        return STATUS_INVALID_PARAMETER;

    /* A blank that does not come within a tenth of a second counts as one */
    Status = DxgkWaitForVBlank(Data.VidPnSourceId, 100);
    return (Status == STATUS_TIMEOUT) ? STATUS_SUCCESS : Status;
}

NTSTATUS
DxgkCheckMonitorPowerState(
    _In_ const D3DKMT_CHECKMONITORPOWERSTATE *UserData)
{
    D3DKMT_CHECKMONITORPOWERSTATE Data;
    NTSTATUS Status;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    /* The frame buffer cannot be powered down: the monitor is always on */
    return STATUS_SUCCESS;
}
