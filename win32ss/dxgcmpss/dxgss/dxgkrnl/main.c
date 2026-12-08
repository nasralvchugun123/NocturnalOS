/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Driver entry and the win32k interface exchange
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "dxgkrnl.h"

#define NDEBUG
#include <debug.h>

/*
 * The early WDDM stack of NocturnalOS, software only:
 *
 *   gdi32 D3DKMT*  ->  win32k NtGdiDdDDI*  ->  dxgkrnl (this driver)
 *
 * win32k opens \Device\DxgKrnl once and trades function tables with it.
 * From then on dxgkrnl owns the D3DKMT objects (adapters, devices, contexts,
 * system memory allocations) and the frame clock of the display, and win32k
 * owns the windows: a present is a blt into the redirection surface of the
 * target window, which the compositor of win32k puts on the screen at the
 * next vertical blank dxgkrnl signals.
 */

FAST_MUTEX DxgkGlobalLock;
RXGK_WIN32K_CALLBACKS DxgkWin32k;
BOOLEAN DxgkWin32kLinked;

static PDEVICE_OBJECT DxgkDeviceObject;

/* USER BUFFERS ***************************************************************/

/* The thunks get the pointers of the system call as they are */

NTSTATUS
DxgkCaptureUser(
    _Out_ PVOID Dest,
    _In_ const VOID *UserSrc,
    _In_ SIZE_T Size)
{
    if (!UserSrc)
        return STATUS_INVALID_PARAMETER;

    if (ExGetPreviousMode() == KernelMode)
    {
        RtlCopyMemory(Dest, UserSrc, Size);
        return STATUS_SUCCESS;
    }

    _SEH2_TRY
    {
        ProbeForRead(UserSrc, Size, 1);
        RtlCopyMemory(Dest, UserSrc, Size);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    return STATUS_SUCCESS;
}

NTSTATUS
DxgkWriteUser(
    _Out_ PVOID UserDest,
    _In_ const VOID *Src,
    _In_ SIZE_T Size)
{
    if (!UserDest)
        return STATUS_INVALID_PARAMETER;

    if (ExGetPreviousMode() == KernelMode)
    {
        RtlCopyMemory(UserDest, Src, Size);
        return STATUS_SUCCESS;
    }

    _SEH2_TRY
    {
        ProbeForWrite(UserDest, Size, 1);
        RtlCopyMemory(UserDest, Src, Size);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    return STATUS_SUCCESS;
}

/* INTERFACE EXCHANGE *********************************************************/

static
NTSTATUS
DxgkLinkWin32k(
    _Inout_ PRXGK_INTERFACE_EXCHANGE Exchange)
{
    PREACTOS_WIN32K_DXGKRNL_INTERFACE Thunks = &Exchange->D3dkmt;
    PRXGK_KERNEL_INTERFACE Kernel = &Exchange->Kernel;

    if (Exchange->Win32k.Size != sizeof(RXGK_WIN32K_CALLBACKS) ||
        Exchange->Win32k.Version != RXGK_INTERFACE_VERSION)
    {
        DPRINT1("DXGK: win32k speaks interface %lx, this is %lx\n",
                Exchange->Win32k.Version, RXGK_INTERFACE_VERSION);
        return STATUS_REVISION_MISMATCH;
    }

    DxgkLock();
    DxgkWin32k = Exchange->Win32k;
    DxgkWin32kLinked = TRUE;
    DxgkUnlock();

    /* What is left empty answers STATUS_PROCEDURE_NOT_FOUND in win32k:
     * overlays, shared resources, synchronization objects, a command stream */
    RtlZeroMemory(Thunks, sizeof(*Thunks));
    Thunks->RxgkIntPfnCloseAdapter = DxgkCloseAdapter;
    Thunks->RxgkIntPfnQueryAdapterInfo = DxgkQueryAdapterInfo;
    Thunks->RxgkIntPfnQueryStatistics = DxgkQueryStatistics;
    Thunks->RxgkIntPfnGetDisplayModeList = DxgkGetDisplayModeList;
    Thunks->RxgkIntPfnGetScanLine = DxgkGetScanLine;
    Thunks->RxgkIntPfnWaitForVerticalBlankEvent = DxgkWaitForVerticalBlankEvent;
    Thunks->RxgkIntPfnCheckMonitorPowerState = DxgkCheckMonitorPowerState;
    Thunks->RxgkIntPfnCreateDevice = DxgkCreateDevice;
    Thunks->RxgkIntPfnDestroyDevice = DxgkDestroyDeviceThunk;
    Thunks->RxgkIntPfnCreateContext = DxgkCreateContext;
    Thunks->RxgkIntPfnDestroyContext = DxgkDestroyContextThunk;
    Thunks->RxgkIntPfnGetDeviceState = DxgkGetDeviceState;
    Thunks->RxgkIntPfnGetContextSchedulingPriority = DxgkGetContextSchedulingPriority;
    Thunks->RxgkIntPfnSetContextSchedulingPriority = DxgkSetContextSchedulingPriority;
    Thunks->RxgkIntPfnWaitForIdle = DxgkWaitForIdle;
    Thunks->RxgkIntPfnCreateAllocation = DxgkCreateAllocation;
    Thunks->RxgkIntPfnDestroyAllocation = DxgkDestroyAllocation;
    Thunks->RxgkIntPfnLock = DxgkLockAllocation;
    Thunks->RxgkIntPfnUnlock = DxgkUnlockAllocation;
    Thunks->RxgkIntPfnPresent = DxgkPresent;
    Thunks->RxgkIntPfnCheckOcclusion = DxgkCheckOcclusion;
    Thunks->RxgkIntPfnSetQueuedLimit = DxgkSetQueuedLimit;

    RtlZeroMemory(Kernel, sizeof(*Kernel));
    Kernel->Size = sizeof(*Kernel);
    Kernel->Version = RXGK_INTERFACE_VERSION;
    Kernel->SetDisplayMode = DxgkSetDisplayMode;
    Kernel->WaitForVBlank = DxgkWaitForVBlank;
    Kernel->NotifyCompose = DxgkNotifyCompose;
    Kernel->QueryFrameStats = DxgkQueryFrameStats;
    Kernel->OpenAdapter = DxgkOpenAdapter;
    Kernel->ProcessCleanup = DxgkProcessCleanup;
    Kernel->AccelQuery = VidSchAccelQuery;
    Kernel->AccelBindPrimary = VidSchAccelBindPrimary;
    Kernel->AccelPresentBlt = VidSchAccelPresentBlt;
    Kernel->AccelUnbindPrimary = VidSchAccelUnbindPrimary;

    DPRINT1("DXGK: linked to win32k, interface %lx\n", RXGK_INTERFACE_VERSION);
    return STATUS_SUCCESS;
}

/* DISPATCH *******************************************************************/

static
NTSTATUS
NTAPI
DxgkDispatchCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
DxgkDispatchInternalControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status = STATUS_INVALID_DEVICE_REQUEST;

    UNREFERENCED_PARAMETER(DeviceObject);

    Irp->IoStatus.Information = 0;

    if (IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_VIDEO_DDI_FUNC_REGISTER ||
        IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_VIDEO_DDI_FUNC_REGISTER_EX)
    {
        /* A WDDM miniport, from DxgkInitialize in its DriverEntry */
        Status = DpiQueryInitializeRoutine(Irp, IoStack);
    }
    else if (IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_RXGK_REGISTER_KMD)
    {
        /* A hardware driver hands its engines to the GPU scheduler */
        if (Irp->RequestorMode != KernelMode)
        {
            Status = STATUS_ACCESS_DENIED;
        }
        else if (IoStack->Parameters.DeviceIoControl.InputBufferLength <
                     sizeof(RXGK_KMD_REGISTRATION) ||
                 !IoStack->Parameters.DeviceIoControl.Type3InputBuffer)
        {
            Status = STATUS_BUFFER_TOO_SMALL;
        }
        else
        {
            Status = VidSchRegisterKmd(IoStack->Parameters.DeviceIoControl.Type3InputBuffer);
            if (NT_SUCCESS(Status))
                Irp->IoStatus.Information = sizeof(RXGK_KMD_REGISTRATION);
        }
    }
    else if (IoStack->Parameters.DeviceIoControl.IoControlCode == IOCTL_RXGK_WIN32K_INTERFACE)
    {
        /* Function tables are for the kernel only */
        if (Irp->RequestorMode != KernelMode)
        {
            Status = STATUS_ACCESS_DENIED;
        }
        else if (IoStack->Parameters.DeviceIoControl.InputBufferLength <
                     sizeof(RXGK_INTERFACE_EXCHANGE) ||
                 !IoStack->Parameters.DeviceIoControl.Type3InputBuffer)
        {
            Status = STATUS_BUFFER_TOO_SMALL;
        }
        else
        {
            Status = DxgkLinkWin32k(IoStack->Parameters.DeviceIoControl.Type3InputBuffer);
            if (NT_SUCCESS(Status))
                Irp->IoStatus.Information = sizeof(RXGK_INTERFACE_EXCHANGE);
        }
    }

    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
NTSTATUS
NTAPI
DxgkDispatchUnsupported(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);

    Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_INVALID_DEVICE_REQUEST;
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    UNICODE_STRING DeviceName = RTL_CONSTANT_STRING(RXGK_DEVICE_NAME);
    NTSTATUS Status;
    ULONG i;

    UNREFERENCED_PARAMETER(RegistryPath);

    ExInitializeFastMutex(&DxgkGlobalLock);

    Status = DxgkHmgrInitialize();
    if (!NT_SUCCESS(Status))
        return Status;

    DxgkAdapterInitialize();
    DpiInitializePort();

    /* dxgmms2: video memory, then the GPU scheduler with the software engine
     * as its first adapter */
    VidMmInitialize();
    VidSchInitialize();
    Status = VidSchSwInitialize();
    if (!NT_SUCCESS(Status))
        DPRINT1("DXGK: no software engine for the scheduler, status 0x%lx\n", Status);

    Status = IoCreateDevice(DriverObject,
                            0,
                            &DeviceName,
                            FILE_DEVICE_VIDEO,
                            FILE_DEVICE_SECURE_OPEN,
                            FALSE,
                            &DxgkDeviceObject);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("DXGK: no device object, status 0x%lx\n", Status);
        DxgkHmgrCleanup();
        return Status;
    }

    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        DriverObject->MajorFunction[i] = DxgkDispatchUnsupported;

    DriverObject->MajorFunction[IRP_MJ_CREATE] = DxgkDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = DxgkDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP] = DxgkDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = DxgkDispatchInternalControl;

    /* win32k keeps pointers into this image for good: there is no unload */
    DriverObject->DriverUnload = NULL;

    DxgkDeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;

    DPRINT1("DXGK: NocturnalOS DirectX graphics kernel, software adapter\n");
    return STATUS_SUCCESS;
}
