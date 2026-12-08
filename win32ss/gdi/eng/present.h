/*
 * PROJECT:     NocturnalOS win32k
 * LICENSE:     GPL-2.0-or-later 
 * PURPOSE:     Shadow buffer, triple buffering, vsync pacing and layer composition
 * FILE:        win32ss/gdi/eng/present.h
 */

#ifndef __WIN32K_PRESENT_H
#define __WIN32K_PRESENT_H

#define PRESENT_MAX_DAMAGE      16
#define PRESENT_MAX_BUFFERS     3
#define PRESENT_MAX_LAYERS      32
#define PRESENT_MIN_HZ          24
#define PRESENT_MAX_HZ          240
#define PRESENT_DEFAULT_HZ      60
#define PRESENT_NO_BUFFER       ((ULONG)-1)

#define GDITAG_PRESENT_LAYER    'lpDG'

typedef enum _PRESENT_MODE
{
    PresentModeDirect = 0,
    PresentModeShadow = 1,
    PresentModeTriple = 2
} PRESENT_MODE;

enum _PRESENT_LAYER_FLAGS
{
    PLF_VISIBLE     = 0x00000001,
    PLF_OPAQUE      = 0x00000002,
    PLF_ALPHA       = 0x00000004,
    PLF_COLORKEY    = 0x00000008
};

typedef struct _PRESENT_DAMAGE
{
    ULONG cRects;
    RECTL arcl[PRESENT_MAX_DAMAGE];
} PRESENT_DAMAGE, *PPRESENT_DAMAGE;

typedef struct _PRESENT_LAYER
{
    LIST_ENTRY leLink;
    ULONG ulId;
    LONG lZOrder;
    ULONG fl;
    RECTL rclDst;
    POINTL ptlSrc;
    PSURFACE psurf;
    BLENDOBJ blend;
    ULONG ulColorKey;
} PRESENT_LAYER, *PPRESENT_LAYER;

typedef VOID
(NTAPI *PFN_PRESENT_WAITVBLANK)(
    _In_ PPDEVOBJ ppdev);

typedef struct _PRESENT_BUFFER
{
    HSURF hsurf;
    PSURFACE psurf;
    PRESENT_DAMAGE dmgStale;
} PRESENT_BUFFER, *PPRESENT_BUFFER;

typedef struct _PRESENT_STATS
{
    ULONGLONG ullTicks;
    ULONGLONG ullCommits;
    ULONGLONG ullPresents;
    ULONGLONG ullRectsCopied;
    ULONGLONG ullPixelsCopied;
    ULONGLONG ullAccelPresents;     /* presents the GPU copy engine did */
    ULONGLONG ullAccelRects;
    ULONGLONG ullAccelFallbacks;    /* rectangles it handed back to the processor */
} PRESENT_STATS, *PPRESENT_STATS;

typedef struct _PRESENT_CONTEXT
{
    PPDEVOBJ ppdev;
    PRESENT_MODE Mode;
    PSURFACE psurfFront;
    SIZEL sizl;
    ULONG iFormat;
    ULONG cBuffers;
    PRESENT_BUFFER aBuf[PRESENT_MAX_BUFFERS];
    ULONG iDraw;
    ULONG iLatest;
    ULONG iBusy;
    PRESENT_DAMAGE dmgPending;
    PRESENT_DAMAGE dmgPresent;
    KSPIN_LOCK slState;
    FAST_MUTEX fmPresent;
    LIST_ENTRY leLayers;
    ULONG cLayers;
    ULONG ulNextLayerId;
    HSURF hsurfScratch;
    PSURFACE psurfScratch;
    ULONG ulRefreshHz;
    PFN_PRESENT_WAITVBLANK pfnWaitVBlank;
    HANDLE hThread;
    PKTHREAD pThread;
    KEVENT evStop;
    KEVENT evWork;                  /* damage arrived while the thread sleeps */
    volatile LONG lIdle;            /* the thread waits on evWork, not the clock */
    KTIMER Timer;
    volatile LONG lStop;
    PRESENT_STATS Stats;

    /* The GPU copy engine for shadow -> front, Shadow mode only (present.c) */
    ULONG ulAccelGen;               /* generation the primary is bound to, 0: none */
    ULONG ulAccelRefusedGen;        /* generation not to try again */
    ULONG cAccelRetryTicks;         /* frames until the next bind attempt */
    ULONG cAccelErrors;             /* failed presents in a row */
    BOOLEAN bAccelDrop;             /* give the binding up at the next chance */

    /* The frame buffer itself when the driver hands it over (framebuf):
     * psurfFront is then this, not the driver's own shadow */
    HSURF hsurfScreen;
    PSURFACE psurfScreen;
} PRESENT_CONTEXT, *PPRESENT_CONTEXT;

