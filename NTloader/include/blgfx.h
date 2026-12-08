/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Display, drawing, fonts, text console and boot splash
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/* Colors are 0x00RRGGBB, the shadow buffer stores them as-is */
#define BL_RGB(r, g, b)     (((ULONG)(r) << 16) | ((ULONG)(g) << 8) | (ULONG)(b))

/* DISPLAY ********************************************************************/

typedef struct _BL_DISPLAY
{
    BOOLEAN Present;
    BOOLEAN DirectWrite;
    EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;
    EFI_HANDLE GopHandle;
    ULONG Mode;
    ULONG Width;
    ULONG Height;
    ULONG PixelsPerScanLine;
    EFI_GRAPHICS_PIXEL_FORMAT PixelFormat;
    EFI_PIXEL_BITMASK PixelMasks;
    ULONGLONG FrameBufferBase;
    ULONGLONG FrameBufferSize;
    ULONG RefreshMilliHz;
    ULONG MaxRefreshHz;

    /* What the UI draws into, Width pixels per line */
    PULONG Shadow;
} BL_DISPLAY, *PBL_DISPLAY;

extern BL_DISPLAY BlDisplay;

/* Resolution preference, NVRAM: width << 16 | height, or automatic */
#define BL_VIDEO_MODE_VARIABLE      L"NocturnalVideoMode"
#define BL_VIDEO_MODE_AUTOMATIC     0xFFFFFFFF

/* The UI keeps boot screens no larger than this, bigger ones are slow to paint */
#define BL_VIDEO_MAX_AUTO_WIDTH     1920
#define BL_VIDEO_MAX_AUTO_HEIGHT    1080

NTSTATUS
BlDisplayInitialize(
    _In_ BOOLEAN SelectMode);

VOID
BlDisplayClear(
    _In_ ULONG Color);

VOID
BlDisplayFlush(
    _In_ LONG X,
    _In_ LONG Y,
    _In_ LONG Width,
    _In_ LONG Height);

VOID
BlDisplayFlushAll(VOID);

ULONG
BlDisplayGetModeCount(VOID);

BOOLEAN
BlDisplayQueryMode(
    _In_ ULONG Mode,
    _Out_ PULONG Width,
    _Out_ PULONG Height);

NTSTATUS
BlDisplaySetMode(
    _In_ ULONG Mode);

ULONG
BlDisplayGetSavedPreference(VOID);

NTSTATUS
BlDisplaySavePreference(
    _In_ ULONG Preference);

/* DRAWING ********************************************************************/

VOID
BlGfxFillRect(
    _In_ LONG X,
    _In_ LONG Y,
    _In_ LONG Width,
    _In_ LONG Height,
    _In_ ULONG Color);

VOID
BlGfxBlendRect(
    _In_ LONG X,
    _In_ LONG Y,
    _In_ LONG Width,
    _In_ LONG Height,
    _In_ ULONG Color,
    _In_ ULONG Alpha);

VOID
BlGfxFillRoundRect(
    _In_ LONG X,
    _In_ LONG Y,
    _In_ LONG Width,
    _In_ LONG Height,
    _In_ LONG Radius,
    _In_ ULONG Color);

VOID
BlGfxDrawRoundFrame(
    _In_ LONG X,
    _In_ LONG Y,
    _In_ LONG Width,
    _In_ LONG Height,
    _In_ LONG Radius,
    _In_ ULONG Color);

static __inline ULONG
BlGfxBlend(
    _In_ ULONG Back,
    _In_ ULONG Front,
    _In_ ULONG Alpha)
{
    ULONG Inverse = 255 - Alpha;
    ULONG R = (((Back >> 16) & 0xFF) * Inverse + ((Front >> 16) & 0xFF) * Alpha) / 255;
    ULONG G = (((Back >> 8) & 0xFF) * Inverse + ((Front >> 8) & 0xFF) * Alpha) / 255;
    ULONG B = ((Back & 0xFF) * Inverse + (Front & 0xFF) * Alpha) / 255;

    return (R << 16) | (G << 8) | B;
}

/* FONTS **********************************************************************/

typedef struct _BL_GLYPH
{
    UCHAR Width;
    UCHAR Height;
    signed char BearingX;
    signed char BearingY;
    USHORT Advance;     /* in 1/16 pixel */
    ULONG Offset;       /* into 8-bit coverage data */
} BL_GLYPH;

typedef struct _BL_FONT
{
    UCHAR Height;
    UCHAR Ascent;
    UCHAR FirstChar;
    UCHAR LastChar;
    const BL_GLYPH *Glyphs;
    const UCHAR *Data;
} BL_FONT, *PBL_FONT;

extern const BL_FONT BlFontTitle;
extern const BL_FONT BlFontItem;
extern const BL_FONT BlFontSmall;

/* Y is the top of the text line, returns the advance in pixels */
LONG
BlGfxDrawText(
    _In_ const BL_FONT *Font,
    _In_ LONG X,
    _In_ LONG Y,
    _In_z_ PCSTR Text,
    _In_ ULONG Color);

LONG
BlGfxMeasureText(
    _In_ const BL_FONT *Font,
    _In_z_ PCSTR Text);

/* TEXT CONSOLE ***************************************************************/

VOID
BlConsoleInitialize(VOID);

VOID
BlConsoleWrite(
    _In_z_ PCSTR Text);

VOID
__cdecl
BlConsolePrint(
    _In_z_ _Printf_format_string_ PCSTR Format,
    ...);

VOID
BlConsoleSetColor(
    _In_ ULONG Color);

/* SPLASH *********************************************************************/

#define BL_SPLASH_BACKGROUND        BL_RGB(0, 0, 0)

NTSTATUS
BlSplashInitialize(VOID);

BOOLEAN
BlSplashIsActive(VOID);

VOID
BlSplashDraw(
    _In_ ULONG Reveal,
    _In_ ULONG LogoAlpha,
    _In_ ULONG Progress,
    _In_ ULONG BarAlpha);

VOID
BlSplashSetProgress(
    _In_ ULONG Progress);

ULONG
BlSplashGetProgress(VOID);

VOID
BlSplashSetHint(
    _In_opt_z_ PCSTR Text,
    _In_ ULONG Alpha);

VOID
BlSplashShutdown(VOID);

/* EOF */
