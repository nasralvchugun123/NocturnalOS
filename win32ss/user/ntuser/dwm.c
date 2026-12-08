/*
 * PROJECT:     NocturnalOS win32k
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Desktop composition: window redirection and the software compositor
 * FILE:        win32ss/user/ntuser/dwm.c
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <win32k.h>
#include <reactos/rddm/rxgkinterface.h>
DBG_DEFAULT_CHANNEL(UserMisc);

/*
 * How the early WDDM composition works here.
 *
 * Every top level window draws into a surface of its own instead of the
 * screen: all window DCs of the window and of its children are bound to that
 * redirection surface, with device coordinates relative to it. Nothing a
 * window draws can damage another one, so windows are no longer clipped
 * against their siblings and nothing has to be repainted when one of them is
 * moved, covered or uncovered.
 *
 * The screen is put together by the compositor: for every damaged rectangle
 * it paints the sprites (one per visible top level window, the desktop window
 * at the bottom) bottom to top into the shadow buffer of the present context,
 * honouring window regions, layered alpha and colour keys, and drops a soft
 * shadow under framed windows. The present thread then copies the rectangle
 * to the display, paced by the vertical blank of dxgkrnl.
 *
 * Locks: the device lock of the composited PDEV keeps drawing, composing and
 * the replacement of a surface apart; the composition lock below guards the
 * sprite list and the damage. Device lock first.
 */

BOOLEAN gbDwmTreeDirty = FALSE;

static struct
{
    BOOLEAN bEnabled;
    BOOLEAN bRebind;            /* the DCEs have to be bound anew */
    BOOLEAN bRepaint;           /* everything has to be painted anew */
    PPDEVOBJ ppdev;             /* the composited PDEV, NULL while inactive */
    HSEMAPHORE hsem;
    PRESENT_DAMAGE dmg;
    DWM_STATS Stats;

    /* What composing costs, logged every DWM_TIME_FRAMES frames */
    UCHAR TierLogged;
    ULONG cTimedFrames;
    ULONGLONG ullTimedTicks;
    ULONGLONG ullTimedPixels;} gDwm;

#define DwmLock()       EngAcquireSemaphore(gDwm.hsem)
#define DwmUnlock()     EngReleaseSemaphore(gDwm.hsem)

/* Frames with damage between two lines on what composing costs */
#define DWM_TIME_FRAMES 512

static const PCSTR gapszDwmTier[] = { "C", "SSE2", "SSE4.1", "AVX2" };

/* dwm.exe, below */
static BOOLEAN DwmpUserCommit(VOID);
static BOOLEAN DwmpUserWaiting(VOID);
static VOID DwmpUserStop(_In_ PCSTR pszWhy);
static VOID DwmpFreeMirror(_Inout_ PDWM_REDIR pRedir);
static ULONG gulDwmNextId;

/* Composition lock held */
static
VOID
DwmpDamage(
    _In_ const RECTL *prcl)
{
    if (gDwm.ppdev)
    {
        PresentDmg_vAdd(&gDwm.dmg, prcl, &gDwmc.rclScreen);
        Present_vKick(gDwm.ppdev);
    }
}

/* What a paint held back goes on the screen. Composition lock held */
static
VOID
DwmpFlushHeld(
    _Inout_ PDWM_REDIR pRedir)
{
    RECTL rcl = pRedir->rclHeld;

    if (rcl.right <= rcl.left || rcl.bottom <= rcl.top)
        return;

    RtlZeroMemory(&pRedir->rclHeld, sizeof(pRedir->rclHeld));

    if (!pRedir->bLinked || !(pRedir->fl & DWMSF_VISIBLE))
        return;

    rcl.left += pRedir->rcl.left;
    rcl.right += pRedir->rcl.left;
    rcl.top += pRedir->rcl.top;
    rcl.bottom += pRedir->rcl.top;
    DwmpDamage(&rcl);
}

/* REDIRECTION OBJECTS ********************************************************/

VOID
NTAPI
DwmReferenceRedir(
    _In_ PDWM_REDIR pRedir)
{
    InterlockedIncrement(&pRedir->cRefs);
}

static
VOID
DwmpFreeSurface(
    _Inout_ PDWM_REDIR pRedir)
{
    if (pRedir->psurf)
    {
        gDwm.Stats.cjSurfaces -= (ULONGLONG)pRedir->sizl.cx * pRedir->sizl.cy * 4;

        /* The bits belong to the surface object: a DC that still has it
         * selected keeps them alive until it lets go */
        SURFACE_ShareUnlockSurface(pRedir->psurf);
        EngDeleteSurface((HSURF)pRedir->hbm);
        pRedir->psurf = NULL;
        pRedir->hbm = NULL;
        pRedir->Surf.pvScan0 = NULL;
        pRedir->Surf.lDelta = 0;
    }
}

VOID
NTAPI
DwmDereferenceRedir(
    _In_ PDWM_REDIR pRedir)
{
    if (InterlockedDecrement(&pRedir->cRefs) != 0)
        return;

    ASSERT(!pRedir->bLinked);

    DwmLock();
    DwmpFreeSurface(pRedir);
    DwmpFreeMirror(pRedir);
    gDwm.Stats.cRedirs--;
    DwmUnlock();

    if (pRedir->prclRgn)
        ExFreePoolWithTag(pRedir->prclRgn, GDITAG_DWM);

    ExFreePoolWithTag(pRedir, GDITAG_DWM);
}

static
PSURFACE
DwmpCreateBitmap(
    _In_ PPDEVOBJ ppdev,
    _In_ SIZEL sizl,
    _Out_ HBITMAP *phbm)
{
    HBITMAP hbm;
    PSURFACE psurf;

    /* Window surfaces are big: take them from a section, the pool is small */
    hbm = EngCreateBitmap(sizl, sizl.cx * 4, BMF_32BPP, BMF_TOPDOWN | BMF_KMSECTION, NULL);
    if (!hbm)
        hbm = EngCreateBitmap(sizl, sizl.cx * 4, BMF_32BPP, BMF_TOPDOWN, NULL);
    if (!hbm)
        return NULL;

    psurf = SURFACE_ShareLockSurface(hbm);
    if (!psurf)
    {
        EngDeleteSurface((HSURF)hbm);
        return NULL;
    }

    /* Same pixel layout as the screen: composing is a plain copy */
    psurf->SurfObj.hdev = (HDEV)ppdev;
    psurf->SurfObj.dhpdev = ppdev->dhpdev;
    psurf->flags &= ~HOOK_FLAGS;
    SURFACE_vSetPalette(psurf, ppdev->ppalSurf);

    *phbm = hbm;
    return psurf;
}

/* Makes the surface hold at least cx by cy. Device and composition lock held */
static
BOOLEAN
DwmpEnsureSurface(
    _Inout_ PDWM_REDIR pRedir,
    _In_ LONG cx,
    _In_ LONG cy)
{
    PPDEVOBJ ppdev = gDwm.ppdev;
    PSURFACE psurfNew;
    HBITMAP hbmNew;
    SIZEL sizl;

    if (pRedir->psurf && cx <= pRedir->sizl.cx && cy <= pRedir->sizl.cy)
        return TRUE;

    if (!ppdev || cx <= 0 || cy <= 0)
        return FALSE;

    sizl.cx = ALIGN_UP_BY(max(cx, pRedir->sizl.cx), DWM_SURFACE_GRAIN);
    sizl.cy = ALIGN_UP_BY(max(cy, pRedir->sizl.cy), DWM_SURFACE_GRAIN);
    if (sizl.cx > DWM_MAX_SURFACE_DIM || sizl.cy > DWM_MAX_SURFACE_DIM)
        return FALSE;

    psurfNew = DwmpCreateBitmap(ppdev, sizl, &hbmNew);
    if (!psurfNew)
    {
        ERR("DWM: no memory for a %ldx%ld window surface\n", sizl.cx, sizl.cy);
        return FALSE;
    }

    if (pRedir->psurf)
    {
        /* What was drawn so far stays where it is */
        DwmpCopyRows(psurfNew->SurfObj.pvScan0,
                     psurfNew->SurfObj.lDelta,
                     pRedir->psurf->SurfObj.pvScan0,
                     pRedir->psurf->SurfObj.lDelta,
                     pRedir->sizl.cx,
                     pRedir->sizl.cy);
        DwmpFreeSurface(pRedir);
    }

    pRedir->psurf = psurfNew;
    pRedir->hbm = hbmNew;
    pRedir->sizl = sizl;
    pRedir->Surf.pvScan0 = psurfNew->SurfObj.pvScan0;
    pRedir->Surf.lDelta = psurfNew->SurfObj.lDelta;
    gDwm.Stats.cjSurfaces += (ULONGLONG)sizl.cx * sizl.cy * 4;

    return TRUE;
}

/* DC BINDING *****************************************************************/