/* Private escapes of the framebuf driver (framebuf.h), keep both in step */
#define FB_ESC_PRESENT_TAKE     0x4E4F0001
#define FB_ESC_PRESENT_RELEASE  0x4E4F0002

typedef struct _FB_PRESENT_SCREEN
{
    ULONG cjSize;
    PVOID pvScreen;
    LONG lDelta;
    ULONG cx;
    ULONG cy;
    ULONG iFormat;
} FB_PRESENT_SCREEN, *PFB_PRESENT_SCREEN;

extern PRESENT_MODE gPresentMode;

VOID
NTAPI
PresentDmg_vClear(
    _Out_ PPRESENT_DAMAGE pdmg);

BOOLEAN
NTAPI
PresentDmg_bIsEmpty(
    _In_ const PRESENT_DAMAGE *pdmg);

VOID
NTAPI
PresentDmg_vAdd(
    _Inout_ PPRESENT_DAMAGE pdmg,
    _In_ const RECTL *prcl,
    _In_ const RECTL *prclBounds);

VOID
NTAPI
PresentDmg_vUnion(
    _Inout_ PPRESENT_DAMAGE pdmgDst,
    _In_ const PRESENT_DAMAGE *pdmgSrc,
    _In_ const RECTL *prclBounds);

BOOL
NTAPI
Present_bCreate(
    _Inout_ PPDEVOBJ ppdev);

VOID
NTAPI
Present_vDestroy(
    _Inout_ PPDEVOBJ ppdev,
    _In_ BOOL bFlush);

VOID
NTAPI
Present_vMarkDirty(
    _In_ PPDEVOBJ ppdev,
    _In_ const RECTL *prcl);

VOID
NTAPI
Present_vMarkAllDirty(
    _In_ PPDEVOBJ ppdev);

VOID
NTAPI
Present_vKick(
    _In_ PPDEVOBJ ppdev);

VOID
NTAPI
Present_vSetVBlankCallback(
    _In_ PPDEVOBJ ppdev,
    _In_opt_ PFN_PRESENT_WAITVBLANK pfnWaitVBlank);

VOID
NTAPI
Present_vFlush(
    _In_ PPDEVOBJ ppdev);

NTSTATUS
NTAPI
Present_Layer_Create(
    _In_ PPDEVOBJ ppdev,
    _In_ HSURF hsurf,
    _In_ const RECTL *prclDst,
    _In_ const POINTL *pptlSrc,
    _In_ LONG lZOrder,
    _In_ ULONG fl,
    _In_opt_ const BLENDFUNCTION *pblend,
    _In_ ULONG ulColorKey,
    _Out_ PULONG pulId);

NTSTATUS
NTAPI
Present_Layer_Destroy(
    _In_ PPDEVOBJ ppdev,
    _In_ ULONG ulId);

NTSTATUS
NTAPI
Present_Layer_Move(
    _In_ PPDEVOBJ ppdev,
    _In_ ULONG ulId,
    _In_ LONG x,
    _In_ LONG y);

NTSTATUS
NTAPI
Present_Layer_SetZOrder(
    _In_ PPDEVOBJ ppdev,
    _In_ ULONG ulId,
    _In_ LONG lZOrder);

NTSTATUS
NTAPI
Present_Layer_SetAttributes(
    _In_ PPDEVOBJ ppdev,
    _In_ ULONG ulId,
    _In_ ULONG fl,
    _In_opt_ const BLENDFUNCTION *pblend,
    _In_ ULONG ulColorKey);

NTSTATUS
NTAPI
Present_Layer_Update(
    _In_ PPDEVOBJ ppdev,
    _In_ ULONG ulId,
    _In_opt_ const RECTL *prclDirty);

#endif /* !__WIN32K_PRESENT_H */
