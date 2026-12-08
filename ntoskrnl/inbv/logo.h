/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Boot Theme & Animation header
 * COPYRIGHT:   Copyright 2020 Dmitry Borisov (di.sean@protonmail.com)
 */

#pragma once

//
// Positions of areas and images
//

#define VID_SCROLL_AREA_LEFT       32
#define VID_SCROLL_AREA_TOP        80
#define VID_SCROLL_AREA_RIGHT     631
#define VID_SCROLL_AREA_BOTTOM    400

#define VID_PROGRESS_BAR_LEFT     259
#define VID_PROGRESS_BAR_TOP      352
#define VID_PROGRESS_BAR_WIDTH    121
#define VID_PROGRESS_BAR_HEIGHT   12


//
// Boot Splash-Screen Functions
//

CODE_SEG("INIT")
BOOLEAN
NTAPI
BootAnimInitialize(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ ULONG Count);

VOID
NTAPI
BootAnimTickProgressBar(
    _In_ ULONG SubPercentTimes100);

CODE_SEG("INIT")
VOID
NTAPI
DisplayBootBitmap(
    _In_ BOOLEAN TextMode);

CODE_SEG("INIT")
VOID
NTAPI
FinalizeBootLogo(VOID);

VOID
NTAPI
DisplayShutdownBitmap(VOID);

VOID
NTAPI
DisplayShutdownText(VOID);
