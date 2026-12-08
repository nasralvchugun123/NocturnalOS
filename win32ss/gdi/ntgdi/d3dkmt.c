/*
 * PROJECT:     ReactOS Display Driver Model
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     D3DKMT dxgkrnl callbacks
 * COPYRIGHT:   Copyright 2023 Justin Miller <justin.miller@reactos.org>
 */

#include <win32k.h>
#include <reactos/rddm/rxgkinterface.h>
#include <debug.h>

/*
 * It looks like Windows saves all the function pointers globally inside win32k.
 * Instead, we're going to keep it static to this file and keep it organized in struct
 * we obtained with the IOCTL.
 */
static REACTOS_WIN32K_DXGKRNL_INTERFACE DxgAdapterCallbacks = {0};

/*
 * This looks like it's done inside DxDdStartupDxGraphics, but I'd rather keep this organized.
 * Dxg gets start inevitably anyway it seems at least on vista.
 */
/* The kernel only services of dxgkrnl: frame clock, adapters, process rundown */
static RXGK_KERNEL_INTERFACE DxgkKernel = {0};
static BOOLEAN DxgkLinked = FALSE;

static
NTSTATUS
NTAPI
DxgkIntGetDisplayMode(
    _In_ ULONG VidPnSourceId,
    _Out_ PRXGK_DISPLAY_MODE Mode)
{
    PPDEVOBJ ppdev = gpmdev ? gpmdev->ppdevGlobal : NULL;

    RtlZeroMemory(Mode, sizeof(*Mode));

    if (VidPnSourceId != 0 || !ppdev)
        return STATUS_DEVICE_NOT_READY;

    Mode->Width = ppdev->gdiinfo.ulHorzRes;
    Mode->Height = ppdev->gdiinfo.ulVertRes;
    Mode->BitsPerPixel = ppdev->gdiinfo.cBitsPixel * ppdev->gdiinfo.cPlanes;
    Mode->RefreshHz = ppdev->gdiinfo.ulVRefresh;
    if (Mode->RefreshHz <= 1 && ppdev->pdmwDev)
        Mode->RefreshHz = ppdev->pdmwDev->dmDisplayFrequency;
    if (Mode->RefreshHz <= 1)
        Mode->RefreshHz = 60;
    Mode->Format = (Mode->BitsPerPixel == 32) ? D3DDDIFMT_X8R8G8B8 :
                   (Mode->BitsPerPixel == 24) ? D3DDDIFMT_R8G8B8 :
                   (Mode->BitsPerPixel == 16) ? D3DDDIFMT_R5G6B5 : D3DDDIFMT_P8;

    return STATUS_SUCCESS;
}

/* What the present thread waits on between two frames */
static
VOID
NTAPI
DxgkIntWaitVBlank(
    _In_ PPDEVOBJ ppdev)
{
    UNREFERENCED_PARAMETER(ppdev);

    DxgkKernel.WaitForVBlank(0, 100);
}

/* A display got its present context: dxgkrnl learns the mode and its
 * vertical blank paces the frames from now on */
VOID
NTAPI
DxgkIntAttachDisplay(
    _In_ PPDEVOBJ ppdev)
{
    RXGK_DISPLAY_MODE Mode;

    if (!DxgkLinked || !gpmdev || ppdev != gpmdev->ppdevGlobal)
        return;

    if (!NT_SUCCESS(DxgkIntGetDisplayMode(0, &Mode)))
        return;

    if (NT_SUCCESS(DxgkKernel.SetDisplayMode(0, &Mode)))
        Present_vSetVBlankCallback(ppdev, DxgkIntWaitVBlank);
}

VOID
NTAPI
DxgkIntNotifyCompose(
    _In_ ULONGLONG Pixels)
{
    if (DxgkLinked)
        DxgkKernel.NotifyCompose(0, Pixels);
}

VOID
NTAPI
DxgkIntProcessCleanup(
    _In_ PEPROCESS Process)
{
    if (DxgkLinked)
        DxgkKernel.ProcessCleanup(Process);
}

static
NTSTATUS
DxgkIntOpenAdapter(
    _Out_ D3DKMT_HANDLE *phAdapter,
    _Out_ LUID *pLuid)
{
    if (!DxgkLinked)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgkKernel.OpenAdapter(0, phAdapter, pLuid);
}

/* The copy engine of a GPU driver, for the present thread: 0 if there is none */
ULONG
NTAPI
DxgkIntAccelQuery(VOID)
{
    if (!DxgkLinked)
        return 0;

    return DxgkKernel.AccelQuery();
}

