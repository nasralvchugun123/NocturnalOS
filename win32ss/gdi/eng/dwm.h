/*
 * PROJECT:     NocturnalOS win32k
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Desktop composition window redirection and the software compositor
 * FILE:        win32ss/gdi/eng/dwm.h
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#ifndef __WIN32K_DWM_H
#define __WIN32K_DWM_H

struct _WND;
struct _DC;
struct _RXGK_PRESENT_BLT;

#define GDITAG_DWM              'mwDG'
#define GDITAG_DWM_BITS         'bwDG'

#include <dxgcmpss/kdraw/DWM/core/dwmcomp.h>

//# Round corners, antialiased by the compositor. Value: bits 0-7 radius,
//# 8-11 which corners (1 top left, 2 top right, 4 bottom left, 8 bottom right)
#define DWM_CORNER_PROP         0x4E48

//# The 1 px outline along the round corners. The window draws its outline as
//# a rectangle, so the compositor, which cuts the corners, has to carry the
//# line along the arc or the curve is left without a border. Value: bits 0-23
//# the colour (COLORREF), bit 24 set to enable. Shell frames get it from the
//# frame style, other round windows (start menu, flyouts) set it themselves
#define DWM_OUTLINE_PROP        0x4E49
#define DWM_OUTLINE_ENABLE      0x01000000

//# Glass. A window with this property (an integer atom, so user mode needs
//# no atom table) shows blurred glass wherever it painted the key colour:
//# what is below is blurred and the key is laid over it at the given alpha.
//# Everything else it draws stays opaque, so plain GDI works unchanged.
//# Value: bits 0-23 key and tint (COLORREF), 24-31 tint alpha, 32-39 blur
//# radius (0 for the default, 64 bit only)
#define DWM_GLASS_PROP          0x4E47
#ifdef _WIN64
#define DWM_GLASS_GET_RADIUS(v) ((ULONG)(((ULONG64)(v) >> 32) & 0xFF))
#else
#define DWM_GLASS_GET_RADIUS(v) 0
#endif

/* With the LWA_* of a layered window: UpdateLayeredWindow gave it a surface
 * of premultiplied alpha */
#define LWA_PIXELALPHA           0x80000000

/*
 * The redirection of a top level window: the surface all DCs of the window
 * and of its children draw into, and its place in the composition.
 *
 * Everything in here is guarded by the device lock of the composited PDEV.
 * The object is counted: the window holds one reference, every DC bound to
 * it another, so a DC that outlives its window still has somewhere to draw.
 */
