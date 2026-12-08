/*
 * PROJECT:     NocturnalOS Desktop Window Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The compositor: sprites to pixels. Built into dwmcore.dll and,
 *              as the fallback while dwm.exe is not running, into win32kfull
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/* Redirection surfaces grow in steps so that a drag resize does not allocate
 * on every pixel */
#define DWM_SURFACE_GRAIN       128
#define DWM_MAX_SURFACE_DIM     16384

/* The soft shadow under a framed window: radius, drop and darkest alpha */
#define DWM_SHADOW_RADIUS       14
#define DWM_SHADOW_DROP         4
#define DWM_SHADOW_ALPHA        96

enum _DWM_SPRITE_FLAGS
{
    DWMSF_VISIBLE       = 0x00000001,
    DWMSF_ALPHA         = 0x00000002,   /* constant alpha (LWA_ALPHA) */
    DWMSF_COLORKEY      = 0x00000004,   /* LWA_COLORKEY */
    DWMSF_PIXELALPHA    = 0x00000008,   /* premultiplied alpha in the surface */
    DWMSF_REGION        = 0x00000010,   /* has a window region */
    DWMSF_SHADOW        = 0x00000020,
    DWMSF_DESKTOP       = 0x00000040,   /* the desktop window: the bottom layer */
    DWMSF_BLUR          = 0x00000080,   /* glass: what is below is blurred first */
    DWMSF_ROUND         = 0x00000100,   /* antialiased round corners */
    DWMSF_FRAME         = 0x00000200,   /* glass frame: rclSolid is never glass */
    DWMSF_OUTLINE       = 0x00000400    /* DWMSF_ROUND: 1 px outline along the arc */
};

#define DWMSF_BLENDED   (DWMSF_ALPHA | DWMSF_COLORKEY | DWMSF_PIXELALPHA | DWMSF_REGION | DWMSF_BLUR | DWMSF_ROUND)

#define DWM_CORNER_MAX          24
#define DWM_GLASS_RADIUS        10
#define DWM_GLASS_MAX_RADIUS    32

/* x * a / 255 for x, a in 0..255, exact */
#define DWM_MUL255(x, a)    ((((x) * (a)) + 128 + ((((x) * (a)) + 128) >> 8)) >> 8)

/* 32 bpp pixels, top down */
typedef struct _DWM_SURF
{
    PVOID pvScan0;
    LONG lDelta;
} DWM_SURF, *PDWM_SURF;

/* What the compositor needs of a top level window */
typedef struct _DWM_SPRITE
{
    LIST_ENTRY leZ;             /* z order, top first */
    ULONG fl;
    RECTL rcl;                  /* screen rectangle */
    RECTL rclBounds;            /* with the shadow */
    BYTE bAlpha;
    BYTE cBlur;                 /* blur radius of glass */
    BYTE cCorner;               /* corner radius */
    BYTE fCorners;              /* which corners are round */
    BYTE cShadowCorner;         /* corner radius the shadow follows, 0: square */
    COLORREF crOutline;         /* DWMSF_OUTLINE: colour of the line on the arc */
    ULONG ulKey;
    RECTL rclSolid;             /* DWMSF_FRAME: screen rectangle kept opaque */
    ULONG cRgnRects;            /* window region, relative to the window */
    PRECTL prclRgn;
    SIZEL sizl;                 /* size of the surface, at least the window */
    DWM_SURF Surf;              /* pvScan0 NULL: nothing to show yet */
} DWM_SPRITE, *PDWM_SPRITE;

typedef struct _DWMC_STATE
{
    UCHAR TierNow;              /* GRE_TIER_* of the loops while a compose runs */
    LIST_ENTRY leSprites;       /* top first */
    RECTL rclScreen;

    UCHAR ajShadowEdge[DWM_SHADOW_RADIUS + 1];
    UCHAR ajShadowCorner[DWM_SHADOW_RADIUS + 1][DWM_SHADOW_RADIUS + 1];

    /* The same as multipliers, four 16 bit lanes a pixel (255 - alpha three
     * times, then 255 for the byte that stays): the run left of the shadow
     * rectangle (dx from the radius down to 1), the one right of it (dx 1 up
     * to the radius), and dx 0 above and below the window */
    USHORT ausShadowLeft[DWM_SHADOW_RADIUS + 1][DWM_SHADOW_RADIUS * 4];
    USHORT ausShadowRight[DWM_SHADOW_RADIUS + 1][DWM_SHADOW_RADIUS * 4];
    USHORT ausShadowMid[DWM_SHADOW_RADIUS + 1][4];

    /* The blur scratch, kept between frames */
    PULONG pulBlurTmp;
    SIZE_T culBlurTmp;

    /* Corner coverage of the radius last asked for, 0 for none yet */
    LONG cCornerCov;
    UCHAR ajCornerCov[DWM_CORNER_MAX][DWM_CORNER_MAX];

    /* The same for the inner edge of the outline: radius one less, the arc
     * centre the same, so pixel (x, y) here is (x - 1, y - 1) of that arc */
    LONG cCornerCovIn;
    UCHAR ajCornerCovIn[DWM_CORNER_MAX][DWM_CORNER_MAX];
} DWMC_STATE;

/* One compositor per host: the sprite list, the screen and the tables */
extern DWMC_STATE gDwmc;

FORCEINLINE
BOOLEAN
DwmpIntersect(
    _Out_ PRECTL prclOut,
    _In_ const RECTL *prcl1,
    _In_ const RECTL *prcl2)
{
    prclOut->left = max(prcl1->left, prcl2->left);
    prclOut->top = max(prcl1->top, prcl2->top);
    prclOut->right = min(prcl1->right, prcl2->right);
    prclOut->bottom = min(prcl1->bottom, prcl2->bottom);

    return (prclOut->right > prclOut->left) && (prclOut->bottom > prclOut->top);
}

FORCEINLINE
BOOLEAN
DwmpContains(
    _In_ const RECTL *prclOuter,
    _In_ const RECTL *prclInner)
{
    return (prclOuter->left <= prclInner->left) &&
           (prclOuter->top <= prclInner->top) &&
           (prclOuter->right >= prclInner->right) &&
           (prclOuter->bottom >= prclInner->bottom);
}

FORCEINLINE
VOID
DwmpUnion(
    _Inout_ PRECTL prclDst,
    _In_ const RECTL *prcl)
{
    if (prclDst->right <= prclDst->left || prclDst->bottom <= prclDst->top)
    {
        *prclDst = *prcl;
        return;
    }

    prclDst->left = min(prclDst->left, prcl->left);
    prclDst->top = min(prclDst->top, prcl->top);
    prclDst->right = max(prclDst->right, prcl->right);
    prclDst->bottom = max(prclDst->bottom, prcl->bottom);
}

/* dwmcomp.c */
VOID DwmcInitialize(VOID);
VOID DwmcFreeScratch(VOID);

VOID
DwmpCopyRows(
    _Out_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjSrc,
    _In_ LONG lSrcDelta,
    _In_ LONG cx,
    _In_ LONG cy);

/* Grows prcl over every glass it touches: blur reads around each pixel */
VOID
DwmpGrowForGlass(
    _Inout_ PRECTL prcl);

/* Paints the sprites that show in prcl into psoDst, bottom to top */
VOID
DwmpComposeRect(
    _In_ DWM_SURF *psoDst,
    _In_ const RECTL *prcl);
