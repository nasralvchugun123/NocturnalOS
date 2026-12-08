/*
 * PROJECT:     NocturnalOS Display Driver Model
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Hardware drivers <-> the firmware frame buffer miniport: display modes
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/*
 * The scan out stays the frame buffer of the firmware: same address, same
 * pitch. A hardware driver that owns the display engine can show a smaller
 * part of it, scaled up to the panel, and so offer more resolutions.
 *
 * The driver creates RXGK_MODE_DEVICE_NAME. The miniport sends it
 * IOCTL_RXGK_QUERY_MODE_INTERFACE as an internal device control from kernel
 * mode (METHOD_NEITHER, the buffer is the RXGK_MODE_INTERFACE) and calls the
 * functions it gets back at PASSIVE_LEVEL, one at a time.
 */

#define RXGK_MODE_DEVICE_NAME           L"\\Device\\RxgkDisplayModes"
#define RXGK_MODE_INTERFACE_VERSION     0x00010000
#define RXGK_MODE_MAX                   32

#define IOCTL_RXGK_QUERY_MODE_INTERFACE \
    CTL_CODE(FILE_DEVICE_VIDEO, 0x8F8, METHOD_NEITHER, FILE_ANY_ACCESS)

typedef struct _RXGK_MODE
{
    ULONG Width;
    ULONG Height;
    ULONG RefreshHz;
    ULONG Flags;                    /* RXGK_MODE_* */
} RXGK_MODE, *PRXGK_MODE;

#define RXGK_MODE_NATIVE                0x00000001  /* the timing of the panel, no scaling */

/*
 * QueryModes   the modes, native one included, at most RXGK_MODE_MAX.
 *              STATUS_DEVICE_NOT_READY while the driver is still starting.
 * SetMode      shows Width x Height of the frame buffer, from its first
 *              pixel, on the whole panel. Fails with the panel left as it
 *              was, the native mode always works.
 */
typedef NTSTATUS (NTAPI *PRXGK_QUERY_MODES)(_In_ PVOID Context, _Out_writes_(RXGK_MODE_MAX) PRXGK_MODE Modes,
                                            _Out_ PULONG Count);
typedef NTSTATUS (NTAPI *PRXGK_SET_MODE)(_In_ PVOID Context, _In_ ULONG Width, _In_ ULONG Height);

typedef struct _RXGK_MODE_INTERFACE
{
    ULONG Size;                     /* sizeof(RXGK_MODE_INTERFACE), in */
    ULONG Version;                  /* RXGK_MODE_INTERFACE_VERSION, in */
    PVOID Context;
    ULONGLONG FrameBuffer;          /* physical address of the scan out through the PCI BAR, 0 if not known */
    ULONGLONG FrameBufferAlt;       /* the same memory at its system address (APU carve-out), 0 if none */
    ULONG Pitch;                    /* bytes */
    PRXGK_QUERY_MODES QueryModes;
    PRXGK_SET_MODE SetMode;
} RXGK_MODE_INTERFACE, *PRXGK_MODE_INTERFACE;
