/*
 * PROJECT:     NocturnalOS Desktop Window Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     What win32k and dwm.exe trade: NtUserDwm* and their buffers
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/*
 * A frame, as dwm.exe sees it:
 *
 *  1. The present thread of win32k, at a vertical blank, finds damage. With
 *     dwm.exe connected and idle it commits: under the device lock, so no
 *     window is half drawn, it copies the damaged pixels of every window into
 *     the mirror of its surface that dwm.exe maps read only, takes a snapshot
 *     of the sprites and sets the wake event.
 *  2. dwm.exe takes the frame (NtUserDwmGetFrame): the snapshot, the views of
 *     the mirrors in its address space, the damage. It composes the damage
 *     into its back buffer.
 *  3. NtUserDwmPresent copies the composed rectangles into the screen surface
 *     and kicks the present thread, which puts them on the screen at the next
 *     vertical blank in one piece.
 *
 * Between 2 and 3 nothing is committed: the mirrors never change under
 * dwm.exe. A dwm.exe that keeps a frame longer than DWMK_HUNG_MS, or dies,
 * loses the screen to the compositor of win32k.
 */

#define DWMK_VERSION        2
#define DWMK_HUNG_MS        1000
#define DWMK_MAX_SPRITES    1024
#define DWMK_MAX_DAMAGE     16

typedef struct _DWMK_STARTUP
{
    ULONG cjSize;
    ULONG Version;
    HANDLE hWake;               /* in: auto reset event, set when a frame waits */
    ULONG cx;                   /* out: the screen */
    ULONG cy;
    PVOID pvBack;               /* out: the back buffer, 32 bpp top down */
    LONG lBackDelta;
    UCHAR Tier;                 /* out: best loops (GRE_TIER_*) for user mode */
    UCHAR Reserved[3];
} DWMK_STARTUP, *PDWMK_STARTUP;

typedef struct _DWMK_SPRITE
{
    ULONG ulId;
    ULONG fl;                   /* DWMSF_* */
    RECTL rcl;
    RECTL rclBounds;
    UCHAR bAlpha;
    UCHAR cBlur;
    UCHAR cCorner;
    UCHAR fCorners;
    UCHAR cShadowCorner;
    UCHAR Reserved[3];
    COLORREF crOutline;         /* DWMSF_OUTLINE */
    ULONG ulKey;
    RECTL rclSolid;
    SIZEL sizl;
    PVOID pvBits;               /* the mirror in dwm.exe, NULL: nothing to show */
    LONG lDelta;
    ULONG iRgn;                 /* first rectangle of the region */
    ULONG cRgn;
} DWMK_SPRITE, *PDWMK_SPRITE;

/* Followed by DWMK_SPRITE[cSprites] (top first) and RECTL[cRgnRects] */
typedef struct _DWMK_FRAME
{
    ULONG cjSize;               /* bytes written */
    ULONG cSprites;
    ULONG cRgnRects;
    ULONG cDamage;
    ULONGLONG ullSeq;
    RECTL arclDamage[DWMK_MAX_DAMAGE];
} DWMK_FRAME, *PDWMK_FRAME;

#define DWMK_FRAME_SPRITES(pf)  ((PDWMK_SPRITE)((pf) + 1))
#define DWMK_FRAME_RGN(pf)      ((PRECTL)(DWMK_FRAME_SPRITES(pf) + (pf)->cSprites))

NTSTATUS
NTAPI
NtUserDwmStartup(
    _Inout_ PDWMK_STARTUP pStartup);

/* STATUS_BUFFER_TOO_SMALL: *pcjNeeded says how much. STATUS_NO_MORE_ENTRIES:
 * no frame waits. STATUS_PORT_DISCONNECTED: win32k took the screen back */
NTSTATUS
NTAPI
NtUserDwmGetFrame(
    _Out_writes_bytes_(cjBuffer) PVOID pvBuffer,
    _In_ ULONG cjBuffer,
    _Out_ PULONG pcjNeeded);

NTSTATUS
NTAPI
NtUserDwmPresent(
    _In_reads_(cRects) const RECTL *prcl,
    _In_ ULONG cRects);