BOOL
NTAPI
GreSetDCRedirection(
    _In_ HDC hdc,
    _In_opt_ PDWM_REDIR pRedir,
    _In_ LONG xScreen,
    _In_ LONG yScreen,
    _In_opt_ const RECTL *prclWindow)
{
    PDWM_REDIR pRedirOld;
    PDC pdc;

    pdc = DC_LockDc(hdc);
    if (!pdc)
        return FALSE;

    /* A hold belongs to the surface the paint began on */
    DwmDropPaintHold(pdc);

    pRedirOld = pdc->pvRedir;

    if (pRedir)
    {
        DwmReferenceRedir(pRedir);
        pdc->ptlRedirOrg = pRedir->ptlOrg;
    }
    else
    {
        pdc->ptlRedirOrg.x = 0;
        pdc->ptlRedirOrg.y = 0;
    }

    pdc->pvRedir = pRedir;

    /* Device coordinates are those of the surface the DC draws into */
    pdc->ptlDCOrig.x = xScreen - pdc->ptlRedirOrg.x;
    pdc->ptlDCOrig.y = yScreen - pdc->ptlRedirOrg.y;
    pdc->ptlFillOrigin.x = pdc->dclevel.ptlBrushOrigin.x + pdc->ptlDCOrig.x;
    pdc->ptlFillOrigin.y = pdc->dclevel.ptlBrushOrigin.y + pdc->ptlDCOrig.y;

    if (prclWindow)
        pdc->erclWindow = *prclWindow;

    DC_UnlockDc(pdc);

    if (pRedirOld)
        DwmDereferenceRedir(pRedirOld);

    return TRUE;
}

BOOL
NTAPI
GreGetDCRedirection(
    _In_ HDC hdc,
    _Out_ PPOINTL pptlRedirOrg,
    _Out_ PSIZEL psizl)
{
    PDWM_REDIR pRedir;
    PDC pdc;

    pptlRedirOrg->x = pptlRedirOrg->y = 0;
    psizl->cx = psizl->cy = 0;

    pdc = DC_LockDc(hdc);
    if (!pdc)
        return FALSE;

    pRedir = pdc->pvRedir;
    if (pRedir)
    {
        *pptlRedirOrg = pdc->ptlRedirOrg;
        *psizl = pRedir->sizl;
    }

    DC_UnlockDc(pdc);
    return pRedir != NULL;
}

/* DAMAGE *********************************************************************/

VOID
NTAPI
DwmMarkDirty(
    _In_ PDWM_REDIR pRedir,
    _In_ const RECTL *prclSurf)
{
    RECTL rcl, rclSurf;

    if (!pRedir->bLinked)
        return;

    DwmLock();

    if (pRedir->bLinked && (pRedir->fl & DWMSF_VISIBLE))
    {
        /* Clip to the surface before moving to the screen: the rectangle of
         * an unclipped drawing call can be anything */
        rclSurf.left = 0;
        rclSurf.top = 0;
        rclSurf.right = pRedir->rcl.right - pRedir->rcl.left;
        rclSurf.bottom = pRedir->rcl.bottom - pRedir->rcl.top;

        if (!DwmpIntersect(&rcl, prclSurf, &rclSurf))
        {
            /* Nothing of it is on the window */
        }
        else if (pRedir->cPaintHolds > 0)
        {
            ULONGLONG ullNow = KeQueryInterruptTime();

            DwmpUnion(&pRedir->rclHeld, &rcl);
            if (ullNow - pRedir->ullHoldStart >= DWM_HOLD_MAX_100NS)
            {
                pRedir->ullHoldStart = ullNow;
                DwmpFlushHeld(pRedir);
            }
            else if (gDwm.ppdev)
            {
                /* The present thread times the hold out */
                Present_vKick(gDwm.ppdev);
            }
        }
        else
        {
            rcl.left += pRedir->rcl.left;
            rcl.right += pRedir->rcl.left;
            rcl.top += pRedir->rcl.top;
            rcl.bottom += pRedir->rcl.top;
            DwmpDamage(&rcl);
        }
    }

    DwmUnlock();
}

/* PAINT HOLDS ****************************************************************/

static
VOID
DwmpUnhold(
    _Inout_ PDWM_REDIR pRedir)
{
    DwmLock();
    if (pRedir->cPaintHolds > 0 && --pRedir->cPaintHolds == 0)
        DwmpFlushHeld(pRedir);
    DwmUnlock();
}

VOID
NTAPI
DwmDropPaintHold(
    _Inout_ PDC pdc)
{
    if (!pdc->bPaintHold)
        return;

    pdc->bPaintHold = FALSE;
    if (pdc->pvRedir)
        DwmpUnhold(pdc->pvRedir);
}

BOOL
NTAPI
GreSetDCPaintHold(
    _In_ HDC hdc,
    _In_ BOOL bHold)
{
    PDWM_REDIR pRedir;
    PDC pdc;

    pdc = DC_LockDc(hdc);
    if (!pdc)
        return FALSE;

    pRedir = pdc->pvRedir;

    if (!bHold)
    {
        DwmDropPaintHold(pdc);
    }
    else if (pRedir && !pdc->bPaintHold)
    {
        pdc->bPaintHold = TRUE;

        DwmLock();
        if (pRedir->cPaintHolds++ == 0)
            pRedir->ullHoldStart = KeQueryInterruptTime();
        DwmUnlock();
    }

    DC_UnlockDc(pdc);
    return TRUE;
}

VOID
NTAPI
DwmDamageScreen(
    _In_opt_ const RECTL *prcl)
{
    DwmLock();
    DwmpDamage(prcl ? prcl : &gDwmc.rclScreen);
    DwmUnlock();
}


VOID
NTAPI
DwmCompose(
    _In_ PPDEVOBJ ppdev)
{
    PRESENT_DAMAGE dmg;
    RECTL arclDone[PRESENT_MAX_DAMAGE];
    ULONG cDone = 0;
    SURFOBJ *psoDst;
    ULONG i, j;
    LARGE_INTEGER liStart, liEnd, liFreq;
    ULONGLONG ullPixels = 0;
#ifdef GRE_HAVE_SIMD
    XSTATE_SAVE XStateSave;
    BOOLEAN bXStateSaved = FALSE;
#endif

    if (gDwm.ppdev != ppdev || !ppdev->pSurface)
        return;

    DwmLock();

    /* A paint that went quiet without EndPaint is shown anyway */
    if (gDwm.ppdev == ppdev)
    {
        ULONGLONG ullNow = KeQueryInterruptTime();
        PLIST_ENTRY ple;

        for (ple = gDwmc.leSprites.Flink; ple != &gDwmc.leSprites; ple = ple->Flink)
        {
            PDWM_REDIR pRedir = CONTAINING_RECORD(ple, DWM_REDIR, leZ);

            if (pRedir->cPaintHolds > 0 &&
                ullNow - pRedir->ullHoldStart >= DWM_HOLD_MAX_100NS)
            {
                pRedir->ullHoldStart = ullNow;
                DwmpFlushHeld(pRedir);
            }
        }
    }

    /* dwm.exe composes: hand it the frame. FALSE once it is gone */
    if (gDwm.ppdev == ppdev && DwmpUserCommit())
    {
        DwmUnlock();
        return;
    }

    if (gDwm.ppdev != ppdev || PresentDmg_bIsEmpty(&gDwm.dmg))
    {
        DwmUnlock();
        return;
    }

    dmg = gDwm.dmg;
    PresentDmg_vClear(&gDwm.dmg);

    psoDst = &ppdev->pSurface->SurfObj;
    if (psoDst->iBitmapFormat != BMF_32BPP || !psoDst->pvScan0 || psoDst->lDelta <= 0)
    {
        DwmUnlock();
        return;
    }

    liStart = KeQueryPerformanceCounter(NULL);

    /* The tier of the loops for this frame. The present thread is a system
     * thread: it only keeps the upper halves of the YMM registers across
     * context switches while it has its extended state saved */
    gDwmc.TierNow = gGreCpu.Tier;
#ifdef GRE_HAVE_SIMD
    if (gGreCpu.bAvx2 &&
        NT_SUCCESS(KeSaveExtendedProcessorState(XSTATE_MASK_AVX, &XStateSave)))
    {
        bXStateSaved = TRUE;
        if (XStateSave.XStateContext.Mask & XSTATE_MASK_AVX)
            gDwmc.TierNow = GRE_TIER_AVX2;
    }

    /* Whatever ran here last may have left the upper halves dirty, and
     * then every SSE instruction pays for it. They are nobody's now */
    if (gGreCpu.bAvx)
        __asm__ __volatile__("vzeroupper" ::: "memory");
#endif

    for (i = 0; i < dmg.cRects; i++)
    {
        RECTL rcl;

        if (!DwmpIntersect(&rcl, &dmg.arcl[i], &gDwmc.rclScreen))
            continue;

        DwmpGrowForGlass(&rcl);

        //# Two damaged spots on one glass grow to the same rectangle: once is enough
        for (j = 0; j < cDone; j++)
        {
            if (DwmpContains(&arclDone[j], &rcl))
                break;
        }
        if (j < cDone)
            continue;
        arclDone[cDone++] = rcl;

        /* The pointer lives in the screen surface: lift it out of the way */
        MouseSafetyOnDrawStart(ppdev, rcl.left, rcl.top, rcl.right, rcl.bottom);
        {
            DWM_SURF Dst = { psoDst->pvScan0, psoDst->lDelta };
            DwmpComposeRect(&Dst, &rcl);
        }
        MouseSafetyOnDrawEnd(ppdev);

        Present_vMarkDirty(ppdev, &rcl);

        gDwm.Stats.ullRects++;
        gDwm.Stats.ullPixels += (ULONGLONG)(rcl.right - rcl.left) * (rcl.bottom - rcl.top);
        ullPixels += (ULONGLONG)(rcl.right - rcl.left) * (rcl.bottom - rcl.top);
    }

    /* Now and then a line on what it costs, and which loops did it */
    liEnd = KeQueryPerformanceCounter(&liFreq);
    if (gDwm.TierLogged != gDwmc.TierNow + 1)
    {
        gDwm.TierLogged = gDwmc.TierNow + 1;
        INFO("DWM: composing with the %s loops\n", gapszDwmTier[gDwmc.TierNow]);
    }
    gDwm.ullTimedTicks += (ULONGLONG)(liEnd.QuadPart - liStart.QuadPart);
    gDwm.ullTimedPixels += ullPixels;
    if (++gDwm.cTimedFrames >= DWM_TIME_FRAMES && liFreq.QuadPart > 0)
    {
        ULONGLONG ullUs = gDwm.ullTimedTicks * 1000000ULL / (ULONGLONG)liFreq.QuadPart;

        TRACE("DWM: %lu frames of %I64u kpx each, %I64u us a frame, %I64u us a megapixel (%s)\n",
            gDwm.cTimedFrames,
            gDwm.ullTimedPixels / gDwm.cTimedFrames / 1000,
            ullUs / gDwm.cTimedFrames,
            gDwm.ullTimedPixels ? ullUs * 1000000ULL / gDwm.ullTimedPixels : 0,
            gapszDwmTier[gDwmc.TierNow]);
        gDwm.cTimedFrames = 0;
        gDwm.ullTimedTicks = 0;
        gDwm.ullTimedPixels = 0;
    }

#ifdef GRE_HAVE_SIMD
    if (bXStateSaved)
        KeRestoreExtendedProcessorState(&XStateSave);
#endif
    gDwmc.TierNow = gGreCpu.Tier;

    gDwm.Stats.ullFrames++;
    DwmUnlock();

    /* The frame statistics are kept by dxgkrnl */
    DxgkIntNotifyCompose(0);
}

