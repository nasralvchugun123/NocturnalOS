/*
 * PROJECT:     NocturnalOS win32kbase
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Entry of win32kbase, its shared data, the calls into win32kfull
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <win32k.h>

#define NDEBUG
#include <debug.h>

/* Data win32kfull uses: defined here, so the import goes one way only */
PSERVERINFO gpsi = NULL;
PEPROCESS gpepCSRSS = NULL;
PSURFACE psurfDefaultBitmap = NULL;
DRVFN gpDxFuncs[DXG_INDEX_DxDdIoctl + 1];

static W32K_FULL_CALLOUTS W32kFull;

/* Loaded as an import of win32k.sys: never called as a driver. ldevobj.c
 * hands it to display drivers as the entry of the engine image */
NTSTATUS
APIENTRY
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(DriverObject);
    UNREFERENCED_PARAMETER(RegistryPath);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
W32kBaseRegisterFull(
    _In_ const W32K_FULL_CALLOUTS *Callouts)
{
    if (Callouts->Size != sizeof(W32K_FULL_CALLOUTS) ||
        Callouts->Version != W32K_FULL_CALLOUTS_VERSION)
    {
        DPRINT1("win32kbase: win32kfull callouts %lu/%lu, expected %lu/%lu\n",
                Callouts->Size, Callouts->Version,
                (ULONG)sizeof(W32K_FULL_CALLOUTS), W32K_FULL_CALLOUTS_VERSION);
        return STATUS_REVISION_MISMATCH;
    }

    W32kFull = *Callouts;
    return STATUS_SUCCESS;
}

/* STUBS: same names as in win32kfull ****************************************/

VOID NTAPI DC_vCleanup(PVOID ObjectBody)
{
    W32kFull.DcCleanup(ObjectBody);
}

VOID NTAPI BRUSH_vDeleteObject(PVOID pvObject)
{
    W32kFull.BrushDelete(pvObject);
}

INT NTAPI PEN_GetObject(_In_ PPEN pPen, _In_ INT Count, _Out_ PLOGPEN Buffer)
{
    return W32kFull.PenGetObject(pPen, Count, Buffer);
}

INT FASTCALL BRUSH_GetObject(PBRUSH GdiObject, INT Count, LPLOGBRUSH Buffer)
{
    return W32kFull.BrushGetObject(GdiObject, Count, Buffer);
}

INT APIENTRY BITMAP_GetObject(SURFACE *bmp, INT count, LPVOID buffer)
{
    return W32kFull.BitmapGetObject(bmp, count, buffer);
}

ULONG FASTCALL FontGetObject(PTEXTOBJ TextObj, ULONG Count, PVOID Buffer)
{
    return W32kFull.FontGetObject(TextObj, Count, Buffer);
}

PGRAPHICS_DEVICE
NTAPI
EngpFindGraphicsDevice(
    _In_opt_ PUNICODE_STRING pustrDevice,
    _In_ ULONG iDevNum)
{
    return W32kFull.FindGraphicsDevice(pustrDevice, iDevNum);
}

DWORD
EngpGetDisplayDriverAccelerationLevel(
    _In_ PGRAPHICS_DEVICE pGraphicsDevice)
{
    return W32kFull.GetAccelerationLevel(pGraphicsDevice);
}

NTSTATUS
EngpGetDisplayDriverParameters(
    _In_ PGRAPHICS_DEVICE pGraphicsDevice,
    _Out_ PDEVMODEW pdm)
{
    return W32kFull.GetDriverParameters(pGraphicsDevice, pdm);
}

VOID NTAPI DwmAttach(_In_ PPDEVOBJ ppdev)
{
    W32kFull.DwmAttach(ppdev);
}

VOID NTAPI DwmDetach(_In_ PPDEVOBJ ppdev)
{
    W32kFull.DwmDetach(ppdev);
}

VOID NTAPI DwmCompose(_In_ PPDEVOBJ ppdev)
{
    W32kFull.DwmCompose(ppdev);
}

BOOLEAN NTAPI DwmIsIdle(_In_ PPDEVOBJ ppdev)
{
    return W32kFull.DwmIsIdle(ppdev);
}

NTSTATUS NTAPI DwmPresentBlt(_In_ const struct _RXGK_PRESENT_BLT *Blt)
{
    return W32kFull.DwmPresentBlt(Blt);
}
