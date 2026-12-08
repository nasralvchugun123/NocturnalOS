/*
 * PROJECT:     NocturnalOS win32k
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     What win32kbase calls back in win32kfull
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/*
 * win32k.sys      the system call table, forwards the engine exports
 * win32kfull.sys  NtUser and NtGdi, imports win32kbase
 * win32kbase.sys  the GDI engine, DIBs, objects, palettes, regions, present
 *
 * win32kbase imports nothing of win32kfull: what it needs from there goes
 * through this table, which win32kfull hands over before anything else.
 * win32kbase keeps stubs of the same names, so callers are unchanged.
 */

#define W32K_FULL_CALLOUTS_VERSION  1

struct _RXGK_PRESENT_BLT;
struct _TEXTOBJ;

typedef struct _W32K_FULL_CALLOUTS
{
    ULONG Size;
    ULONG Version;

    /* GDI object types that live in win32kfull */
    VOID (NTAPI *DcCleanup)(PVOID ObjectBody);
    VOID (NTAPI *BrushDelete)(PVOID ObjectBody);
    INT (NTAPI *PenGetObject)(PPEN Pen, INT Count, PLOGPEN Buffer);
    INT (FASTCALL *BrushGetObject)(PBRUSH Brush, INT Count, LPLOGBRUSH Buffer);
    INT (APIENTRY *BitmapGetObject)(SURFACE *Bitmap, INT Count, LPVOID Buffer);
    ULONG (FASTCALL *FontGetObject)(struct _TEXTOBJ *TextObj, ULONG Count, PVOID Buffer);

    /* Graphics devices (gdi/eng/device.c) */
    PGRAPHICS_DEVICE (NTAPI *FindGraphicsDevice)(PUNICODE_STRING Device, ULONG DevNum);
    DWORD (*GetAccelerationLevel)(PGRAPHICS_DEVICE Device);
    NTSTATUS (*GetDriverParameters)(PGRAPHICS_DEVICE Device, PDEVMODEW Mode);

    /* The compositor */
    VOID (NTAPI *DwmAttach)(PPDEVOBJ Pdev);
    VOID (NTAPI *DwmDetach)(PPDEVOBJ Pdev);
    VOID (NTAPI *DwmCompose)(PPDEVOBJ Pdev);
    BOOLEAN (NTAPI *DwmIsIdle)(PPDEVOBJ Pdev);
    NTSTATUS (NTAPI *DwmPresentBlt)(const struct _RXGK_PRESENT_BLT *Blt);
} W32K_FULL_CALLOUTS, *PW32K_FULL_CALLOUTS;

/* win32kbase: once, first thing at the start of win32kfull */
NTSTATUS
NTAPI
W32kBaseRegisterFull(
    _In_ const W32K_FULL_CALLOUTS *Callouts);

/* win32kfull: what win32k.sys calls from its DriverEntry */
NTSTATUS
APIENTRY
Win32kFullInitialize(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath);