BOOLEAN
NTAPI
DwmIsIdle(
    _In_ PPDEVOBJ ppdev)
{
    PLIST_ENTRY ple;
    BOOLEAN bIdle;

    if (gDwm.ppdev != ppdev)
        return TRUE;

    DwmLock();

    /* A frame dwm.exe holds keeps the clock going: its watchdog runs there */
    bIdle = PresentDmg_bIsEmpty(&gDwm.dmg) && !DwmpUserWaiting();

    /* Held damage needs the clock: DwmCompose shows it when the hold runs out */
    for (ple = gDwmc.leSprites.Flink; bIdle && ple != &gDwmc.leSprites; ple = ple->Flink)
    {
        PDWM_REDIR pRedir = CONTAINING_RECORD(ple, DWM_REDIR, leZ);

        if (pRedir->cPaintHolds > 0 &&
            pRedir->rclHeld.right > pRedir->rclHeld.left &&
            pRedir->rclHeld.bottom > pRedir->rclHeld.top)
        {
            bIdle = FALSE;
        }
    }

    DwmUnlock();
    return bIdle;
}

VOID
NTAPI
DwmQueryStats(
    _Out_ PDWM_STATS pStats)
{
    DwmLock();
    *pStats = gDwm.Stats;
    DwmUnlock();
}

/* ATTACH *********************************************************************/

BOOLEAN
NTAPI
DwmIsActive(VOID)
{
    return gDwm.ppdev != NULL;
}

static
VOID
DwmpUnlinkAll(VOID)
{
    while (!IsListEmpty(&gDwmc.leSprites))
    {
        PDWM_REDIR pRedir = CONTAINING_RECORD(RemoveHeadList(&gDwmc.leSprites), DWM_REDIR, leZ);

        pRedir->bLinked = FALSE;
        InitializeListHead(&pRedir->leZ);
    }
}

VOID
NTAPI
DwmAttach(
    _In_ PPDEVOBJ ppdev)
{
    PSURFACE psurf = ppdev->pSurface;

    if (!gDwm.bEnabled || gDwm.ppdev || !ppdev->pPresent || !psurf)
        return;

    /* One shadow buffer of 32 bit pixels is what the compositor writes */
    if (ppdev->pPresent->Mode != PresentModeShadow ||
        psurf->SurfObj.iBitmapFormat != BMF_32BPP ||
        psurf->SurfObj.lDelta <= 0 ||
        (gpmdev && gpmdev->cDev > 1))
    {
        ERR("DWM: this display cannot be composited, windows draw directly\n");
        return;
    }

    DwmLock();
    gDwmc.rclScreen.left = 0;
    gDwmc.rclScreen.top = 0;
    gDwmc.rclScreen.right = psurf->SurfObj.sizlBitmap.cx;
    gDwmc.rclScreen.bottom = psurf->SurfObj.sizlBitmap.cy;
    PresentDmg_vClear(&gDwm.dmg);
    gDwm.ppdev = ppdev;
    DwmpDamage(&gDwmc.rclScreen);
    DwmUnlock();

    /* Bind what is already there to window surfaces and have it painted */
    gDwm.bRebind = TRUE;
    gDwm.bRepaint = TRUE;
    gbDwmTreeDirty = TRUE;

    INFO("DWM: composition is on, %ldx%ld\n", gDwmc.rclScreen.right, gDwmc.rclScreen.bottom);
}

VOID
NTAPI
DwmDetach(
    _In_ PPDEVOBJ ppdev)
{
    if (gDwm.ppdev != ppdev)
        return;

    DwmLock();
    DwmpUserStop("the display goes away");
    gDwm.ppdev = NULL;
    DwmpUnlinkAll();
    PresentDmg_vClear(&gDwm.dmg);
    DwmcFreeScratch();
    DwmUnlock();

    /* The windows go back to the screen with the next sync */
    gDwm.bRebind = TRUE;
    gDwm.bRepaint = TRUE;
    gbDwmTreeDirty = TRUE;
}

CODE_SEG("INIT")
VOID
NTAPI
DwmInitialize(VOID)
{
    RtlZeroMemory(&gDwm, sizeof(gDwm));
    InitializeListHead(&gDwmc.leSprites);
    gDwm.hsem = EngCreateSemaphore();
    DwmcInitialize();

    /* On unless the registry says otherwise */
    gDwm.bEnabled = (gDwm.hsem != NULL) &&
                    RegGetSectionDWORD(L"DWM", L"Composition", 1) != 0;

    /* GreInitCpuFeatures ran first; DWM\Simd, Sse41 and Avx2 are read there */
    gDwmc.TierNow = gGreCpu.Tier;
}

/* USER SIDE ******************************************************************/

static
PDWM_REDIR
IntDwmEnsure(
    _In_ PWND pwndTop)
{
    PDWM_REDIR pRedir = pwndTop->pDwmRedir;
    PPDEVOBJ ppdev = gDwm.ppdev;
    LONG cx = pwndTop->rcWindow.right - pwndTop->rcWindow.left;
    LONG cy = pwndTop->rcWindow.bottom - pwndTop->rcWindow.top;
    BOOLEAN bOk;

    if (!ppdev)
        return NULL;

    if (!pRedir)
    {
        /* A window gets its surface when there is something to show */
        if (!(pwndTop->style & WS_VISIBLE) || cx <= 0 || cy <= 0 ||
            (pwndTop->state2 & WNDS2_INDESTROY) || (pwndTop->state & WNDS_DESTROYED))
        {
            return NULL;
        }

        pRedir = ExAllocatePoolWithTag(NonPagedPool, sizeof(*pRedir), GDITAG_DWM);
        if (!pRedir)
            return NULL;

        RtlZeroMemory(pRedir, sizeof(*pRedir));
        pRedir->cRefs = 1;
        pRedir->ulId = (ULONG)InterlockedIncrement((PLONG)&gulDwmNextId);
        pRedir->pwnd = pwndTop;
        InitializeListHead(&pRedir->leZ);
    }

    if (!pRedir->psurf || cx > pRedir->sizl.cx || cy > pRedir->sizl.cy)
    {
        EngAcquireSemaphore(ppdev->hsemDevLock);
        DwmLock();
        bOk = DwmpEnsureSurface(pRedir, cx, cy);
        if (bOk && !pwndTop->pDwmRedir)
            gDwm.Stats.cRedirs++;
        DwmUnlock();
        EngReleaseSemaphore(ppdev->hsemDevLock);

        if (!bOk)
        {
            if (!pwndTop->pDwmRedir)
            {
                ExFreePoolWithTag(pRedir, GDITAG_DWM);
                return NULL;
            }

            /* Could not grow: keep what there is, drawing past it is clipped */
        }
    }

    if (!pwndTop->pDwmRedir)
    {
        pwndTop->pDwmRedir = pRedir;
        gbDwmTreeDirty = TRUE;
    }

    pRedir->ptlOrg.x = pwndTop->rcWindow.left;
    pRedir->ptlOrg.y = pwndTop->rcWindow.top;

    return pRedir;
}

BOOLEAN
FASTCALL
IntDwmIsRedirected(
    _In_ PWND pwndTop)
{
    if (!gDwm.ppdev)
        return FALSE;

    return IntDwmEnsure(pwndTop) != NULL;
}