NTSTATUS
NTAPI
DxgkIntAccelBindPrimary(
    _In_ ULONG Width,
    _In_ ULONG Height,
    _In_ PVOID FrontScan0,
    _In_ LONG FrontPitch,
    _In_ PVOID ShadowScan0,
    _In_ LONG ShadowPitch,
    _Out_ PULONG Generation)
{
    RXGK_PRIMARY_DESC Desc;

    *Generation = 0;

    if (!DxgkLinked)
        return STATUS_PROCEDURE_NOT_FOUND;

    RtlZeroMemory(&Desc, sizeof(Desc));
    Desc.Size = sizeof(Desc);
    Desc.Width = Width;
    Desc.Height = Height;
    Desc.BitsPerPixel = 32;
    Desc.FrontBits = FrontScan0;
    Desc.FrontPitch = FrontPitch;
    Desc.ShadowBits = ShadowScan0;
    Desc.ShadowPitch = ShadowPitch;

    return DxgkKernel.AccelBindPrimary(&Desc, Generation);
}

NTSTATUS
NTAPI
DxgkIntAccelPresentBlt(
    _In_ ULONG Generation,
    _In_ ULONG Count,
    _In_reads_(Count) const RECTL *Rects)
{
    if (!DxgkLinked)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgkKernel.AccelPresentBlt(Generation, Count, Rects);
}

VOID
NTAPI
DxgkIntAccelUnbindPrimary(
    _In_ ULONG Generation)
{
    if (DxgkLinked && Generation)
        DxgkKernel.AccelUnbindPrimary(Generation);
}

/*
 * Opens \Device\DxgKrnl and trades function tables with it: dxgkrnl gets what
 * it needs of win32k (the blt of a present into a window), win32k gets the
 * D3DKMT thunks and the kernel services.
 */
VOID
APIENTRY
DxStartupDxgkInt(VOID)
{
    UNICODE_STRING DeviceName = RTL_CONSTANT_STRING(RXGK_DEVICE_NAME);
    UNICODE_STRING ServicePath = RTL_CONSTANT_STRING(RXGK_SERVICE_PATH);
    PRXGK_INTERFACE_EXCHANGE Exchange;
    PFILE_OBJECT FileObject;
    PDEVICE_OBJECT DeviceObject;
    IO_STATUS_BLOCK IoStatus;
    KEVENT Event;
    PIRP Irp;
    NTSTATUS Status;

    if (DxgkLinked)
        return;

    Status = IoGetDeviceObjectPointer(&DeviceName, FILE_ALL_ACCESS, &FileObject, &DeviceObject);
    if (!NT_SUCCESS(Status))
    {
        /* Not started with the system: bring it up now */
        ZwLoadDriver(&ServicePath);
        Status = IoGetDeviceObjectPointer(&DeviceName, FILE_ALL_ACCESS, &FileObject, &DeviceObject);
    }

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("No dxgkrnl (status 0x%lx): D3DKMT is off, frames are paced by a timer\n", Status);
        return;
    }

    Exchange = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Exchange), GDITAG_DWM);
    if (!Exchange)
    {
        ObDereferenceObject(FileObject);
        return;
    }

    RtlZeroMemory(Exchange, sizeof(*Exchange));
    Exchange->Win32k.Size = sizeof(Exchange->Win32k);
    Exchange->Win32k.Version = RXGK_INTERFACE_VERSION;
    Exchange->Win32k.PresentBlt = DwmPresentBlt;
    Exchange->Win32k.GetDisplayMode = DxgkIntGetDisplayMode;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(IOCTL_RXGK_WIN32K_INTERFACE,
                                        DeviceObject,
                                        Exchange,
                                        sizeof(*Exchange),
                                        Exchange,
                                        sizeof(*Exchange),
                                        TRUE,
                                        &Event,
                                        &IoStatus);
    if (!Irp)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
    }
    else
    {
        Status = IoCallDriver(DeviceObject, Irp);
        if (Status == STATUS_PENDING)
        {
            KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
            Status = IoStatus.Status;
        }
    }

    if (NT_SUCCESS(Status) &&
        Exchange->Kernel.Size == sizeof(RXGK_KERNEL_INTERFACE) &&
        Exchange->Kernel.Version == RXGK_INTERFACE_VERSION)
    {
        DxgAdapterCallbacks = Exchange->D3dkmt;
        DxgkKernel = Exchange->Kernel;
        DxgkLinked = TRUE;
        DPRINT1("win32k is linked to dxgkrnl\n");

        /* A display that is up already starts running on its clock */
        if (gpmdev && gpmdev->ppdevGlobal && gpmdev->ppdevGlobal->pPresent)
            DxgkIntAttachDisplay(gpmdev->ppdevGlobal);
    }
    else
    {
        DPRINT1("dxgkrnl refused the interface exchange (status 0x%lx)\n", Status);
    }

    ExFreePoolWithTag(Exchange, GDITAG_DWM);
    ObDereferenceObject(FileObject);
}

