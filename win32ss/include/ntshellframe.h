/*
 * PROJECT:     NocturnalOS win32k
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The frame style of top level windows, set by UXEngine through SystemParametersInfo
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/*
 * Two private SystemParametersInfo actions; uiParam is sizeof(SHELL_FRAME_STYLE).
 * While Flags has SFS_ENABLED, captioned top level windows get the shell
 * frame: a flat caption bar, a 1 px outline, neutral caption buttons and
 * corners rounded by the compositor. Without it they get the classic frame.
 *
 * The style lives in memory only: whoever sets it (uxehost.exe) sets it again
 * at every logon.
 */
#define SPI_GETSHELLFRAMESTYLE      0x7F00
#define SPI_SETSHELLFRAMESTYLE      0x7F01

#define SHELL_FRAME_STYLE_VERSION   1

#define SFS_ENABLED                 0x00000001

/* Index 0 is the inactive state, 1 the active one */
typedef struct _SHELL_FRAME_STYLE
{
    ULONG cbSize;
    ULONG Version;
    ULONG Flags;
    COLORREF crCaption[2];          /* caption bar */
    COLORREF crFrame[2];            /* sizing band around the client */
    COLORREF crOutline[2];          /* the 1 px line around the window */
    COLORREF crSeparator[2];        /* under the caption */
    COLORREF crTitle[2];
    COLORREF crGlyph[2];            /* caption button glyphs */
    COLORREF crGlyphDisabled;
    COLORREF crButtonHot;           /* behind a glyph under the mouse */
    COLORREF crButtonPressed;
    UCHAR cCorner;                  /* corner radius, 0 for square */
    UCHAR cGlyph;                   /* glyph size of the caption buttons */
    UCHAR cTitlePad;                /* from the left edge to the icon */
    UCHAR cIconGap;                 /* from the icon to the title */
} SHELL_FRAME_STYLE, *PSHELL_FRAME_STYLE;