PDWM_REDIR
FASTCALL
IntDwmRedirForDC(
    _In_ PWND pwnd)
{
    PWND pwndTop = pwnd, pwndParent;

    if (!gDwm.ppdev)
        return NULL;

    for (;;)
    {
        pwndParent = pwndTop->spwndParent;
        if (!pwndParent)
        {
            /* A root: only the desktop window is drawn, and only its own
             * thread paints the layer below the windows. Anybody else who
             * asks for a DC of it means the screen as a whole */
            if (!UserIsDesktopWindow(pwndTop) ||
                pwndTop->head.pti != PsGetCurrentThreadWin32Thread())
            {
                return NULL;
            }
            break;
        }

        if (UserIsDesktopWindow(pwndParent))
            break;

        pwndTop = pwndParent;
    }

    return IntDwmEnsure(pwndTop);
}

VOID
FASTCALL
IntDwmWindowDestroyed(
    _In_ PWND pwnd)
{
    PDWM_REDIR pRedir = pwnd->pDwmRedir;

    if (!pRedir)
        return;

    pwnd->pDwmRedir = NULL;

    DwmLock();
    if (pRedir->bLinked)
    {
        DwmpDamage(&pRedir->rclBounds);
        RemoveEntryList(&pRedir->leZ);
        InitializeListHead(&pRedir->leZ);
        pRedir->bLinked = FALSE;
    }
    pRedir->pwnd = NULL;
    DwmUnlock();

    DwmDereferenceRedir(pRedir);
}

/* Copies the window region as rectangles relative to the window */
static
BOOLEAN
IntDwmFetchRegion(
    _In_ PWND pwnd,
    _In_ ULONG cOld,
    _In_opt_ const RECTL *prclOld,
    _Out_ PULONG pcRects,
    _Out_ PRECTL *pprcl)
{
    PREGION prgn;
    PRECTL prcl = NULL;
    ULONG cRects;

    *pcRects = 0;
    *pprcl = NULL;

    if (!pwnd->hrgnClip || (pwnd->style & WS_MINIMIZE))
        return FALSE;

    prgn = REGION_LockRgn(pwnd->hrgnClip);
    if (!prgn)
        return FALSE;

    cRects = prgn->rdh.nCount;

    /* Most syncs find the region as it was: keep the copy, no allocation */
    if (cRects && cRects == cOld && prclOld &&
        RtlEqualMemory(prclOld, prgn->Buffer, cRects * sizeof(RECTL)))
    {
        REGION_UnlockRgn(prgn);
        *pcRects = cRects;
        *pprcl = (PRECTL)prclOld;
        return TRUE;
    }

    if (cRects)
    {
        prcl = ExAllocatePoolWithTag(NonPagedPool, cRects * sizeof(RECTL), GDITAG_DWM);
        if (prcl)
            RtlCopyMemory(prcl, prgn->Buffer, cRects * sizeof(RECTL));
        else
            cRects = 0;
    }

    REGION_UnlockRgn(prgn);

    *pcRects = cRects;
    *pprcl = prcl;
    return TRUE;
}

static
BOOLEAN
IntDwmWantsShadow(
    _In_ PWND pwnd)
{
    /* Display > Appearance > shadows */
    if (!SPITESTPREF(UPM_DROPSHADOW))
        return FALSE;

    if (pwnd->style & WS_MINIMIZE)
        return FALSE;

    /* A frame of any kind, or what asks for one: menus, tooltips */
    if ((pwnd->style & WS_CAPTION) == WS_CAPTION || (pwnd->style & WS_THICKFRAME))
        return TRUE;

    if (pwnd->pcls && (pwnd->pcls->style & CS_DROPSHADOW))
        return TRUE;

    return pwnd->fnid == FNID_MENU;
}

/* Brings one sprite up to date. Device and composition lock held */
static
VOID
IntDwmUpdateSprite(
    _Inout_ PDWM_REDIR pRedir,
    _In_ PWND pwnd,
    _In_ BOOLEAN bDesktop)
{
    RECTL rclOld = pRedir->rcl, rclBoundsOld = pRedir->rclBounds, rclSolidOld = pRedir->rclSolid;
    ULONG flOld = pRedir->fl, ulKeyOld = pRedir->ulKey;
    BYTE bAlphaOld = pRedir->bAlpha, cShadowCornerOld = pRedir->cShadowCorner;
    BYTE cBlurOld = pRedir->cBlur, cCornerOld = pRedir->cCorner, fCornersOld = pRedir->fCorners;
    COLORREF crOutlineOld = pRedir->crOutline;
    ULONG cRgnOld = pRedir->cRgnRects;
    PRECTL prclRgnOld = pRedir->prclRgn;
    BOOLEAN bWasLinked = pRedir->bLinked, bChanged;
    COLORREF crKey;
    BYTE bAlpha;
    DWORD dwLayer;
    ULONG fl = DWMSF_VISIBLE;

    pRedir->rcl = pwnd->rcWindow;
    pRedir->bAlpha = 255;
    pRedir->cBlur = 0;
    pRedir->cCorner = 0;
    pRedir->fCorners = 0;
    pRedir->cShadowCorner = 0;
    pRedir->crOutline = 0;
    pRedir->ulKey = 0;
    pRedir->cRgnRects = 0;
    pRedir->prclRgn = NULL;

    if (bDesktop)
    {
        fl |= DWMSF_DESKTOP;
    }
    else
    {
        if ((pwnd->ExStyle & WS_EX_LAYERED) &&
            IntGetLayeredAttributes(pwnd, &crKey, &bAlpha, &dwLayer))
        {
            if (dwLayer & LWA_PIXELALPHA)
                fl |= DWMSF_PIXELALPHA;

            if ((dwLayer & LWA_ALPHA) && bAlpha != 255)
            {
                fl |= DWMSF_ALPHA;
                pRedir->bAlpha = bAlpha;
            }

            if (dwLayer & LWA_COLORKEY)
            {
                fl |= DWMSF_COLORKEY;
                pRedir->ulKey = PALETTE_ulGetNearestIndex(gDwm.ppdev->ppalSurf, crKey);
            }
        }

        else
        {
            //# Glass: the key colour is the tint, see dwm.h
            ULONG_PTR ulGlass = (ULONG_PTR)UserGetProp(pwnd, DWM_GLASS_PROP, FALSE);

            if (ulGlass)
            {
                ULONG ulRadius = DWM_GLASS_GET_RADIUS(ulGlass);

                fl |= DWMSF_BLUR;
                pRedir->ulKey = PALETTE_ulGetNearestIndex(gDwm.ppdev->ppalSurf,
                                                          (COLORREF)(ulGlass & 0x00FFFFFF));
                pRedir->bAlpha = (BYTE)((ulGlass >> 24) & 0xFF);
                pRedir->cBlur = (BYTE)min(ulRadius ? ulRadius : DWM_GLASS_RADIUS,
                                          DWM_GLASS_MAX_RADIUS);
            }
        }

        if (IntDwmFetchRegion(pwnd, cRgnOld, prclRgnOld, &pRedir->cRgnRects, &pRedir->prclRgn))
            fl |= DWMSF_REGION;

        //# Smooth corners, see dwm.h
        {
            ULONG_PTR ulCorner = (ULONG_PTR)UserGetProp(pwnd, DWM_CORNER_PROP, FALSE);
            LONG r = (LONG)(ulCorner & 0xFF);

            /* Shell frames are round unless they fill the screen */
            if (!ulCorner && IntUsesShellFrame(pwnd) && gShellFrame.cCorner &&
                !(pwnd->style & (WS_MAXIMIZE | WS_MINIMIZE)))
            {
                ulCorner = gShellFrame.cCorner | (0xF << 8);
                r = gShellFrame.cCorner;
            }

            r = min(r, DWM_CORNER_MAX);
            r = min(r, (pRedir->rcl.right - pRedir->rcl.left) / 2);
            r = min(r, (pRedir->rcl.bottom - pRedir->rcl.top) / 2);
            if (r > 1 && ((ulCorner >> 8) & 0xF))
            {
                fl |= DWMSF_ROUND;
                pRedir->cCorner = (BYTE)r;
                pRedir->fCorners = (BYTE)((ulCorner >> 8) & 0xF);

                //# The line along the arc: a window that asked for one gets
                //# that colour, a shell frame the outline of its frame style
                //# in its active or inactive state, see DWM_OUTLINE_PROP
                {
                    ULONG_PTR ulOutline = (ULONG_PTR)UserGetProp(pwnd, DWM_OUTLINE_PROP, FALSE);

                    if (ulOutline & DWM_OUTLINE_ENABLE)
                    {
                        fl |= DWMSF_OUTLINE;
                        pRedir->crOutline = (COLORREF)(ulOutline & 0x00FFFFFF);
                    }
                    else if (!ulOutline && IntUsesShellFrame(pwnd))
                    {
                        fl |= DWMSF_OUTLINE;
                        pRedir->crOutline = gShellFrame.crOutline[!!(pwnd->state & WNDS_ACTIVEFRAME)] & 0x00FFFFFF;
                    }
                }
            }
        }

        /* A shadow follows the rectangle: shaped and see-through windows and
         * those that fill the screen go without. Glass and round corners
         * keep it, the shadow follows the corners */
        {
            ULONG flShaped = fl & (DWMSF_BLENDED & ~(DWMSF_BLUR | DWMSF_ROUND));

            if (fl & DWMSF_ROUND)
                pRedir->cShadowCorner = pRedir->cCorner;

            if (!flShaped && IntDwmWantsShadow(pwnd) &&
                !DwmpContains(&pRedir->rcl, &gDwmc.rclScreen))
            {
                fl |= DWMSF_SHADOW;
            }
        }
    }

    pRedir->fl = fl;
    pRedir->rclBounds = pRedir->rcl;
    if (fl & DWMSF_SHADOW)
    {
        pRedir->rclBounds.left -= DWM_SHADOW_RADIUS;
        pRedir->rclBounds.top -= DWM_SHADOW_RADIUS;
        pRedir->rclBounds.right += DWM_SHADOW_RADIUS;
        pRedir->rclBounds.bottom += DWM_SHADOW_RADIUS + DWM_SHADOW_DROP;
    }

    bChanged = !bWasLinked ||
               !RtlEqualMemory(&rclOld, &pRedir->rcl, sizeof(RECTL)) ||
               flOld != fl || bAlphaOld != pRedir->bAlpha || ulKeyOld != pRedir->ulKey ||
               cShadowCornerOld != pRedir->cShadowCorner ||
               /* What is glass and how round it is change the pixels as well */
               cBlurOld != pRedir->cBlur || cCornerOld != pRedir->cCorner ||
               fCornersOld != pRedir->fCorners || crOutlineOld != pRedir->crOutline ||
               ((fl & DWMSF_FRAME) && !RtlEqualMemory(&rclSolidOld, &pRedir->rclSolid, sizeof(RECTL))) ||
               cRgnOld != pRedir->cRgnRects ||
               (cRgnOld && prclRgnOld != pRedir->prclRgn &&
                !RtlEqualMemory(prclRgnOld, pRedir->prclRgn, cRgnOld * sizeof(RECTL)));

    /* The old copy goes unless the fetch kept it */
    if (prclRgnOld && prclRgnOld != pRedir->prclRgn)
        ExFreePoolWithTag(prclRgnOld, GDITAG_DWM);

    if (bChanged)
    {
        if (bWasLinked)
            DwmpDamage(&rclBoundsOld);
        DwmpDamage(&pRedir->rclBounds);
    }
}