#ifdef __cplusplus
typedef struct _DWM_REDIR : DWM_SPRITE
{
#else
typedef struct _DWM_REDIR
{
    /* The sprite: what the compositor last heard of the window. First, so
     * that the compositor of dwmcomp.c sees a DWM_SPRITE */
    DWM_SPRITE;
#endif

    LONG cRefs;
    PSURFACE psurf;
    HBITMAP hbm;
    PVOID pvBits;
    POINTL ptlOrg;              /* screen position of pixel 0,0 */

    BOOLEAN bLinked;
    ULONG ulRank;               /* place in the order before a sync */
    struct _WND *pwnd;          /* NULL once the window is gone */

    /* A paint in progress: its damage waits for EndPaint so that a half
     * painted window (erased, not drawn yet) is never composed */
    LONG cPaintHolds;
    ULONGLONG ullHoldStart;     /* interrupt time the hold began or last flushed */
    RECTL rclHeld;              /* surface coordinates, empty when nothing waits */

    /* dwm.exe: the mirror it reads, a copy of the surface taken under the
     * device lock at a commit, so it never sees a window half drawn */
    ULONG ulId;
    PVOID pvMirrorSection;      /* section object, referenced */
    PVOID pvMirror;             /* session space view */
    SIZEL sizlMirror;
    ULONG ulMirrorGen;          /* changes with the section */
    PVOID pvDwmView;            /* view of the mirror in dwm.exe, or NULL */
    ULONG ulDwmViewGen;
    ULONG ulDwmSession;         /* which dwm.exe the view belongs to */
} DWM_REDIR, *PDWM_REDIR;
/* A paint that takes longer than this is shown as it goes */
#define DWM_HOLD_MAX_100NS      (100 * 10000)

typedef struct _DWM_STATS
{
    ULONGLONG ullFrames;
    ULONGLONG ullRects;
    ULONGLONG ullPixels;
    ULONGLONG ullSyncs;
    ULONG cRedirs;
    ULONGLONG cjSurfaces;
} DWM_STATS, *PDWM_STATS;

/* Set by anything that changes what the top level windows look like from
 * above; the next UserLeave brings the sprites in line */
extern BOOLEAN gbDwmTreeDirty;

/* GDI side ******************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
DwmInitialize(VOID);

BOOLEAN
NTAPI
DwmIsActive(VOID);

/* The present context of a PDEV came up or goes away */
VOID
NTAPI
DwmAttach(
    _In_ PPDEVOBJ ppdev);

VOID
NTAPI
DwmDetach(
    _In_ PPDEVOBJ ppdev);

/* Composes what is damaged into the screen surface. Device lock held */
VOID
NTAPI
DwmCompose(
    _In_ PPDEVOBJ ppdev);

/* Nothing to compose and no paint hold waiting to run out: the present
 * thread may sleep until the next damage kicks it. No lock held */
BOOLEAN
NTAPI
DwmIsIdle(
    _In_ PPDEVOBJ ppdev);

/* A DC drew into a redirection surface. Device lock held */
VOID
NTAPI
DwmMarkDirty(
    _In_ PDWM_REDIR pRedir,
    _In_ const RECTL *prclSurf);

VOID
NTAPI
DwmDamageScreen(
    _In_opt_ const RECTL *prcl);

VOID
NTAPI
DwmReferenceRedir(
    _In_ PDWM_REDIR pRedir);

VOID
NTAPI
DwmDereferenceRedir(
    _In_ PDWM_REDIR pRedir);

VOID
NTAPI
DwmQueryStats(
    _Out_ PDWM_STATS pStats);

/* The DC binding: device coordinates of a redirected DC are surface ones */
BOOL
NTAPI
GreSetDCRedirection(
    _In_ HDC hdc,
    _In_opt_ PDWM_REDIR pRedir,
    _In_ LONG xScreen,
    _In_ LONG yScreen,
    _In_opt_ const RECTL *prclWindow);

/* BeginPaint and EndPaint: hold back or release what the DC draws */
BOOL
NTAPI
GreSetDCPaintHold(
    _In_ HDC hdc,
    _In_ BOOL bHold);

/* The DC lets go of its surface. DC locked */
VOID
NTAPI
DwmDropPaintHold(
    _Inout_ struct _DC *pdc);

BOOL
NTAPI
GreGetDCRedirection(
    _In_ HDC hdc,
    _Out_ PPOINTL pptlRedirOrg,
    _Out_ PSIZEL psizl);

/* USER side *****************************************************************/

/* The redirection a DC of this window has to draw into, NULL for the screen.
 * Creates or grows the surface as needed */
PDWM_REDIR
FASTCALL
IntDwmRedirForDC(
    _In_ struct _WND *pwnd);

/* Whether the top level window is composited (creates the surface on demand) */
BOOLEAN
FASTCALL
IntDwmIsRedirected(
    _In_ struct _WND *pwndTop);

/* layered.c: what SetLayeredWindowAttributes or UpdateLayeredWindow left */
BOOL
FASTCALL
IntGetLayeredAttributes(
    _In_ struct _WND *pwnd,
    _Out_ COLORREF *pcrKey,
    _Out_ BYTE *pbAlpha,
    _Out_ DWORD *pdwFlags);

/* windc.c: binds every DCE to its drawable anew */
VOID
FASTCALL
DceRebindAll(VOID);

VOID
FASTCALL
IntDwmWindowDestroyed(
    _In_ struct _WND *pwnd);

/* Brings the sprites in line with the window tree. User lock held exclusive */
VOID
FASTCALL
IntDwmSync(VOID);

/* dxgkrnl ********************************************************************/

/* Present of a D3DKMT allocation into a window, called by dxgkrnl */
NTSTATUS
NTAPI
DwmPresentBlt(
    _In_ const struct _RXGK_PRESENT_BLT *Blt);

#endif /* !__WIN32K_DWM_H */