BOOLEAN
APIENTRY
NtGdiDdDDICheckExclusiveOwnership(VOID)
{
    // We don't support DWM at this time, excusive ownership is always false.
    return FALSE;
}

NTSTATUS
APIENTRY
NtGdiDdDDIGetProcessSchedulingPriorityClass(_In_  HANDLE unnamedParam1,
                                            _Out_ D3DKMT_SCHEDULINGPRIORITYCLASS *unnamedParam2)
{
    return 1;
}

NTSTATUS
APIENTRY
NtGdiDdDDISetProcessSchedulingPriorityClass(_In_ HANDLE unnamedParam1,
                                            _In_ D3DKMT_SCHEDULINGPRIORITYCLASS unnamedParam2)
{
    return 1;
}

NTSTATUS
APIENTRY
NtGdiDdDDISharedPrimaryLockNotification(_In_ const D3DKMT_SHAREDPRIMARYLOCKNOTIFICATION* unnamedParam1)
{
    return 1;
}

NTSTATUS
APIENTRY
NtGdiDdDDISharedPrimaryUnLockNotification(_In_ const D3DKMT_SHAREDPRIMARYUNLOCKNOTIFICATION* unnamedParam1)
{
    return 1;
}

NTSTATUS
APIENTRY
NtGdiDdDDIOpenAdapterFromGdiDisplayName(_Inout_ D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME* unnamedParam1)
{
    D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME Data;
    NTSTATUS Status;

    if (!DxgkLinked)
        return STATUS_PROCEDURE_NOT_FOUND;

    _SEH2_TRY
    {
        ProbeForWrite(unnamedParam1, sizeof(Data), 1);
        Data = *unnamedParam1;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    /* There is the one display: \\.\DISPLAY1 and friends all mean it */
    Data.DeviceName[RTL_NUMBER_OF(Data.DeviceName) - 1] = UNICODE_NULL;
    if (_wcsnicmp(Data.DeviceName, L"\\\\.\\DISPLAY", 11) != 0)
        return STATUS_INVALID_PARAMETER;

    Status = DxgkIntOpenAdapter(&Data.hAdapter, &Data.AdapterLuid);
    if (!NT_SUCCESS(Status))
        return Status;

    Data.VidPnSourceId = 0;

    _SEH2_TRY
    {
        *unnamedParam1 = Data;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    return Status;
}

NTSTATUS
APIENTRY
NtGdiDdDDIOpenAdapterFromHdc(_Inout_ D3DKMT_OPENADAPTERFROMHDC* unnamedParam1)
{
    D3DKMT_OPENADAPTERFROMHDC Data;
    NTSTATUS Status;
    BOOLEAN bDisplay;
    PDC pdc;

    if (!DxgkLinked)
        return STATUS_PROCEDURE_NOT_FOUND;

    _SEH2_TRY
    {
        ProbeForWrite(unnamedParam1, sizeof(Data), 1);
        Data = *unnamedParam1;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    /* It has to be a DC of the display, not a memory or printer one */
    pdc = DC_LockDc(Data.hDc);
    if (!pdc)
        return STATUS_INVALID_PARAMETER;
    bDisplay = (pdc->dctype != DCTYPE_MEMORY) && gpmdev && (pdc->ppdev == gpmdev->ppdevGlobal);
    DC_UnlockDc(pdc);
    if (!bDisplay)
        return STATUS_INVALID_PARAMETER;

    Status = DxgkIntOpenAdapter(&Data.hAdapter, &Data.AdapterLuid);
    if (!NT_SUCCESS(Status))
        return Status;

    Data.VidPnSourceId = 0;

    _SEH2_TRY
    {
        *unnamedParam1 = Data;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    return Status;
}


NTSTATUS
APIENTRY
NtGdiDdDDIOpenAdapterFromDeviceName(_Inout_ D3DKMT_OPENADAPTERFROMDEVICENAME* unnamedParam1)
{
    D3DKMT_OPENADAPTERFROMDEVICENAME Data;
    NTSTATUS Status;

    if (!DxgkLinked)
        return STATUS_PROCEDURE_NOT_FOUND;

    _SEH2_TRY
    {
        ProbeForWrite(unnamedParam1, sizeof(Data), 1);
        Data = *unnamedParam1;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    /* Whatever interface name it is, there is the one adapter behind it */
    Status = DxgkIntOpenAdapter(&Data.hAdapter, &Data.AdapterLuid);
    if (!NT_SUCCESS(Status))
        return Status;

    _SEH2_TRY
    {
        *unnamedParam1 = Data;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    return Status;
}


/*
 * The following APIs all have the same idea.
 * Most of the parameters are stuffed in custom typedefs with a bunch of types inside them.
 * The idea here is this:
 * if we're dealing with a d3dkmt API that directly calls into a miniport if the function pointer doesn't
 * exist we're returning STATUS_PROCEDURE_NOT_FOUND.
 *
 * This essentially means the Dxgkrnl interface was never made as Win32k doesn't do any handling for these routines.
 */

NTSTATUS
APIENTRY
NtGdiDdDDICreateAllocation(_Inout_ D3DKMT_CREATEALLOCATION* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnCreateAllocation)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnCreateAllocation(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDICheckMonitorPowerState(_In_ const D3DKMT_CHECKMONITORPOWERSTATE* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnCheckMonitorPowerState)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnCheckMonitorPowerState(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDICheckOcclusion(_In_ const D3DKMT_CHECKOCCLUSION* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnCheckOcclusion)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnCheckOcclusion(unnamedParam1);
}


NTSTATUS
APIENTRY
NtGdiDdDDICloseAdapter(_In_ const D3DKMT_CLOSEADAPTER* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnCloseAdapter)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnCloseAdapter(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDICreateContext(_Inout_ D3DKMT_CREATECONTEXT* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnCreateContext)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnCreateContext(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDICreateDevice(_Inout_ D3DKMT_CREATEDEVICE* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnCreateDevice)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnCreateDevice(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDICreateOverlay(_Inout_ D3DKMT_CREATEOVERLAY* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnCreateOverlay)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnCreateOverlay(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDICreateSynchronizationObject(_Inout_ D3DKMT_CREATESYNCHRONIZATIONOBJECT* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnCreateSynchronizationObject)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnCreateSynchronizationObject(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIDestroyAllocation(_In_ const D3DKMT_DESTROYALLOCATION* unnamedParam1)
{
  if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnDestroyAllocation)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnDestroyAllocation(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIDestroyContext(_In_ const D3DKMT_DESTROYCONTEXT* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnDestroyContext)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnDestroyContext(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIDestroyDevice(_In_ const D3DKMT_DESTROYDEVICE* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnDestroyDevice)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnDestroyDevice(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIDestroyOverlay(_In_ const D3DKMT_DESTROYOVERLAY* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnDestroyOverlay)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnDestroyOverlay(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIDestroySynchronizationObject(_In_ const D3DKMT_DESTROYSYNCHRONIZATIONOBJECT* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnDestroySynchronizationObject)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnDestroySynchronizationObject(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIEscape(_In_ const D3DKMT_ESCAPE* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnEscape)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnEscape(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIFlipOverlay(_In_ const D3DKMT_FLIPOVERLAY* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnFlipOverlay)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnFlipOverlay(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIGetContextSchedulingPriority(_Inout_ D3DKMT_GETCONTEXTSCHEDULINGPRIORITY* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnGetContextSchedulingPriority)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnGetContextSchedulingPriority(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIGetDeviceState(_Inout_ D3DKMT_GETDEVICESTATE* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnGetDeviceState)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnGetDeviceState(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIGetDisplayModeList(_Inout_ D3DKMT_GETDISPLAYMODELIST* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnGetDisplayModeList)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnGetDisplayModeList(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIGetMultisampleMethodList(_Inout_ D3DKMT_GETMULTISAMPLEMETHODLIST* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnGetMultisampleMethodList)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnGetMultisampleMethodList(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIGetPresentHistory(_Inout_ D3DKMT_GETPRESENTHISTORY* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnGetPresentHistory)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnGetPresentHistory(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIGetRuntimeData(_In_ const D3DKMT_GETRUNTIMEDATA* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnGetRuntimeData)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnGetRuntimeData(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIGetScanLine(_In_ D3DKMT_GETSCANLINE* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnGetScanLine)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnGetScanLine(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIGetSharedPrimaryHandle(_Inout_ D3DKMT_GETSHAREDPRIMARYHANDLE* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnGetSharedPrimaryHandle)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnGetSharedPrimaryHandle(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIInvalidateActiveVidPn(_In_ const D3DKMT_INVALIDATEACTIVEVIDPN* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnInvalidateActiveVidPn)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnInvalidateActiveVidPn(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDILock(_Inout_ D3DKMT_LOCK* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnLock)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnLock(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIOpenResource(_Inout_ D3DKMT_OPENRESOURCE* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnOpenResource)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnOpenResource(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIPollDisplayChildren(_In_ const D3DKMT_POLLDISPLAYCHILDREN* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnPollDisplayChildren)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnPollDisplayChildren(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIPresent(_In_ D3DKMT_PRESENT* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnPresent)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnPresent(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIQueryAdapterInfo(_Inout_ const D3DKMT_QUERYADAPTERINFO* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnQueryAdapterInfo)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnQueryAdapterInfo(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIQueryAllocationResidency(_In_ const D3DKMT_QUERYALLOCATIONRESIDENCY* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnQueryAllocationResidency)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnQueryAllocationResidency(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIQueryResourceInfo(_Inout_ D3DKMT_QUERYRESOURCEINFO* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnQueryResourceInfo)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnQueryResourceInfo(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIQueryStatistics(_Inout_ const D3DKMT_QUERYSTATISTICS* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnQueryStatistics)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnQueryStatistics(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIReleaseProcessVidPnSourceOwners(_In_ HANDLE unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnReleaseProcessVidPnSourceOwners)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnReleaseProcessVidPnSourceOwners(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIRender(_In_ D3DKMT_RENDER* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnRender)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnRender(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDISetAllocationPriority(_In_ const D3DKMT_SETALLOCATIONPRIORITY* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnSetAllocationPriority)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnSetAllocationPriority(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDISetContextSchedulingPriority(_In_ const D3DKMT_SETCONTEXTSCHEDULINGPRIORITY* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnSetContextSchedulingPriority)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnSetContextSchedulingPriority(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDISetDisplayMode(_In_ const D3DKMT_SETDISPLAYMODE* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnSetDisplayMode)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnSetDisplayMode(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDISetDisplayPrivateDriverFormat(_In_ const D3DKMT_SETDISPLAYPRIVATEDRIVERFORMAT* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnSetDisplayPrivateDriverFormat)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnSetDisplayPrivateDriverFormat(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDISetGammaRamp(_In_ const D3DKMT_SETGAMMARAMP* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnSetGammaRamp)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnSetGammaRamp(unnamedParam1);
}


NTSTATUS
APIENTRY
NtGdiDdDDISetQueuedLimit(_Inout_ const D3DKMT_SETQUEUEDLIMIT* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnSetQueuedLimit)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnSetQueuedLimit(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDISetVidPnSourceOwner(_In_ const D3DKMT_SETVIDPNSOURCEOWNER* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnSetVidPnSourceOwner)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnSetVidPnSourceOwner(unnamedParam1);
}

NTSTATUS
WINAPI
NtGdiDdDDIUnlock(_In_ const D3DKMT_UNLOCK* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnUnlock)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnUnlock(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIUpdateOverlay(_In_ const D3DKMT_UPDATEOVERLAY* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnUpdateOverlay)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnUpdateOverlay(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIWaitForIdle(_In_ const D3DKMT_WAITFORIDLE* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnWaitForIdle)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnWaitForIdle(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIWaitForSynchronizationObject(_In_ const D3DKMT_WAITFORSYNCHRONIZATIONOBJECT* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnWaitForSynchronizationObject)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnWaitForSynchronizationObject(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDIWaitForVerticalBlankEvent(_In_ const D3DKMT_WAITFORVERTICALBLANKEVENT* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnWaitForVerticalBlankEvent)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnWaitForVerticalBlankEvent(unnamedParam1);
}

NTSTATUS
APIENTRY
NtGdiDdDDISignalSynchronizationObject(_In_ const D3DKMT_SIGNALSYNCHRONIZATIONOBJECT* unnamedParam1)
{
    if (!unnamedParam1)
        STATUS_INVALID_PARAMETER;

    if (!DxgAdapterCallbacks.RxgkIntPfnSignalSynchronizationObject)
        return STATUS_PROCEDURE_NOT_FOUND;

    return DxgAdapterCallbacks.RxgkIntPfnSignalSynchronizationObject(unnamedParam1);
}