static
VOID
IntDwmInvalidateAll(
    _In_ PWND pwndDesk)
{
    PREGION prgn = IntSysCreateRectpRgnIndirect(&pwndDesk->rcWindow);

    if (prgn)
    {
        IntInvalidateWindows(pwndDesk,
                             prgn,
                             RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
        REGION_Delete(prgn);
    }
}

VOID
FASTCALL
IntDwmSync(VOID)
{
    PPDEVOBJ ppdev;
    PDESKTOP pdesk = gpdeskInputDesktop;
    PWND pwndDesk, pwnd;
    LIST_ENTRY leNew;
    PLIST_ENTRY ple;
    PDWM_REDIR pRedir;
    ULONG ulRank, ulMaxRank;
    BOOLEAN bRepaint;

    gbDwmTreeDirty = FALSE;

    pwndDesk = (pdesk && pdesk->pDeskInfo) ? pdesk->pDeskInfo->spwnd : NULL;

    if (gDwm.bRebind)
    {
        /* Composition went on or off: every DC changes its target */
        gDwm.bRebind = FALSE;
        DceRebindAll();
    }

    ppdev = gDwm.ppdev;
    if (ppdev)
    {
        EngAcquireSemaphore(ppdev->hsemDevLock);
        DwmLock();

        /* Number the sprites in the order they are shown now */
        ulRank = 0;
        for (ple = gDwmc.leSprites.Flink; ple != &gDwmc.leSprites; ple = ple->Flink)
        {
            pRedir = CONTAINING_RECORD(ple, DWM_REDIR, leZ);
            pRedir->ulRank = ++ulRank;
        }

        InitializeListHead(&leNew);
        ulMaxRank = 0;

        if (pwndDesk && (pwndDesk->style & WS_VISIBLE))
        {
            /* The top level windows top to bottom, then the desktop itself */
            pwnd = pwndDesk->spwndChild;
            for (;;)
            {
                BOOLEAN bDesktop = (pwnd == NULL);
                PWND pwndCur = bDesktop ? pwndDesk : pwnd;

                if (!bDesktop)
                    pwnd = pwnd->spwndNext;

                if (bDesktop || (pwndCur->style & WS_VISIBLE))
                {
                    pRedir = IntDwmEnsure(pwndCur);
                    if (pRedir && pRedir->psurf)
                    {
                        IntDwmUpdateSprite(pRedir, pwndCur, bDesktop);

                        if (pRedir->bLinked)
                        {
                            /* Something that was below it is above it now:
                             * only where the two meet looks different */
                            if (pRedir->ulRank < ulMaxRank)
                            {
                                PLIST_ENTRY pleUp;
                                RECTL rclMeet;

                                for (pleUp = leNew.Flink; pleUp != &leNew; pleUp = pleUp->Flink)
                                {
                                    PDWM_REDIR pUp = CONTAINING_RECORD(pleUp, DWM_REDIR, leZ);

                                    if (pUp->ulRank > pRedir->ulRank &&
                                        DwmpIntersect(&rclMeet, &pUp->rclBounds, &pRedir->rclBounds))
                                    {
                                        DwmpDamage(&rclMeet);
                                    }
                                }
                            }
                            else
                            {
                                ulMaxRank = pRedir->ulRank;
                            }

                            RemoveEntryList(&pRedir->leZ);
                        }
                        else
                        {
                            /* New in the list: all of it is damaged already */
                            pRedir->ulRank = 0;
                        }

                        InsertTailList(&leNew, &pRedir->leZ);
                        pRedir->bLinked = TRUE;
                    }
                }

                if (bDesktop)
                    break;
            }
        }

        /* What is left in the old list is no longer shown */
        while (!IsListEmpty(&gDwmc.leSprites))
        {
            pRedir = CONTAINING_RECORD(RemoveHeadList(&gDwmc.leSprites), DWM_REDIR, leZ);
            DwmpDamage(&pRedir->rclBounds);
            pRedir->bLinked = FALSE;
            pRedir->fl &= ~DWMSF_VISIBLE;
            InitializeListHead(&pRedir->leZ);
        }

        /* Move the new order in place */
        if (!IsListEmpty(&leNew))
        {
            gDwmc.leSprites = leNew;
            gDwmc.leSprites.Flink->Blink = &gDwmc.leSprites;
            gDwmc.leSprites.Blink->Flink = &gDwmc.leSprites;
        }

        gDwm.Stats.ullSyncs++;

        DwmUnlock();
        EngReleaseSemaphore(ppdev->hsemDevLock);
    }

    bRepaint = gDwm.bRepaint;
    gDwm.bRepaint = FALSE;
    if (bRepaint && pwndDesk)
    {
        /* Windows that just changed their target have to draw themselves there */
        IntDwmInvalidateAll(pwndDesk);
    }
}
/* PRESENT FROM DXGKRNL *******************************************************/

NTSTATUS
NTAPI
DwmPresentBlt(
    _In_ const RXGK_PRESENT_BLT *Blt)
{
    NTSTATUS Status = STATUS_SUCCESS;
    PSURFACE psurf;
    HBITMAP hbm = NULL, hbmOld = NULL;
    HDC hdc = NULL, hdcMem = NULL;
    PWND pwnd;
    LONG cxSrc = Blt->SrcRect.right - Blt->SrcRect.left;
    LONG cySrc = Blt->SrcRect.bottom - Blt->SrcRect.top;
    LONG cxDst = Blt->DstRect.right - Blt->DstRect.left;
    LONG cyDst = Blt->DstRect.bottom - Blt->DstRect.top;
    ULONG i;

    if (!Blt->Bits || cxSrc <= 0 || cySrc <= 0 || cxDst <= 0 || cyDst <= 0)
        return STATUS_INVALID_PARAMETER;

    UserEnterExclusive();

    pwnd = Blt->hWindow ? UserGetWindowObject(Blt->hWindow) : NULL;
    if (!pwnd)
    {
        /* Presents go to a window: the screen as a whole is the compositor's */
        Status = STATUS_INVALID_PARAMETER;
        goto Exit;
    }

    hdc = UserGetDCEx(pwnd, NULL, DCX_USESTYLE | DCX_CACHE);
    if (!hdc)
    {
        Status = STATUS_UNSUCCESSFUL;
        goto Exit;
    }

    /* The allocation as a bitmap GDI can read */
    psurf = SURFACE_AllocSurface(STYPE_BITMAP,
                                 Blt->Width,
                                 Blt->Height,
                                 BMF_32BPP,
                                 BMF_TOPDOWN | BMF_NOZEROINIT,
                                 Blt->Pitch,
                                 0,
                                 Blt->Bits);
    if (!psurf)
    {
        Status = STATUS_NO_MEMORY;
        goto Exit;
    }

    psurf->flags |= (DDB_SURFACE | API_BITMAP);
    hbm = (HBITMAP)psurf->SurfObj.hsurf;
    SURFACE_UnlockSurface(psurf);

    hdcMem = NtGdiCreateCompatibleDC(hdc);
    if (!hdcMem)
    {
        Status = STATUS_NO_MEMORY;
        goto Exit;
    }

    hbmOld = NtGdiSelectBitmap(hdcMem, hbm);

    if (Blt->SubRectCount == 0)
    {
        if (cxSrc == cxDst && cySrc == cyDst)
        {
            NtGdiBitBlt(hdc, Blt->DstRect.left, Blt->DstRect.top, cxDst, cyDst,
                        hdcMem, Blt->SrcRect.left, Blt->SrcRect.top, SRCCOPY, 0, 0);
        }
        else
        {
            GreSetStretchBltMode(hdc, COLORONCOLOR);
            NtGdiStretchBlt(hdc, Blt->DstRect.left, Blt->DstRect.top, cxDst, cyDst,
                            hdcMem, Blt->SrcRect.left, Blt->SrcRect.top, cxSrc, cySrc,
                            SRCCOPY, 0);
        }
    }
    else
    {
        /* Dirty rectangles of the source go where they are in the target */
        for (i = 0; i < Blt->SubRectCount; i++)
        {
            RECT rc = Blt->SubRects[i];

            rc.left = max(rc.left, Blt->SrcRect.left);
            rc.top = max(rc.top, Blt->SrcRect.top);
            rc.right = min(rc.right, Blt->SrcRect.right);
            rc.bottom = min(rc.bottom, Blt->SrcRect.bottom);
            if (rc.left >= rc.right || rc.top >= rc.bottom)
                continue;

            NtGdiBitBlt(hdc,
                        Blt->DstRect.left + (rc.left - Blt->SrcRect.left),
                        Blt->DstRect.top + (rc.top - Blt->SrcRect.top),
                        rc.right - rc.left,
                        rc.bottom - rc.top,
                        hdcMem, rc.left, rc.top, SRCCOPY, 0, 0);
        }
    }

Exit:
    if (hdcMem)
    {
        if (hbmOld)
            NtGdiSelectBitmap(hdcMem, hbmOld);
        IntGdiDeleteDC(hdcMem, FALSE);
    }
    if (hbm)
        GreDeleteObject(hbm);
    if (hdc)
        UserReleaseDC(pwnd, hdc, FALSE);

    UserLeave();
    return Status;
}

/* DWM.EXE ********************************************************************/

/*
 * The compositor of user mode (see ntdwm.h). Everything here runs under the
 * composition lock; the commit also under the device lock, which DwmCompose
 * holds, and so does the present.
 */

#include <ntdwm.h>

typedef struct _DWMU_SNAP
{
    PDWM_REDIR pRedir;          /* referenced until the frame is taken */
    DWMK_SPRITE Sprite;
} DWMU_SNAP, *PDWMU_SNAP;

#define DWMU_MAX_UNMAP      128
#define DWMU_MAX_RGN        4096

static struct
{
    BOOLEAN bActive;
    BOOLEAN bReady;             /* committed, not taken yet */
    BOOLEAN bBusy;              /* taken, not presented yet */
    PEPROCESS Process;
    PKEVENT pkeWake;
    PVOID pvBackSection;
    PVOID pvBack;               /* system space view */
    LONG lBackDelta;
    ULONGLONG ullSince;         /* interrupt time the frame was committed or taken */
    ULONGLONG ullSeq;
    PRESENT_DAMAGE dmg;
    ULONG cSnap;
    PDWMU_SNAP aSnap;
    ULONG cRgn;
    PRECTL prclRgn;
    ULONG cUnmap;
    PVOID apvUnmap[DWMU_MAX_UNMAP];
    ULONG ulSession;            /* counts the dwm.exe that came */
} gDwmUser;

static
VOID
DwmpQueueUnmap(
    _Inout_ PDWM_REDIR pRedir)
{
    /* A view of an earlier dwm.exe is not in this one: forget it */
    if (pRedir->pvDwmView && pRedir->ulDwmSession == gDwmUser.ulSession &&
        gDwmUser.bActive && gDwmUser.cUnmap < DWMU_MAX_UNMAP)
        gDwmUser.apvUnmap[gDwmUser.cUnmap++] = pRedir->pvDwmView;
    pRedir->pvDwmView = NULL;
}

static
VOID
DwmpFreeMirror(
    _Inout_ PDWM_REDIR pRedir)
{
    DwmpQueueUnmap(pRedir);

    if (pRedir->pvMirror)
    {
        MmUnmapViewInSystemSpace(pRedir->pvMirror);
        pRedir->pvMirror = NULL;
    }
    if (pRedir->pvMirrorSection)
    {
        ObDereferenceObject(pRedir->pvMirrorSection);
        pRedir->pvMirrorSection = NULL;
    }
    pRedir->sizlMirror.cx = pRedir->sizlMirror.cy = 0;
}

static
NTSTATUS
DwmpCreateSection(
    _In_ SIZE_T cj,
    _Out_ PVOID *ppvSection,
    _Out_ PVOID *ppvView)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    LARGE_INTEGER liSize;
    HANDLE hSection;
    SIZE_T cjView = 0;
    NTSTATUS Status;

    *ppvSection = NULL;
    *ppvView = NULL;

    /* As dxgkrnl backs its allocations: a section of the paging file seen in
     * system space, and in dwm.exe through views of the same object */
    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    liSize.QuadPart = cj;
    Status = ZwCreateSection(&hSection, SECTION_ALL_ACCESS, &ObjectAttributes, &liSize,
                             PAGE_READWRITE, SEC_COMMIT, NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = ObReferenceObjectByHandle(hSection, SECTION_ALL_ACCESS, NULL, KernelMode,
                                       ppvSection, NULL);
    ZwClose(hSection);
    if (!NT_SUCCESS(Status))
    {
        *ppvSection = NULL;
        return Status;
    }

    Status = MmMapViewInSystemSpace(*ppvSection, ppvView, &cjView);
    if (!NT_SUCCESS(Status))
    {
        ObDereferenceObject(*ppvSection);
        *ppvSection = NULL;
        *ppvView = NULL;
    }
    return Status;
}
/* The mirror as big as the surface; a new one starts as a copy of all of it */
static
BOOLEAN
DwmpEnsureMirror(
    _Inout_ PDWM_REDIR pRedir)
{
    if (pRedir->pvMirror &&
        pRedir->sizlMirror.cx == pRedir->sizl.cx &&
        pRedir->sizlMirror.cy == pRedir->sizl.cy)
    {
        return TRUE;
    }

    DwmpFreeMirror(pRedir);

    if (!NT_SUCCESS(DwmpCreateSection((SIZE_T)pRedir->sizl.cx * pRedir->sizl.cy * 4,
                                      &pRedir->pvMirrorSection,
                                      &pRedir->pvMirror)))
    {
        ERR("DWM: no mirror for a %ldx%ld window\n", pRedir->sizl.cx, pRedir->sizl.cy);
        return FALSE;
    }

    pRedir->sizlMirror = pRedir->sizl;
    pRedir->ulMirrorGen++;
    DwmpCopyRows(pRedir->pvMirror, pRedir->sizl.cx * 4,
                 pRedir->Surf.pvScan0, pRedir->Surf.lDelta,
                 pRedir->sizl.cx, pRedir->sizl.cy);
    return TRUE;
}

static
VOID
DwmpReleaseSnap(
    _Inout_ PDWMU_SNAP aSnap,
    _In_ ULONG cSnap)
{
    ULONG i;

    for (i = 0; i < cSnap; i++)
        DwmDereferenceRedir(aSnap[i].pRedir);
}

static
VOID
DwmpUserStop(
    _In_ PCSTR pszWhy)
{
    PLIST_ENTRY ple;

    if (!gDwmUser.bActive)
        return;

    ERR("DWM: dwm.exe is off, win32k composes again: %s\n", pszWhy);

    gDwmUser.bActive = FALSE;
    gDwmUser.bReady = FALSE;
    gDwmUser.bBusy = FALSE;

    DwmpReleaseSnap(gDwmUser.aSnap, gDwmUser.cSnap);
    gDwmUser.cSnap = 0;
    gDwmUser.cRgn = 0;

    for (ple = gDwmc.leSprites.Flink; ple != &gDwmc.leSprites; ple = ple->Flink)
    {
        PDWM_REDIR pRedir = CONTAINING_RECORD(ple, DWM_REDIR, leZ);

        /* The views go with the process or stay, unused */
        pRedir->pvDwmView = NULL;
        DwmpFreeMirror(pRedir);
    }
    gDwmUser.cUnmap = 0;

    if (gDwmUser.pvBack)
        MmUnmapViewInSystemSpace(gDwmUser.pvBack);
    if (gDwmUser.pvBackSection)
        ObDereferenceObject(gDwmUser.pvBackSection);
    if (gDwmUser.pkeWake)
        ObDereferenceObject(gDwmUser.pkeWake);
    if (gDwmUser.Process)
        ObDereferenceObject(gDwmUser.Process);

    gDwmUser.pvBack = NULL;
    gDwmUser.pvBackSection = NULL;
    gDwmUser.pkeWake = NULL;
    gDwmUser.Process = NULL;

    /* Everything anew, by the compositor of win32k */
    if (gDwm.ppdev)
        DwmpDamage(&gDwmc.rclScreen);
}

static
BOOLEAN
DwmpUserWaiting(VOID)
{
    return gDwmUser.bActive && (gDwmUser.bReady || gDwmUser.bBusy);
}

/* One rectangle of the surface into the mirror, screen coordinates */
static
VOID
DwmpMirrorRect(
    _In_ PDWM_REDIR pRedir,
    _In_ const RECTL *prcl)
{
    LONG x = prcl->left - pRedir->rcl.left;
    LONG y = prcl->top - pRedir->rcl.top;

    DwmpCopyRows((PUCHAR)pRedir->pvMirror + y * pRedir->sizl.cx * 4 + x * 4,
                 pRedir->sizl.cx * 4,
                 (PUCHAR)pRedir->Surf.pvScan0 + y * pRedir->Surf.lDelta + x * 4,
                 pRedir->Surf.lDelta,
                 prcl->right - prcl->left,
                 prcl->bottom - prcl->top);
}

/* The damage of a window into its mirror. What a paint in progress holds
 * back is half drawn: the mirror keeps the last complete picture there */
static
VOID
DwmpMirrorDamage(
    _In_ PDWM_REDIR pRedir,
    _In_ const RECTL *prcl)
{
    RECTL rclHeld, rclIn, arcl[4];
    ULONG c = 0, i;

    rclHeld = pRedir->rclHeld;
    rclHeld.left += pRedir->rcl.left;
    rclHeld.right += pRedir->rcl.left;
    rclHeld.top += pRedir->rcl.top;
    rclHeld.bottom += pRedir->rcl.top;

    if (pRedir->cPaintHolds <= 0 || !DwmpIntersect(&rclIn, prcl, &rclHeld))
    {
        DwmpMirrorRect(pRedir, prcl);
        return;
    }

    if (rclIn.top > prcl->top)
    {
        arcl[c] = *prcl;
        arcl[c++].bottom = rclIn.top;
    }
    if (rclIn.bottom < prcl->bottom)
    {
        arcl[c] = *prcl;
        arcl[c++].top = rclIn.bottom;
    }
    if (rclIn.left > prcl->left)
    {
        arcl[c] = rclIn;
        arcl[c].left = prcl->left;
        arcl[c++].right = rclIn.left;
    }
    if (rclIn.right < prcl->right)
    {
        arcl[c] = rclIn;
        arcl[c].left = rclIn.right;
        arcl[c++].right = prcl->right;
    }

    for (i = 0; i < c; i++)
        DwmpMirrorRect(pRedir, &arcl[i]);
}
/* Present thread, device and composition lock held. TRUE while dwm.exe
 * composes, FALSE when win32k has to */
static
BOOLEAN
DwmpUserCommit(VOID)
{
    ULONGLONG ullNow = KeQueryInterruptTime();
    PLIST_ENTRY ple;
    PRESENT_DAMAGE dmg;
    ULONG i, cSnap = 0, cRgn = 0;

    if (!gDwmUser.bActive)
        return FALSE;

    if (PsGetProcessExitStatus(gDwmUser.Process) != STATUS_PENDING)
    {
        DwmpUserStop("dwm.exe exited");
        return FALSE;
    }

    if (gDwmUser.bReady || gDwmUser.bBusy)
    {
        if (ullNow - gDwmUser.ullSince > (ULONGLONG)DWMK_HUNG_MS * 10000)
        {
            DwmpUserStop("dwm.exe does not answer");
            return FALSE;
        }

        /* The damage waits for the next commit */
        return TRUE;
    }

    if (PresentDmg_bIsEmpty(&gDwm.dmg))
        return TRUE;

    dmg = gDwm.dmg;
    PresentDmg_vClear(&gDwm.dmg);

    /* The pixels of the windows that the damage touches, then the scene */
    for (ple = gDwmc.leSprites.Flink; ple != &gDwmc.leSprites; ple = ple->Flink)
    {
        PDWM_REDIR pRedir = CONTAINING_RECORD(ple, DWM_REDIR, leZ);
        BOOLEAN bNew;
        RECTL rclSurf;

        if (!(pRedir->fl & DWMSF_VISIBLE) || !pRedir->Surf.pvScan0)
            continue;

        bNew = !pRedir->pvMirror ||
               pRedir->sizlMirror.cx != pRedir->sizl.cx ||
               pRedir->sizlMirror.cy != pRedir->sizl.cy;
        if (!DwmpEnsureMirror(pRedir))
            continue;

        if (bNew)
            continue;

        rclSurf.left = pRedir->rcl.left;
        rclSurf.top = pRedir->rcl.top;
        rclSurf.right = pRedir->rcl.left + pRedir->sizl.cx;
        rclSurf.bottom = pRedir->rcl.top + pRedir->sizl.cy;

        for (i = 0; i < dmg.cRects; i++)
        {
            RECTL rcl;

            if (DwmpIntersect(&rcl, &dmg.arcl[i], &rclSurf))
                DwmpMirrorDamage(pRedir, &rcl);
        }
    }

    for (ple = gDwmc.leSprites.Flink;
         ple != &gDwmc.leSprites && cSnap < DWMK_MAX_SPRITES;
         ple = ple->Flink)
    {
        PDWM_REDIR pRedir = CONTAINING_RECORD(ple, DWM_REDIR, leZ);
        PDWMK_SPRITE ps = &gDwmUser.aSnap[cSnap].Sprite;

        if (!(pRedir->fl & DWMSF_VISIBLE))
            continue;

        RtlZeroMemory(ps, sizeof(*ps));
        ps->ulId = pRedir->ulId;
        ps->fl = pRedir->fl;
        ps->rcl = pRedir->rcl;
        ps->rclBounds = pRedir->rclBounds;
        ps->bAlpha = pRedir->bAlpha;
        ps->cBlur = pRedir->cBlur;
        ps->cCorner = pRedir->cCorner;
        ps->fCorners = pRedir->fCorners;
        ps->cShadowCorner = pRedir->cShadowCorner;
        ps->crOutline = pRedir->crOutline;
        ps->ulKey = pRedir->ulKey;
        ps->rclSolid = pRedir->rclSolid;
        ps->sizl = pRedir->pvMirror ? pRedir->sizlMirror : pRedir->sizl;
        ps->lDelta = ps->sizl.cx * 4;

        if ((pRedir->fl & DWMSF_REGION) && pRedir->cRgnRects &&
            cRgn + pRedir->cRgnRects <= DWMU_MAX_RGN)
        {
            ps->iRgn = cRgn;
            ps->cRgn = pRedir->cRgnRects;
            RtlCopyMemory(&gDwmUser.prclRgn[cRgn], pRedir->prclRgn,
                          pRedir->cRgnRects * sizeof(RECTL));
            cRgn += pRedir->cRgnRects;
        }
        else if (pRedir->fl & DWMSF_REGION)
        {
            /* No room: shown without its region rather than not at all */
            ps->fl &= ~DWMSF_REGION;
        }

        DwmReferenceRedir(pRedir);
        gDwmUser.aSnap[cSnap++].pRedir = pRedir;
    }

    gDwmUser.cSnap = cSnap;
    gDwmUser.cRgn = cRgn;
    gDwmUser.dmg = dmg;
    gDwmUser.ullSeq++;
    gDwmUser.bReady = TRUE;
    gDwmUser.ullSince = ullNow;
    KeSetEvent(gDwmUser.pkeWake, IO_NO_INCREMENT, FALSE);
    return TRUE;
}

static
BOOLEAN
DwmpIsDwmProcess(VOID)
{
    return gDwmUser.bActive && gDwmUser.Process == PsGetCurrentProcess();
}

NTSTATUS
NTAPI
NtUserDwmStartup(
    _Inout_ PDWMK_STARTUP pStartup)
{
    DWMK_STARTUP Startup;
    PKEVENT pkeWake = NULL;
    PVOID pvSection = NULL, pvBack = NULL, pvUser = NULL;
    SIZE_T cjView = 0;
    LARGE_INTEGER liOffset = {{0}};
    LONG cx, cy;
    NTSTATUS Status;

    if (!SeSinglePrivilegeCheck(SeExports->SeTcbPrivilege, UserMode))
        return STATUS_PRIVILEGE_NOT_HELD;

    _SEH2_TRY
    {
        ProbeForWrite(pStartup, sizeof(*pStartup), sizeof(ULONG));
        Startup = *pStartup;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    if (Startup.cjSize != sizeof(Startup) || Startup.Version != DWMK_VERSION)
        return STATUS_REVISION_MISMATCH;

    Status = ObReferenceObjectByHandle(Startup.hWake, EVENT_MODIFY_STATE, *ExEventObjectType,
                                       UserMode, (PVOID *)&pkeWake, NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    DwmLock();

    if (gDwmUser.bActive && PsGetProcessExitStatus(gDwmUser.Process) == STATUS_PENDING)
    {
        Status = STATUS_ALREADY_REGISTERED;
        goto Fail;
    }
    DwmpUserStop("a new dwm.exe");

    if (!gDwm.ppdev)
    {
        Status = STATUS_DEVICE_NOT_READY;
        goto Fail;
    }

    if (!gDwmUser.aSnap)
    {
        gDwmUser.aSnap = ExAllocatePoolWithTag(NonPagedPool, DWMK_MAX_SPRITES * sizeof(DWMU_SNAP), GDITAG_DWM);
        gDwmUser.prclRgn = ExAllocatePoolWithTag(NonPagedPool, DWMU_MAX_RGN * sizeof(RECTL), GDITAG_DWM);
        if (!gDwmUser.aSnap || !gDwmUser.prclRgn)
        {
            Status = STATUS_NO_MEMORY;
            goto Fail;
        }
    }

    cx = gDwmc.rclScreen.right;
    cy = gDwmc.rclScreen.bottom;
    Status = DwmpCreateSection((SIZE_T)cx * cy * 4, &pvSection, &pvBack);
    if (!NT_SUCCESS(Status))
        goto Fail;

    Status = MmMapViewOfSection(pvSection, PsGetCurrentProcess(), &pvUser, 0, 0, &liOffset,
                                &cjView, ViewUnmap, 0, PAGE_READWRITE);
    if (!NT_SUCCESS(Status))
        goto Fail;

    gDwmUser.pvBackSection = pvSection;
    gDwmUser.pvBack = pvBack;
    gDwmUser.lBackDelta = cx * 4;
    gDwmUser.pkeWake = pkeWake;
    gDwmUser.Process = PsGetCurrentProcess();
    ObReferenceObject(gDwmUser.Process);
    gDwmUser.cSnap = 0;
    gDwmUser.cUnmap = 0;
    gDwmUser.bReady = FALSE;
    gDwmUser.bBusy = FALSE;
    gDwmUser.ulSession++;
    gDwmUser.bActive = TRUE;

    /* The first frame is all of the screen */
    DwmpDamage(&gDwmc.rclScreen);
    DwmUnlock();

    Startup.cx = cx;
    Startup.cy = cy;
    Startup.pvBack = pvUser;
    Startup.lBackDelta = cx * 4;
    /* User threads do not keep the upper halves of the YMM registers here */
    Startup.Tier = min(gGreCpu.Tier, GRE_TIER_SSE41);

    _SEH2_TRY
    {
        *pStartup = Startup;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
    }
    _SEH2_END;

    ERR("DWM: dwm.exe composes now, %ldx%ld\n", cx, cy);
    return STATUS_SUCCESS;

Fail:
    DwmUnlock();
    if (pvBack)
        MmUnmapViewInSystemSpace(pvBack);
    if (pvSection)
        ObDereferenceObject(pvSection);
    ObDereferenceObject(pkeWake);
    return Status;
}

NTSTATUS
NTAPI
NtUserDwmGetFrame(
    _Out_writes_bytes_(cjBuffer) PVOID pvBuffer,
    _In_ ULONG cjBuffer,
    _Out_ PULONG pcjNeeded)
{
    PDWMU_SNAP aSnap;
    ULONG cSnap, cjNeeded, i;
    PDWMK_FRAME pFrame;
    NTSTATUS Status = STATUS_SUCCESS;

    DwmLock();

    if (!DwmpIsDwmProcess())
    {
        DwmUnlock();
        return STATUS_PORT_DISCONNECTED;
    }

    /* Views of mirrors that went away: this is the process they live in */
    for (i = 0; i < gDwmUser.cUnmap; i++)
        MmUnmapViewOfSection(PsGetCurrentProcess(), gDwmUser.apvUnmap[i]);
    gDwmUser.cUnmap = 0;

    if (!gDwmUser.bReady)
    {
        DwmUnlock();
        return STATUS_NO_MORE_ENTRIES;
    }

    cjNeeded = sizeof(DWMK_FRAME) + gDwmUser.cSnap * sizeof(DWMK_SPRITE) +
               gDwmUser.cRgn * sizeof(RECTL);

    if (cjBuffer < cjNeeded)
    {
        DwmUnlock();
        _SEH2_TRY
        {
            ProbeForWrite(pcjNeeded, sizeof(ULONG), sizeof(ULONG));
            *pcjNeeded = cjNeeded;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
        }
        _SEH2_END;
        return STATUS_BUFFER_TOO_SMALL;
    }

    /* The mirrors into dwm.exe, read only */
    for (i = 0; i < gDwmUser.cSnap; i++)
    {
        PDWM_REDIR pRedir = gDwmUser.aSnap[i].pRedir;
        PDWMK_SPRITE ps = &gDwmUser.aSnap[i].Sprite;

        if (pRedir->pvMirrorSection &&
            (!pRedir->pvDwmView || pRedir->ulDwmViewGen != pRedir->ulMirrorGen ||
             pRedir->ulDwmSession != gDwmUser.ulSession))
        {
            PVOID pvView = NULL;
            SIZE_T cjView = 0;
            LARGE_INTEGER liOffset = {{0}};

            DwmpQueueUnmap(pRedir);
            if (NT_SUCCESS(MmMapViewOfSection(pRedir->pvMirrorSection, PsGetCurrentProcess(),
                                              &pvView, 0, 0, &liOffset, &cjView, ViewUnmap, 0,
                                              PAGE_READONLY)))
            {
                pRedir->pvDwmView = pvView;
                pRedir->ulDwmViewGen = pRedir->ulMirrorGen;
                pRedir->ulDwmSession = gDwmUser.ulSession;
            }
        }

        ps->pvBits = pRedir->pvMirrorSection ? pRedir->pvDwmView : NULL;
    }

    for (i = 0; i < gDwmUser.cUnmap; i++)
        MmUnmapViewOfSection(PsGetCurrentProcess(), gDwmUser.apvUnmap[i]);
    gDwmUser.cUnmap = 0;

    pFrame = ExAllocatePoolWithTag(PagedPool, cjNeeded, GDITAG_DWM);
    if (!pFrame)
    {
        DwmUnlock();
        return STATUS_NO_MEMORY;
    }

    RtlZeroMemory(pFrame, sizeof(*pFrame));
    pFrame->cjSize = cjNeeded;
    pFrame->cSprites = gDwmUser.cSnap;
    pFrame->cRgnRects = gDwmUser.cRgn;
    pFrame->ullSeq = gDwmUser.ullSeq;
    pFrame->cDamage = min(gDwmUser.dmg.cRects, DWMK_MAX_DAMAGE);
    RtlCopyMemory(pFrame->arclDamage, gDwmUser.dmg.arcl, pFrame->cDamage * sizeof(RECTL));
    for (i = 0; i < gDwmUser.cSnap; i++)
        DWMK_FRAME_SPRITES(pFrame)[i] = gDwmUser.aSnap[i].Sprite;
    RtlCopyMemory(DWMK_FRAME_RGN(pFrame), gDwmUser.prclRgn, gDwmUser.cRgn * sizeof(RECTL));

    /* The snapshot is dwm.exe's now: nothing is committed until it presents */
    aSnap = gDwmUser.aSnap;
    cSnap = gDwmUser.cSnap;
    gDwmUser.cSnap = 0;
    gDwmUser.bReady = FALSE;
    gDwmUser.bBusy = TRUE;
    gDwmUser.ullSince = KeQueryInterruptTime();
    DwmpReleaseSnap(aSnap, cSnap);

    DwmUnlock();

    _SEH2_TRY
    {
        ProbeForWrite(pvBuffer, cjNeeded, sizeof(ULONG));
        RtlCopyMemory(pvBuffer, pFrame, cjNeeded);
        ProbeForWrite(pcjNeeded, sizeof(ULONG), sizeof(ULONG));
        *pcjNeeded = cjNeeded;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    ExFreePoolWithTag(pFrame, GDITAG_DWM);
    return Status;
}

#define DWMU_MAX_PRESENT    64

NTSTATUS
NTAPI
NtUserDwmPresent(
    _In_reads_(cRects) const RECTL *prcl,
    _In_ ULONG cRects)
{
    RECTL arcl[DWMU_MAX_PRESENT];
    PPDEVOBJ ppdev;
    SURFOBJ *psoDst;
    ULONG i;

    if (cRects > DWMU_MAX_PRESENT)
        return STATUS_INVALID_PARAMETER;

    _SEH2_TRY
    {
        ProbeForRead(prcl, cRects * sizeof(RECTL), sizeof(ULONG));
        RtlCopyMemory(arcl, prcl, cRects * sizeof(RECTL));
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    ppdev = gDwm.ppdev;
    if (!ppdev || !DwmpIsDwmProcess())
        return STATUS_PORT_DISCONNECTED;

    EngAcquireSemaphore(ppdev->hsemDevLock);
    DwmLock();

    if (!DwmpIsDwmProcess() || !gDwmUser.bBusy || gDwm.ppdev != ppdev || !ppdev->pSurface)
    {
        DwmUnlock();
        EngReleaseSemaphore(ppdev->hsemDevLock);
        return STATUS_INVALID_DEVICE_STATE;
    }

    psoDst = &ppdev->pSurface->SurfObj;

    /* The whole frame into the screen surface under one lock: the present
     * thread puts it on the screen in one piece at the next vertical blank */
    for (i = 0; i < cRects; i++)
    {
        RECTL rcl;

        if (!DwmpIntersect(&rcl, &arcl[i], &gDwmc.rclScreen))
            continue;

        MouseSafetyOnDrawStart(ppdev, rcl.left, rcl.top, rcl.right, rcl.bottom);
        DwmpCopyRows((PUCHAR)psoDst->pvScan0 + rcl.top * psoDst->lDelta + rcl.left * 4,
                     psoDst->lDelta,
                     (PUCHAR)gDwmUser.pvBack + rcl.top * gDwmUser.lBackDelta + rcl.left * 4,
                     gDwmUser.lBackDelta,
                     rcl.right - rcl.left,
                     rcl.bottom - rcl.top);
        MouseSafetyOnDrawEnd(ppdev);
        Present_vMarkDirty(ppdev, &rcl);
    }

    gDwmUser.bBusy = FALSE;
    gDwm.Stats.ullFrames++;

    DwmUnlock();
    EngReleaseSemaphore(ppdev->hsemDevLock);

    /* Damage that came in meanwhile is committed at the next blank */
    Present_vKick(ppdev);
    DxgkIntNotifyCompose(0);
    return STATUS_SUCCESS;
}

/* EOF */
