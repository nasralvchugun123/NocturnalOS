/*
 * PROJECT:     NocturnalOS Display Driver Model
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Header file to hold win32k dxvista information
 * COPYRIGHT:   Copyright 2025 Justin Miller <justin.miller@reactos.org>
 */

#pragma once

VOID
APIENTRY
DxStartupDxgkInt(VOID);

/* The link to dxgkrnl (gdi/ntgdi/d3dkmt.c) */
VOID
NTAPI
DxgkIntAttachDisplay(
    _In_ PPDEVOBJ ppdev);

VOID
NTAPI
DxgkIntNotifyCompose(
    _In_ ULONGLONG Pixels);

VOID
NTAPI
DxgkIntProcessCleanup(
    _In_ PEPROCESS Process);

/* The copy engine of the GPU for the present (gdi/eng/present.c) */
ULONG
NTAPI
DxgkIntAccelQuery(VOID);

NTSTATUS
NTAPI
DxgkIntAccelBindPrimary(
    _In_ ULONG Width,
    _In_ ULONG Height,
    _In_ PVOID FrontScan0,
    _In_ LONG FrontPitch,
    _In_ PVOID ShadowScan0,
    _In_ LONG ShadowPitch,
    _Out_ PULONG Generation);

NTSTATUS
NTAPI
DxgkIntAccelPresentBlt(
    _In_ ULONG Generation,
    _In_ ULONG Count,
    _In_reads_(Count) const RECTL *Rects);

VOID
NTAPI
DxgkIntAccelUnbindPrimary(
    _In_ ULONG Generation);
