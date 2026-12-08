/*
 * PROJECT:     NocturnalOS win32k
 * LICENSE:     GPL-2.0-or-later 
 * PURPOSE:     Shadow buffer, triple buffering, vsync pacing and layer composition
 * FILE:        win32ss/gdi/eng/present.c
 */

#define NDEBUG
#include <win32k.h>
#include <debug.h>

DBG_DEFAULT_CHANNEL(EngEvent);

//! TEST!!
//? Triple buffering is currently under development!! to be honest
//? my current implementation is pretty shitty and it runs quite slowly
//? So if you give a shit, just set it to "Direct" instead.
//
// Shadow is what the desktop composition (dwm.c) builds on: the compositor
// writes the composed frame into the one shadow buffer and this thread puts
// it on the display at the vertical blank. Triple and Direct still work, but
// windows are then not composited.
PRESENT_MODE gPresentMode = PresentModeShadow; //Shadow,Triple,Direct

FORCEINLINE
LONG
PresentpWidth(
    _In_ const RECTL *prcl)
{
    return prcl->right - prcl->left;
}

 
FORCEINLINE
LONG
PresentpHeight(
    _In_ const RECTL *prcl)
{
    return prcl->bottom - prcl->top;
}

 
FORCEINLINE
BOOLEAN
PresentpIsEmptyRect(
    _In_ const RECTL *prcl)
{
    return (prcl->right <= prcl->left) || (prcl->bottom <= prcl->top);
}

 
FORCEINLINE
ULONGLONG
PresentpArea(
    _In_ const RECTL *prcl)
{
    if (PresentpIsEmptyRect(prcl))
    {
        return 0;
    }

    return (ULONGLONG)PresentpWidth(prcl) * (ULONGLONG)PresentpHeight(prcl);
}

 
FORCEINLINE
BOOLEAN
PresentpContains(
    _In_ const RECTL *prclOuter,
    _In_ const RECTL *prclInner)
{
    return (prclOuter->left <= prclInner->left) &&
           (prclOuter->top <= prclInner->top) &&
           (prclOuter->right >= prclInner->right) &&
           (prclOuter->bottom >= prclInner->bottom);
}

 
FORCEINLINE
BOOLEAN
PresentpIntersect(
    _Out_ PRECTL prclOut,
    _In_ const RECTL *prcl1,
    _In_ const RECTL *prcl2)
{
    prclOut->left = max(prcl1->left, prcl2->left);
    prclOut->top = max(prcl1->top, prcl2->top);
    prclOut->right = min(prcl1->right, prcl2->right);
    prclOut->bottom = min(prcl1->bottom, prcl2->bottom);

    return !PresentpIsEmptyRect(prclOut);
}

 
FORCEINLINE
VOID
PresentpUnionRect(
    _Out_ PRECTL prclOut,
    _In_ const RECTL *prcl1,
    _In_ const RECTL *prcl2)
{
    prclOut->left = min(prcl1->left, prcl2->left);
    prclOut->top = min(prcl1->top, prcl2->top);
    prclOut->right = max(prcl1->right, prcl2->right);
    prclOut->bottom = max(prcl1->bottom, prcl2->bottom);
}

VOID
NTAPI
PresentDmg_vClear(
    _Out_ PPRESENT_DAMAGE pdmg)
{
    pdmg->cRects = 0;
}

BOOLEAN
NTAPI
PresentDmg_bIsEmpty(
    _In_ const PRESENT_DAMAGE *pdmg)
{
    return pdmg->cRects == 0;
}

 
VOID
PresentDmgpRemoveAt(
    _Inout_ PPRESENT_DAMAGE pdmg,
    _In_ ULONG i)
{
    pdmg->cRects--;
    if (i != pdmg->cRects)
    {
        pdmg->arcl[i] = pdmg->arcl[pdmg->cRects];
    }
}

 
VOID
PresentDmgpMergeCheapestPair(
    _Inout_ PPRESENT_DAMAGE pdmg)
{
    ULONG i, j, iBest = 0, jBest = 1;
    ULONGLONG ullBest = (ULONGLONG)-1;
    RECTL rclUnion;

    for (i = 0; i < pdmg->cRects; i++)
    {
        for (j = i + 1; j < pdmg->cRects; j++)
        {
            ULONGLONG ullUnion, ullSum, ullGrowth;

            PresentpUnionRect(&rclUnion, &pdmg->arcl[i], &pdmg->arcl[j]);
            ullUnion = PresentpArea(&rclUnion);
            ullSum = PresentpArea(&pdmg->arcl[i]) + PresentpArea(&pdmg->arcl[j]);
            ullGrowth = (ullUnion > ullSum) ? (ullUnion - ullSum) : 0;

            if (ullGrowth < ullBest)
            {
                ullBest = ullGrowth;
                iBest = i;
                jBest = j;
            }
        }
    }

    PresentpUnionRect(&rclUnion, &pdmg->arcl[iBest], &pdmg->arcl[jBest]);
    pdmg->arcl[iBest] = rclUnion;
    PresentDmgpRemoveAt(pdmg, jBest);
}

VOID
NTAPI
PresentDmg_vAdd(
    _Inout_ PPRESENT_DAMAGE pdmg,
    _In_ const RECTL *prcl,
    _In_ const RECTL *prclBounds)
{
    RECTL rclNew;
    ULONG i;

    if (!PresentpIntersect(&rclNew, prcl, prclBounds))
    {
        return;
    }

    for (i = 0; i < pdmg->cRects; i++)
    {
        if (PresentpContains(&pdmg->arcl[i], &rclNew))
        {
            return;
        }
    }

    i = 0;
    while (i < pdmg->cRects)
    {
        if (PresentpContains(&rclNew, &pdmg->arcl[i]))
        {
            PresentDmgpRemoveAt(pdmg, i);
        }
        else
        {
            i++;
        }
    }

    if (pdmg->cRects == PRESENT_MAX_DAMAGE)
    {
        PresentDmgpMergeCheapestPair(pdmg);
    }

    pdmg->arcl[pdmg->cRects++] = rclNew;
}

VOID
NTAPI
PresentDmg_vUnion(
    _Inout_ PPRESENT_DAMAGE pdmgDst,
    _In_ const PRESENT_DAMAGE *pdmgSrc,
    _In_ const RECTL *prclBounds)
{
    ULONG i;

    for (i = 0; i < pdmgSrc->cRects; i++)
    {
        PresentDmg_vAdd(pdmgDst, &pdmgSrc->arcl[i], prclBounds);
    }
}

 
FORCEINLINE
VOID
PresentpSurfaceBounds(
    _In_ PPRESENT_CONTEXT ppc,
    _Out_ PRECTL prcl)
{
    prcl->left = 0;
    prcl->top = 0;
    prcl->right = ppc->sizl.cx;
    prcl->bottom = ppc->sizl.cy;
}

 
BOOLEAN
PresentpTryLockDevice(
    _In_ PPDEVOBJ ppdev)
{
    KeEnterCriticalRegion();
    if (!ExAcquireResourceExclusiveLite((PERESOURCE)ppdev->hsemDevLock, FALSE))
    {
        KeLeaveCriticalRegion();
        return FALSE;
    }

    return TRUE;
}

 
VOID
PresentpUnlockDevice(
    _In_ PPDEVOBJ ppdev)
{
    ExReleaseResourceAndLeaveCriticalRegion((PERESOURCE)ppdev->hsemDevLock);
}

 
BOOL
PresentpCopyRect(
    _In_ PSURFACE psurfDst,
    _In_ PSURFACE psurfSrc,
    _In_ const RECTL *prcl)
{
    RECTL rclDst = *prcl;
    POINTL ptlSrc;

    ptlSrc.x = prcl->left;
    ptlSrc.y = prcl->top;

    return IntEngBitBlt(&psurfDst->SurfObj,
                        &psurfSrc->SurfObj,
                        NULL,
                        NULL,
                        NULL,
                        &rclDst,
                        &ptlSrc,
                        NULL,
                        NULL,
                        NULL,
                        ROP4_FROM_INDEX(R3_OPINDEX_SRCCOPY));
}

 
PSURFACE
PresentpCreateBitmap(
    _In_ PPDEVOBJ ppdev,
    _In_ SIZEL sizl,
    _In_ ULONG iFormat,
    _Out_ HSURF *phsurf)
{
    HBITMAP hbmp;
    PSURFACE psurf;
    PPALETTE ppal;

    /* Screen sized buffers come from a section: in the paged pool two of
     * them at 1920x1080 (16 MB) leave nothing for the rest of the system */
    hbmp = EngCreateBitmap(sizl, 0, iFormat, BMF_TOPDOWN | BMF_NOZEROINIT | BMF_KMSECTION, NULL);
    if (!hbmp)
    {
        hbmp = EngCreateBitmap(sizl, 0, iFormat, BMF_TOPDOWN | BMF_NOZEROINIT, NULL);
    }
    if (!hbmp)
    {
        return NULL;
    }

    psurf = SURFACE_ShareLockSurface(hbmp);
    if (!psurf)
    {
        EngDeleteSurface((HSURF)hbmp);
        return NULL;
    }

    psurf->SurfObj.hdev = (HDEV)ppdev;
    psurf->SurfObj.dhpdev = ppdev->dhpdev;
    psurf->flags &= ~HOOK_FLAGS;

    ppal = PALETTE_ShareLockPalette(ppdev->devinfo.hpalDefault);
    SURFACE_vSetPalette(psurf, ppal);
    PALETTE_ShareUnlockPalette(ppal);

    *phsurf = (HSURF)hbmp;
    return psurf;
}

 
VOID
PresentpDeleteBitmap(
    _Inout_ PSURFACE *ppsurf,
    _Inout_ HSURF *phsurf)
{
    if (*ppsurf)
    {
        SURFACE_ShareUnlockSurface(*ppsurf);
        *ppsurf = NULL;
    }

    if (*phsurf)
    {
        EngDeleteSurface(*phsurf);
        *phsurf = NULL;
    }
}

 
ULONG
PresentpQueryRefreshRate(
    _In_ PPDEVOBJ ppdev)
{
    ULONG ulHz = ppdev->gdiinfo.ulVRefresh;

    if (ulHz <= 1 && ppdev->pdmwDev)
    {
        ulHz = ppdev->pdmwDev->dmDisplayFrequency;
    }

    if (ulHz <= 1)
    {
        ulHz = PRESENT_DEFAULT_HZ;
    }

    return min(max(ulHz, PRESENT_MIN_HZ), PRESENT_MAX_HZ);
}

 
ULONG
PresentpPickFreeBuffer(
    _In_ PPRESENT_CONTEXT ppc,
    _In_ ULONG iLatestNew,
    _In_ ULONG iBusy)
{
    ULONG i;

    for (i = 0; i < ppc->cBuffers; i++)
    {
        if (i != iLatestNew && i != iBusy)
        {
            return i;
        }
    }

    return PRESENT_NO_BUFFER;
}

 
BOOLEAN
PresentpCommit(
    _In_ PPRESENT_CONTEXT ppc)
{
    KIRQL OldIrql;
    RECTL rclBounds;
    PRESENT_DAMAGE dmgSync;
    ULONG iOld, iNew, iBusy, i;

    PresentpSurfaceBounds(ppc, &rclBounds);

    KeAcquireSpinLock(&ppc->slState, &OldIrql);

    if (PresentDmg_bIsEmpty(&ppc->dmgPending))
    {
        KeReleaseSpinLock(&ppc->slState, OldIrql);
        return FALSE;
    }

    iOld = ppc->iDraw;
    iBusy = ppc->iBusy;

    if (ppc->Mode == PresentModeShadow)
    {
        PresentDmg_vUnion(&ppc->dmgPresent, &ppc->dmgPending, &rclBounds);
        PresentDmg_vClear(&ppc->dmgPending);
        ppc->iLatest = iOld;
        ppc->Stats.ullCommits++;
        KeReleaseSpinLock(&ppc->slState, OldIrql);
        return TRUE;
    }

    iNew = PresentpPickFreeBuffer(ppc, iOld, iBusy);
    if (iNew == PRESENT_NO_BUFFER)
    {
        KeReleaseSpinLock(&ppc->slState, OldIrql);
        return FALSE;
    }

    PresentDmg_vUnion(&ppc->dmgPresent, &ppc->dmgPending, &rclBounds);
    PresentDmg_vClear(&ppc->dmgPending);
    ppc->iLatest = iOld;

    dmgSync = ppc->aBuf[iNew].dmgStale;
    PresentDmg_vClear(&ppc->aBuf[iNew].dmgStale);
    ppc->iDraw = iNew;
    ppc->Stats.ullCommits++;

    KeReleaseSpinLock(&ppc->slState, OldIrql);

    for (i = 0; i < dmgSync.cRects; i++)
    {
        PresentpCopyRect(ppc->aBuf[iNew].psurf, ppc->aBuf[iOld].psurf, &dmgSync.arcl[i]);
    }

    ppc->ppdev->pSurface = ppc->aBuf[iNew].psurf;

    return TRUE;
}

 
VOID
PresentpComposeLayers(
    _In_ PPRESENT_CONTEXT ppc,
    _In_ const RECTL *prcl)
{
    PLIST_ENTRY ple;

    for (ple = ppc->leLayers.Flink; ple != &ppc->leLayers; ple = ple->Flink)
    {
        PPRESENT_LAYER pl = CONTAINING_RECORD(ple, PRESENT_LAYER, leLink);
        RECTL rclOverlap, rclSrc;
        EXLATEOBJ exlo;
        XLATEOBJ *pxlo = NULL;
        BOOLEAN bXlate = FALSE;

        if (!(pl->fl & PLF_VISIBLE))
        {
            continue;
        }

        if (!PresentpIntersect(&rclOverlap, prcl, &pl->rclDst))
        {
            continue;
        }

        rclSrc.left = pl->ptlSrc.x + (rclOverlap.left - pl->rclDst.left);
        rclSrc.top = pl->ptlSrc.y + (rclOverlap.top - pl->rclDst.top);
        rclSrc.right = rclSrc.left + PresentpWidth(&rclOverlap);
        rclSrc.bottom = rclSrc.top + PresentpHeight(&rclOverlap);

        if (pl->psurf->SurfObj.iBitmapFormat != ppc->iFormat)
        {
            EXLATEOBJ_vInitialize(&exlo, &gpalRGB, ppc->ppdev->ppalSurf, 0, 0, 0);
            pxlo = &exlo.xlo;
            bXlate = TRUE;
        }

        if (pl->fl & PLF_ALPHA)
        {
            IntEngAlphaBlend(&ppc->psurfScratch->SurfObj,
                             &pl->psurf->SurfObj,
                             NULL,
                             pxlo,
                             &rclOverlap,
                             &rclSrc,
                             &pl->blend);
        }
        else if (pl->fl & PLF_COLORKEY)
        {
            IntEngTransparentBlt(&ppc->psurfScratch->SurfObj,
                                 &pl->psurf->SurfObj,
                                 NULL,
                                 pxlo,
                                 &rclOverlap,
                                 &rclSrc,
                                 pl->ulColorKey,
                                 0);
        }
        else
        {
            POINTL ptlSrc;

            ptlSrc.x = rclSrc.left;
            ptlSrc.y = rclSrc.top;
            IntEngBitBlt(&ppc->psurfScratch->SurfObj,
                         &pl->psurf->SurfObj,
                         NULL,
                         NULL,
                         pxlo,
                         &rclOverlap,
                         &ptlSrc,
                         NULL,
                         NULL,
                         NULL,
                         ROP4_FROM_INDEX(R3_OPINDEX_SRCCOPY));
        }

        if (bXlate)
        {
            EXLATEOBJ_vCleanup(&exlo);
        }
    }
}

 
BOOLEAN
PresentpRectHasLayer(
    _In_ PPRESENT_CONTEXT ppc,
    _In_ const RECTL *prcl)
{
    PLIST_ENTRY ple;
    RECTL rclTmp;

    for (ple = ppc->leLayers.Flink; ple != &ppc->leLayers; ple = ple->Flink)
    {
        PPRESENT_LAYER pl = CONTAINING_RECORD(ple, PRESENT_LAYER, leLink);

        if ((pl->fl & PLF_VISIBLE) && PresentpIntersect(&rclTmp, prcl, &pl->rclDst))
        {
            return TRUE;
        }
    }

    return FALSE;
}

 
VOID
PresentpPresentRect(
    _In_ PPRESENT_CONTEXT ppc,
    _In_ PSURFACE psurfSrc,
    _In_ const RECTL *prcl)
{
    if (PresentpRectHasLayer(ppc, prcl))
    {
        PresentpCopyRect(ppc->psurfScratch, psurfSrc, prcl);
        PresentpComposeLayers(ppc, prcl);
        PresentpCopyRect(ppc->psurfFront, ppc->psurfScratch, prcl);
    }
    else
    {
        PresentpCopyRect(ppc->psurfFront, psurfSrc, prcl);
    }

    ppc->Stats.ullRectsCopied++;
    ppc->Stats.ullPixelsCopied += PresentpArea(prcl);
}

 
BOOLEAN
PresentpTakeSnapshot(
    _In_ PPRESENT_CONTEXT ppc,
    _In_ BOOLEAN bFlushAll,
    _Out_ PPRESENT_DAMAGE pdmg,
    _Out_ PULONG piSrc)
{
    RECTL rclBounds;
    KIRQL OldIrql;

    PresentpSurfaceBounds(ppc, &rclBounds);

    KeAcquireSpinLock(&ppc->slState, &OldIrql);

    if (bFlushAll)
    {
        PresentDmg_vAdd(&ppc->dmgPresent, &rclBounds, &rclBounds);
    }

    if (PresentDmg_bIsEmpty(&ppc->dmgPresent))
    {
        KeReleaseSpinLock(&ppc->slState, OldIrql);
        return FALSE;
    }

    *pdmg = ppc->dmgPresent;
    PresentDmg_vClear(&ppc->dmgPresent);
    *piSrc = ppc->iLatest;
    ppc->iBusy = *piSrc;
    ppc->Stats.ullPresents++;

    KeReleaseSpinLock(&ppc->slState, OldIrql);
    return TRUE;
}

/* GPU COPY ENGINE ************************************************************/

#define PRESENT_ACCEL_RETRY_TICKS   120     /* about 2 s between bind attempts */
#define PRESENT_ACCEL_MAX_ERRORS    8       /* failed presents in a row before giving up */

BOOLEAN
PresentpAccelUsable(
    _In_ PPRESENT_CONTEXT ppc)
{
    PSURFACE psurfShadow = ppc->aBuf[0].psurf;

    return (ppc->Mode == PresentModeShadow) &&
           (ppc->cBuffers == 1) &&
           (ppc->iFormat == BMF_32BPP) &&
           (psurfShadow->SurfObj.iBitmapFormat == BMF_32BPP) &&
           (ppc->psurfFront->SurfObj.lDelta > 0) &&
           (psurfShadow->SurfObj.lDelta > 0) &&
           (ppc->psurfFront->SurfObj.pvScan0 != NULL) &&
           (psurfShadow->SurfObj.pvScan0 != NULL);
}

/* Device lock held, PASSIVE_LEVEL: follows the accelerator dxgkrnl offers */
VOID
PresentpAccelUpdate(
    _In_ PPRESENT_CONTEXT ppc)
{
    PSURFACE psurfShadow = ppc->aBuf[0].psurf;
    ULONG ulGen;
    NTSTATUS Status;

    if (ppc->bAccelDrop)
    {
        DxgkIntAccelUnbindPrimary(ppc->ulAccelGen);
        ppc->ulAccelGen = 0;
        ppc->bAccelDrop = FALSE;
    }

    ulGen = DxgkIntAccelQuery();
    if (ulGen == ppc->ulAccelGen)
    {
        return;
    }

    /* The accelerator went or got replaced: that binding is stale */
    if (ppc->ulAccelGen)
    {
        DxgkIntAccelUnbindPrimary(ppc->ulAccelGen);
        ppc->ulAccelGen = 0;
        ERR("Present: the GPU copy engine is gone, the processor copies\n");
    }

    if (!ulGen || ulGen == ppc->ulAccelRefusedGen || !PresentpAccelUsable(ppc))
    {
        return;
    }

    if (ppc->cAccelRetryTicks)
    {
        ppc->cAccelRetryTicks--;
        return;
    }

    Status = DxgkIntAccelBindPrimary(ppc->sizl.cx,
                                     ppc->sizl.cy,
                                     ppc->psurfFront->SurfObj.pvScan0,
                                     ppc->psurfFront->SurfObj.lDelta,
                                     psurfShadow->SurfObj.pvScan0,
                                     psurfShadow->SurfObj.lDelta,
                                     &ppc->ulAccelGen);
    if (NT_SUCCESS(Status))
    {
        ppc->cAccelErrors = 0;
        INFO("Present: %ldx%ld frames go through the GPU copy engine (generation %lu)\n",
            ppc->sizl.cx, ppc->sizl.cy, ppc->ulAccelGen);
    }
    else if (Status == STATUS_DEVICE_NOT_READY ||
             Status == STATUS_DEVICE_BUSY ||
             Status == STATUS_DEVICE_REMOVED ||
             Status == STATUS_INSUFFICIENT_RESOURCES)
    {
        /* Not yet: the driver is still starting, or short of something */
        ppc->ulAccelGen = 0;
        ppc->cAccelRetryTicks = PRESENT_ACCEL_RETRY_TICKS;
    }
    else
    {
        ppc->ulAccelGen = 0;
        ppc->ulAccelRefusedGen = ulGen;
        ERR("Present: the GPU copy engine refused the primary (0x%lx), the processor copies\n", Status);
    }
}

/* Puts what it can on the engine, marks those done. Device lock and fmPresent held */
VOID
PresentpAccelCopy(
    _In_ PPRESENT_CONTEXT ppc,
    _In_ const PRESENT_DAMAGE *pdmg,
    _In_ ULONG iSrc,
    _Inout_updates_(PRESENT_MAX_DAMAGE) BOOLEAN *abDone)
{
    RECTL arcl[PRESENT_MAX_DAMAGE];
    ULONG aiRect[PRESENT_MAX_DAMAGE];
    ULONG cRects = 0, i;
    NTSTATUS Status;

    if (!ppc->ulAccelGen || ppc->bAccelDrop || iSrc != 0 || ppc->Mode != PresentModeShadow)
    {
        return;
    }

    for (i = 0; i < pdmg->cRects; i++)
    {
        /* Layers are blended by the processor, through the scratch buffer */
        if (PresentpRectHasLayer(ppc, &pdmg->arcl[i]))
        {
            continue;
        }

        arcl[cRects] = pdmg->arcl[i];
        aiRect[cRects] = i;
        cRects++;
    }

    if (!cRects)
    {
        return;
    }

    Status = DxgkIntAccelPresentBlt(ppc->ulAccelGen, cRects, arcl);
    if (!NT_SUCCESS(Status))
    {
        ppc->Stats.ullAccelFallbacks += cRects;

        if (Status == STATUS_DEVICE_REMOVED)
        {
            /* Unbound by dxgkrnl already; PresentpAccelUpdate binds anew */
            ppc->ulAccelGen = 0;
        }
        else if (++ppc->cAccelErrors >= PRESENT_ACCEL_MAX_ERRORS)
        {
            ERR("Present: the GPU copy engine failed %lu times in a row (0x%lx), the processor copies\n",
                ppc->cAccelErrors, Status);
            ppc->ulAccelRefusedGen = ppc->ulAccelGen;
            ppc->bAccelDrop = TRUE;
        }
        return;
    }

    ppc->cAccelErrors = 0;
    ppc->Stats.ullAccelPresents++;
    ppc->Stats.ullAccelRects += cRects;

    for (i = 0; i < cRects; i++)
    {
        abDone[aiRect[i]] = TRUE;
        ppc->Stats.ullRectsCopied++;
        ppc->Stats.ullPixelsCopied += PresentpArea(&arcl[i]);
    }
}

VOID
PresentpCopySnapshot(
    _In_ PPRESENT_CONTEXT ppc,
    _In_ const PRESENT_DAMAGE *pdmg,
    _In_ ULONG iSrc)
{
    BOOLEAN abDone[PRESENT_MAX_DAMAGE];
    ULONG i;

    RtlZeroMemory(abDone, sizeof(abDone));
    PresentpAccelCopy(ppc, pdmg, iSrc, abDone);

    for (i = 0; i < pdmg->cRects; i++)
    {
        if (!abDone[i])
        {
            PresentpPresentRect(ppc, ppc->aBuf[iSrc].psurf, &pdmg->arcl[i]);
        }
    }
}

 
VOID
PresentpEndSnapshot(
    _In_ PPRESENT_CONTEXT ppc)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&ppc->slState, &OldIrql);
    ppc->iBusy = PRESENT_NO_BUFFER;
    KeReleaseSpinLock(&ppc->slState, OldIrql);
}

 
VOID
PresentpCommitAndPresent(
    _In_ PPRESENT_CONTEXT ppc)
{
    PPDEVOBJ ppdev = ppc->ppdev;
    PRESENT_DAMAGE dmg;
    ULONG iSrc;
    BOOLEAN bShadow = (ppc->Mode == PresentModeShadow);

    /* Put the windows that changed together first: the result is damage of
     * the shadow buffer like any other drawing */
    DwmCompose(ppdev);

    ExAcquireFastMutex(&ppc->fmPresent);

    PresentpCommit(ppc);

    if (!PresentpTakeSnapshot(ppc, FALSE, &dmg, &iSrc))
    {
        ExReleaseFastMutex(&ppc->fmPresent);
        PresentpUnlockDevice(ppdev);
        return;
    }

    if (bShadow)
    {
        PresentpCopySnapshot(ppc, &dmg, iSrc);
        PresentpEndSnapshot(ppc);
        ExReleaseFastMutex(&ppc->fmPresent);
        PresentpUnlockDevice(ppdev);
        return;
    }

    PresentpUnlockDevice(ppdev);
    PresentpCopySnapshot(ppc, &dmg, iSrc);
    PresentpEndSnapshot(ppc);
    ExReleaseFastMutex(&ppc->fmPresent);
}

 
VOID
PresentpFinalFlush(
    _In_ PPRESENT_CONTEXT ppc)
{
    PRESENT_DAMAGE dmg;
    ULONG iSrc;

    PresentpCommit(ppc);

    if (PresentpTakeSnapshot(ppc, TRUE, &dmg, &iSrc))
    {
        PresentpCopySnapshot(ppc, &dmg, iSrc);
        PresentpEndSnapshot(ppc);
    }
}

/* Quiet frames in a row before the thread sleeps: a quarter of a second */
#define PRESENT_IDLE_DIVISOR    4

/* Sleeping, it still looks every so often, in case a kick went missing */
#define PRESENT_IDLE_POLL_100NS (250 * 10000)

/* Anything left to put on the screen, or a paint hold to time out */
static
BOOLEAN
PresentpHasWork(
    _In_ PPRESENT_CONTEXT ppc)
{
    KIRQL OldIrql;
    BOOLEAN bWork;

    KeAcquireSpinLock(&ppc->slState, &OldIrql);
    bWork = !PresentDmg_bIsEmpty(&ppc->dmgPending) || !PresentDmg_bIsEmpty(&ppc->dmgPresent);
    KeReleaseSpinLock(&ppc->slState, OldIrql);

    return bWork || !DwmIsIdle(ppc->ppdev);
}

/* Nothing changes on the screen: sleep until damage kicks evWork instead of
 * waking for every frame. FALSE when asked to stop */
static
BOOLEAN
PresentpIdle(
    _In_ PPRESENT_CONTEXT ppc)
{
    PVOID apObjects[2] = { &ppc->evWork, &ppc->evStop };
    LARGE_INTEGER liPoll;
    NTSTATUS Status;

    /* Idle first, then look: whoever adds damage after the look sees the flag
     * (Present_vMarkDirty and the compositor read it under their locks) */
    InterlockedExchange(&ppc->lIdle, 1);
    if (PresentpHasWork(ppc))
    {
        InterlockedExchange(&ppc->lIdle, 0);
        return TRUE;
    }

    liPoll.QuadPart = -(LONGLONG)PRESENT_IDLE_POLL_100NS;
    do
    {
        Status = KeWaitForMultipleObjects(2, apObjects, WaitAny, Executive, KernelMode,
                                          FALSE, &liPoll, NULL);
    } while (Status == STATUS_TIMEOUT && !PresentpHasWork(ppc));

    InterlockedExchange(&ppc->lIdle, 0);
    return Status != STATUS_WAIT_1;
}


VOID
NTAPI
PresentpThread(
    _In_ PVOID pvContext)
{
    PPRESENT_CONTEXT ppc = pvContext;
    PPDEVOBJ ppdev = ppc->ppdev;
    LARGE_INTEGER liWait;
    ULONGLONG ullPeriod, ullNext, ullNow, ullStart = 0, ullLastFallbacks = 0;
    BOOLEAN bFineClock = FALSE;
    ULONG cQuiet = 0, cQuietMax;
    NTSTATUS Status;

    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);

    /* Frames are paced off the interrupt time: a periodic timer rounds up to
     * whole clock ticks, and 16 ms on a 15.6 ms tick is a frame every 31 ms */
    ullPeriod = 10000000ULL / max(ppc->ulRefreshHz, 1);
    cQuietMax = max(ppc->ulRefreshHz / PRESENT_IDLE_DIVISOR, 8);
    if (!ppc->pfnWaitVBlank)
    {
        ExSetTimerResolution(10000, TRUE);
        bFineClock = TRUE;
    }

    ullNext = KeQueryInterruptTime() + ullPeriod;

    for (;;)
    {
        /* A still screen costs no wakeups and no fine clock */
        if (cQuiet >= cQuietMax)
        {
            if (bFineClock)
            {
                ExSetTimerResolution(0, FALSE);
                bFineClock = FALSE;
            }

            if (!PresentpIdle(ppc))
            {
                break;
            }

            cQuiet = 0;
            if (!ppc->pfnWaitVBlank)
            {
                ExSetTimerResolution(10000, TRUE);
                bFineClock = TRUE;
            }

            /* The first frame goes out at once */
            ullNext = KeQueryInterruptTime();
        }

        if (ppc->pfnWaitVBlank)
        {
            LARGE_INTEGER liZero = {{0}};

            ppc->pfnWaitVBlank(ppdev);
            Status = KeWaitForSingleObject(&ppc->evStop, Executive, KernelMode, FALSE, &liZero);
            if (Status == STATUS_SUCCESS)
            {
                break;
            }
        }
        else
        {
            ullNow = KeQueryInterruptTime();
            liWait.QuadPart = (ullNext > ullNow) ? -(LONGLONG)(ullNext - ullNow) : 0;

            Status = KeWaitForSingleObject(&ppc->evStop, Executive, KernelMode, FALSE, &liWait);
            if (Status == STATUS_SUCCESS)
            {
                break;
            }

            /* Fell behind (a slow frame, a debugger): start over from now */
            ullNext += ullPeriod;
            ullNow = KeQueryInterruptTime();
            if (ullNext <= ullNow)
            {
                ullNext = ullNow + ullPeriod;
            }
        }

        /* One line on the real rate, the clock is easy to get wrong */
        if (++ppc->Stats.ullTicks == 1)
        {
            ullStart = KeQueryInterruptTime();
        }
        else if (ppc->Stats.ullTicks == 601)
        {
            ullNow = KeQueryInterruptTime() - ullStart;
            INFO("Present: %lu Hz asked, %lu.%lu Hz paced\n",
                ppc->ulRefreshHz,
                (ULONG)(6000000000ULL / max(ullNow, 1)),
                (ULONG)((60000000000ULL / max(ullNow, 1)) % 10));
        }

        /* Now and then, only when the GPU copy engine handed rectangles back */
        if ((ppc->Stats.ullTicks % 3600) == 0 && ppc->Stats.ullAccelFallbacks != ullLastFallbacks)
        {
            ullLastFallbacks = ppc->Stats.ullAccelFallbacks;
            INFO("Present: %I64u presents, %I64u by the GPU copy engine (%I64u rects), %I64u rects fell back\n",
                ppc->Stats.ullPresents, ppc->Stats.ullAccelPresents,
                ppc->Stats.ullAccelRects, ppc->Stats.ullAccelFallbacks);
        }

        if (!PresentpTryLockDevice(ppdev))
        {
            continue;
        }

        if (ppdev->flFlags & PDEV_DISABLED)
        {
            PresentpUnlockDevice(ppdev);
            continue;
        }

        PresentpAccelUpdate(ppc);

        {
            ULONGLONG ullPresents = ppc->Stats.ullPresents;

            PresentpCommitAndPresent(ppc);

            /* A bind of the copy engine counts frames down: keep ticking */
            if (ppc->Stats.ullPresents != ullPresents || ppc->cAccelRetryTicks)
                cQuiet = 0;
            else
                cQuiet++;
        }
    }

    if (bFineClock)
    {
        ExSetTimerResolution(0, FALSE);
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* The driver's surface is a shadow of its own (framebuf): present writes the
 * frame buffer instead, and the GPU copy engine can bind that */
VOID
PresentpTakeScreen(
    _Inout_ PPRESENT_CONTEXT ppc,
    _In_ PSURFACE psurfDrv)
{
    PPDEVOBJ ppdev = ppc->ppdev;
    FB_PRESENT_SCREEN Screen;
    HBITMAP hbmp;
    PSURFACE psurf;

    if (!ppdev->DriverFunctions.Escape || !psurfDrv->SurfObj.dhpdev)
    {
        return;
    }

    RtlZeroMemory(&Screen, sizeof(Screen));
    if (ppdev->DriverFunctions.Escape(&psurfDrv->SurfObj, FB_ESC_PRESENT_TAKE,
                                      0, NULL, sizeof(Screen), &Screen) != 1)
    {
        return;
    }

    if (Screen.cjSize != sizeof(Screen) || !Screen.pvScreen || Screen.lDelta <= 0 ||
        Screen.cx != (ULONG)ppc->sizl.cx || Screen.cy != (ULONG)ppc->sizl.cy ||
        Screen.iFormat != ppc->iFormat)
    {
        goto release;
    }

    hbmp = EngCreateBitmap(ppc->sizl, Screen.lDelta, ppc->iFormat, BMF_TOPDOWN, Screen.pvScreen);
    if (!hbmp)
    {
        goto release;
    }

    psurf = SURFACE_ShareLockSurface(hbmp);
    if (!psurf)
    {
        EngDeleteSurface((HSURF)hbmp);
        goto release;
    }

    psurf->SurfObj.hdev = (HDEV)ppdev;
    psurf->SurfObj.dhpdev = ppdev->dhpdev;
    psurf->flags &= ~HOOK_FLAGS;
    {
        PPALETTE ppal = PALETTE_ShareLockPalette(ppdev->devinfo.hpalDefault);

        SURFACE_vSetPalette(psurf, ppal);
        PALETTE_ShareUnlockPalette(ppal);
    }

    ppc->hsurfScreen = (HSURF)hbmp;
    ppc->psurfScreen = psurf;
    ppc->psurfFront = psurf;
    INFO("Present: %ldx%ld frames go straight to the frame buffer\n", ppc->sizl.cx, ppc->sizl.cy);
    return;

release:
    ppdev->DriverFunctions.Escape(&psurfDrv->SurfObj, FB_ESC_PRESENT_RELEASE, 0, NULL, 0, NULL);
}

/* The driver's shadow missed every frame: it gets the last one back */
VOID
PresentpGiveBackScreen(
    _Inout_ PPRESENT_CONTEXT ppc,
    _In_ PSURFACE psurfDrv)
{
    PPDEVOBJ ppdev = ppc->ppdev;
    RECTL rclFull = { 0, 0, ppc->sizl.cx, ppc->sizl.cy };
    ULONG iLast = (ppc->iLatest < ppc->cBuffers) ? ppc->iLatest : 0;

    if (!ppc->psurfScreen)
    {
        return;
    }

    ppdev->DriverFunctions.Escape(&psurfDrv->SurfObj, FB_ESC_PRESENT_RELEASE, 0, NULL, 0, NULL);

    if (ppc->aBuf[iLast].psurf)
    {
        PresentpCopyRect(psurfDrv, ppc->aBuf[iLast].psurf, &rclFull);
    }

    ppc->psurfFront = psurfDrv;
    PresentpDeleteBitmap(&ppc->psurfScreen, &ppc->hsurfScreen);
}

BOOL
NTAPI
Present_bCreate(
    _Inout_ PPDEVOBJ ppdev)
{
    PPRESENT_CONTEXT ppc;
    PSURFACE psurfFront;
    RECTL rclFull;
    NTSTATUS Status;
    ULONG i;

    if (gPresentMode == PresentModeDirect)
    {
        return TRUE;
    }

    if (ppdev->pPresent || !ppdev->pSurface || !(ppdev->flFlags & PDEV_DISPLAY))
    {
        return TRUE;
    }

    psurfFront = ppdev->pSurface;

    if (psurfFront->SurfObj.iType != STYPE_BITMAP ||
        psurfFront->SurfObj.pvBits == NULL ||
        psurfFront->SurfObj.sizlBitmap.cx <= 0 ||
        psurfFront->SurfObj.sizlBitmap.cy <= 0)
    {
        return TRUE;
    }

    ppc = ExAllocatePoolWithTag(NonPagedPool, sizeof(*ppc), GDITAG_PRESENT);
    if (!ppc)
    {
        return FALSE;
    }

    RtlZeroMemory(ppc, sizeof(*ppc));
    ppc->ppdev = ppdev;
    ppc->Mode = gPresentMode;
    ppc->psurfFront = psurfFront;
    ppc->sizl = psurfFront->SurfObj.sizlBitmap;
    ppc->iFormat = psurfFront->SurfObj.iBitmapFormat;
    ppc->cBuffers = (ppc->Mode == PresentModeTriple) ? 3 : 1;
    ppc->iDraw = 0;
    ppc->iLatest = 0;
    ppc->iBusy = PRESENT_NO_BUFFER;
    ppc->ulRefreshHz = PresentpQueryRefreshRate(ppdev);
    ppc->ulNextLayerId = 1;
    InitializeListHead(&ppc->leLayers);
    KeInitializeSpinLock(&ppc->slState);
    ExInitializeFastMutex(&ppc->fmPresent);
    KeInitializeEvent(&ppc->evStop, NotificationEvent, FALSE);
    KeInitializeEvent(&ppc->evWork, SynchronizationEvent, FALSE);
    KeInitializeTimerEx(&ppc->Timer, SynchronizationTimer);

    rclFull.left = 0;
    rclFull.top = 0;
    rclFull.right = ppc->sizl.cx;
    rclFull.bottom = ppc->sizl.cy;

    for (i = 0; i < ppc->cBuffers; i++)
    {
        ppc->aBuf[i].psurf = PresentpCreateBitmap(ppdev,
                                                  ppc->sizl,
                                                  ppc->iFormat,
                                                  &ppc->aBuf[i].hsurf);
        if (!ppc->aBuf[i].psurf)
        {
            goto fail;
        }
    }

    ppc->psurfScratch = PresentpCreateBitmap(ppdev,
                                             ppc->sizl,
                                             ppc->iFormat,
                                             &ppc->hsurfScratch);
    if (!ppc->psurfScratch)
    {
        goto fail;
    }

    if (!PresentpCopyRect(ppc->aBuf[0].psurf, psurfFront, &rclFull))
    {
        goto fail;
    }

    for (i = 1; i < ppc->cBuffers; i++)
    {
        PresentDmg_vAdd(&ppc->aBuf[i].dmgStale, &rclFull, &rclFull);
    }

    PresentpTakeScreen(ppc, psurfFront);

    ppdev->pPresent = ppc;
    ppdev->pSurfPrimary = psurfFront;
    ppdev->pSurface = ppc->aBuf[0].psurf;

    Status = PsCreateSystemThread(&ppc->hThread,
                                  THREAD_ALL_ACCESS,
                                  NULL,
                                  NULL,
                                  NULL,
                                  PresentpThread,
                                  ppc);
    if (!NT_SUCCESS(Status))
    {
        ppdev->pSurface = psurfFront;
        ppdev->pSurfPrimary = NULL;
        ppdev->pPresent = NULL;
        PresentpGiveBackScreen(ppc, psurfFront);
        goto fail;
    }

    ObReferenceObjectByHandle(ppc->hThread,
                              THREAD_ALL_ACCESS,
                              *PsThreadType,
                              KernelMode,
                              (PVOID*)&ppc->pThread,
                              NULL);
    ZwClose(ppc->hThread);
    ppc->hThread = NULL;

    /* Pace on the vertical blank of dxgkrnl and start compositing */
    DxgkIntAttachDisplay(ppdev);
    DwmAttach(ppdev);

    return TRUE;

fail:
    PresentpDeleteBitmap(&ppc->psurfScratch, &ppc->hsurfScratch);
    for (i = 0; i < PRESENT_MAX_BUFFERS; i++)
    {
        PresentpDeleteBitmap(&ppc->aBuf[i].psurf, &ppc->aBuf[i].hsurf);
    }
    ExFreePoolWithTag(ppc, GDITAG_PRESENT);
    return TRUE;
}

VOID
NTAPI
Present_vDestroy(
    _Inout_ PPDEVOBJ ppdev,
    _In_ BOOL bFlush)
{
    PPRESENT_CONTEXT ppc = ppdev->pPresent;
    ULONG i;

    if (!ppc)
    {
        return;
    }

    DwmDetach(ppdev);

    InterlockedExchange(&ppc->lStop, 1);
    KeSetEvent(&ppc->evStop, IO_NO_INCREMENT, FALSE);

    if (ppc->pThread)
    {
        KeWaitForSingleObject(ppc->pThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(ppc->pThread);
        ppc->pThread = NULL;
    }

    if (bFlush)
    {
        PresentpFinalFlush(ppc);
    }

    /* The engine lets go of both buffers before they go */
    if (ppc->ulAccelGen)
    {
        DxgkIntAccelUnbindPrimary(ppc->ulAccelGen);
        ppc->ulAccelGen = 0;
    }

    if (ppc->Stats.ullAccelPresents || ppc->Stats.ullAccelFallbacks)
    {
        INFO("Present: %I64u presents, %I64u by the GPU copy engine (%I64u rects), %I64u rects fell back\n",
            ppc->Stats.ullPresents, ppc->Stats.ullAccelPresents,
            ppc->Stats.ullAccelRects, ppc->Stats.ullAccelFallbacks);
    }

    if (ppdev->pSurfPrimary)
    {
        PresentpGiveBackScreen(ppc, ppdev->pSurfPrimary);
    }

    ppdev->pSurface = ppdev->pSurfPrimary;
    ppdev->pSurfPrimary = NULL;
    ppdev->pPresent = NULL;

    while (!IsListEmpty(&ppc->leLayers))
    {
        PPRESENT_LAYER pl = CONTAINING_RECORD(RemoveHeadList(&ppc->leLayers),
                                              PRESENT_LAYER,
                                              leLink);
        SURFACE_ShareUnlockSurface(pl->psurf);
        ExFreePoolWithTag(pl, GDITAG_PRESENT_LAYER);
    }

    PresentpDeleteBitmap(&ppc->psurfScratch, &ppc->hsurfScratch);
    for (i = 0; i < PRESENT_MAX_BUFFERS; i++)
    {
        PresentpDeleteBitmap(&ppc->aBuf[i].psurf, &ppc->aBuf[i].hsurf);
    }

    ExFreePoolWithTag(ppc, GDITAG_PRESENT);
}

VOID
NTAPI
Present_vMarkDirty(
    _In_ PPDEVOBJ ppdev,
    _In_ const RECTL *prcl)
{
    PPRESENT_CONTEXT ppc = ppdev->pPresent;
    RECTL rclBounds;
    KIRQL OldIrql;
    ULONG i;
    BOOLEAN bWake;

    if (!ppc || PresentpIsEmptyRect(prcl))
    {
        return;
    }

    PresentpSurfaceBounds(ppc, &rclBounds);

    KeAcquireSpinLock(&ppc->slState, &OldIrql);

    PresentDmg_vAdd(&ppc->dmgPending, prcl, &rclBounds);

    for (i = 0; i < ppc->cBuffers; i++)
    {
        if (i != ppc->iDraw)
        {
            PresentDmg_vAdd(&ppc->aBuf[i].dmgStale, prcl, &rclBounds);
        }
    }

    /* Read under the lock the thread checks the damage under */
    bWake = (ppc->lIdle != 0);

    KeReleaseSpinLock(&ppc->slState, OldIrql);

    if (bWake)
    {
        KeSetEvent(&ppc->evWork, IO_NO_INCREMENT, FALSE);
    }
}

/* Damage went somewhere the thread looks at under a lock of its own (the
 * compositor's): wake it if it sleeps. Call with that lock held */
VOID
NTAPI
Present_vKick(
    _In_ PPDEVOBJ ppdev)
{
    PPRESENT_CONTEXT ppc = ppdev->pPresent;

    if (ppc && ppc->lIdle)
    {
        KeSetEvent(&ppc->evWork, IO_NO_INCREMENT, FALSE);
    }
}

VOID
NTAPI
Present_vMarkAllDirty(
    _In_ PPDEVOBJ ppdev)
{
    PPRESENT_CONTEXT ppc = ppdev->pPresent;
    RECTL rclBounds;

    if (!ppc)
    {
        return;
    }

    PresentpSurfaceBounds(ppc, &rclBounds);
    Present_vMarkDirty(ppdev, &rclBounds);
}

VOID
NTAPI
Present_vSetVBlankCallback(
    _In_ PPDEVOBJ ppdev,
    _In_opt_ PFN_PRESENT_WAITVBLANK pfnWaitVBlank)
{
    PPRESENT_CONTEXT ppc = ppdev->pPresent;

    if (ppc)
    {
        InterlockedExchangePointer((PVOID*)&ppc->pfnWaitVBlank, pfnWaitVBlank);
    }
}

VOID
NTAPI
Present_vFlush(
    _In_ PPDEVOBJ ppdev)
{
    PPRESENT_CONTEXT ppc = ppdev->pPresent;

    if (!ppc)
    {
        return;
    }

    KeEnterCriticalRegion();
    ExAcquireResourceExclusiveLite((PERESOURCE)ppdev->hsemDevLock, TRUE);
    PresentpCommitAndPresent(ppc);
}

 
PPRESENT_LAYER
PresentpFindLayer(
    _In_ PPRESENT_CONTEXT ppc,
    _In_ ULONG ulId)
{
    PLIST_ENTRY ple;

    for (ple = ppc->leLayers.Flink; ple != &ppc->leLayers; ple = ple->Flink)
    {
        PPRESENT_LAYER pl = CONTAINING_RECORD(ple, PRESENT_LAYER, leLink);

        if (pl->ulId == ulId)
        {
            return pl;
        }
    }

    return NULL;
}

 
VOID
PresentpInsertLayerSorted(
    _In_ PPRESENT_CONTEXT ppc,
    _In_ PPRESENT_LAYER plNew)
{
    PLIST_ENTRY ple;

    for (ple = ppc->leLayers.Flink; ple != &ppc->leLayers; ple = ple->Flink)
    {
        PPRESENT_LAYER pl = CONTAINING_RECORD(ple, PRESENT_LAYER, leLink);

        if (pl->lZOrder > plNew->lZOrder)
        {
            break;
        }
    }

    InsertTailList(ple, &plNew->leLink);
}

 
VOID
PresentpAddPresentDamage(
    _In_ PPRESENT_CONTEXT ppc,
    _In_ const RECTL *prcl)
{
    RECTL rclBounds;
    KIRQL OldIrql;

    BOOLEAN bWake;

    PresentpSurfaceBounds(ppc, &rclBounds);

    KeAcquireSpinLock(&ppc->slState, &OldIrql);
    PresentDmg_vAdd(&ppc->dmgPresent, prcl, &rclBounds);
    bWake = (ppc->lIdle != 0);
    KeReleaseSpinLock(&ppc->slState, OldIrql);

    if (bWake)
    {
        KeSetEvent(&ppc->evWork, IO_NO_INCREMENT, FALSE);
    }
}

 
VOID
PresentpFillBlend(
    _Out_ BLENDOBJ *pblendobj,
    _In_opt_ const BLENDFUNCTION *pblend)
{
    RtlZeroMemory(pblendobj, sizeof(*pblendobj));

    if (pblend)
    {
        pblendobj->BlendFunction = *pblend;
    }
    else
    {
        pblendobj->BlendFunction.BlendOp = AC_SRC_OVER;
        pblendobj->BlendFunction.SourceConstantAlpha = 255;
        pblendobj->BlendFunction.AlphaFormat = AC_SRC_ALPHA;
    }
}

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
    _Out_ PULONG pulId)
{
    PPRESENT_CONTEXT ppc;
    PPRESENT_LAYER pl;
    PSURFACE psurf;
    NTSTATUS Status = STATUS_SUCCESS;

    *pulId = 0;

    EngAcquireSemaphore(ppdev->hsemDevLock);

    ppc = ppdev->pPresent;
    if (!ppc)
    {
        Status = STATUS_NOT_SUPPORTED;
        goto done;
    }

    if (ppc->cLayers >= PRESENT_MAX_LAYERS || PresentpIsEmptyRect(prclDst))
    {
        Status = (ppc->cLayers >= PRESENT_MAX_LAYERS) ? STATUS_INSUFFICIENT_RESOURCES
                                                       : STATUS_INVALID_PARAMETER;
        goto done;
    }

    psurf = SURFACE_ShareLockSurface(hsurf);
    if (!psurf)
    {
        Status = STATUS_INVALID_HANDLE;
        goto done;
    }

    if (psurf->SurfObj.iType != STYPE_BITMAP ||
        psurf->SurfObj.iBitmapFormat != BMF_32BPP ||
        pptlSrc->x < 0 || pptlSrc->y < 0 ||
        pptlSrc->x + PresentpWidth(prclDst) > psurf->SurfObj.sizlBitmap.cx ||
        pptlSrc->y + PresentpHeight(prclDst) > psurf->SurfObj.sizlBitmap.cy)
    {
        SURFACE_ShareUnlockSurface(psurf);
        Status = STATUS_INVALID_PARAMETER;
        goto done;
    }

    pl = ExAllocatePoolWithTag(NonPagedPool, sizeof(*pl), GDITAG_PRESENT_LAYER);
    if (!pl)
    {
        SURFACE_ShareUnlockSurface(psurf);
        Status = STATUS_NO_MEMORY;
        goto done;
    }

    RtlZeroMemory(pl, sizeof(*pl));
    pl->ulId = ppc->ulNextLayerId++;
    pl->lZOrder = lZOrder;
    pl->fl = fl;
    pl->rclDst = *prclDst;
    pl->ptlSrc = *pptlSrc;
    pl->psurf = psurf;
    pl->ulColorKey = ulColorKey;
    PresentpFillBlend(&pl->blend, pblend);

    PresentpInsertLayerSorted(ppc, pl);
    ppc->cLayers++;
    *pulId = pl->ulId;

    if (pl->fl & PLF_VISIBLE)
    {
        PresentpAddPresentDamage(ppc, &pl->rclDst);
    }

done:
    EngReleaseSemaphore(ppdev->hsemDevLock);
    return Status;
}

NTSTATUS
NTAPI
Present_Layer_Destroy(
    _In_ PPDEVOBJ ppdev,
    _In_ ULONG ulId)
{
    PPRESENT_CONTEXT ppc;
    PPRESENT_LAYER pl;
    NTSTATUS Status = STATUS_SUCCESS;

    EngAcquireSemaphore(ppdev->hsemDevLock);

    ppc = ppdev->pPresent;
    pl = ppc ? PresentpFindLayer(ppc, ulId) : NULL;
    if (!pl)
    {
        Status = STATUS_NOT_FOUND;
        goto done;
    }

    if (pl->fl & PLF_VISIBLE)
    {
        PresentpAddPresentDamage(ppc, &pl->rclDst);
    }

    RemoveEntryList(&pl->leLink);
    ppc->cLayers--;
    SURFACE_ShareUnlockSurface(pl->psurf);
    ExFreePoolWithTag(pl, GDITAG_PRESENT_LAYER);

done:
    EngReleaseSemaphore(ppdev->hsemDevLock);
    return Status;
}

NTSTATUS
NTAPI
Present_Layer_Move(
    _In_ PPDEVOBJ ppdev,
    _In_ ULONG ulId,
    _In_ LONG x,
    _In_ LONG y)
{
    PPRESENT_CONTEXT ppc;
    PPRESENT_LAYER pl;
    NTSTATUS Status = STATUS_SUCCESS;
    LONG cx, cy;

    EngAcquireSemaphore(ppdev->hsemDevLock);

    ppc = ppdev->pPresent;
    pl = ppc ? PresentpFindLayer(ppc, ulId) : NULL;
    if (!pl)
    {
        Status = STATUS_NOT_FOUND;
        goto done;
    }

    cx = PresentpWidth(&pl->rclDst);
    cy = PresentpHeight(&pl->rclDst);

    if (pl->fl & PLF_VISIBLE)
    {
        PresentpAddPresentDamage(ppc, &pl->rclDst);
    }

    pl->rclDst.left = x;
    pl->rclDst.top = y;
    pl->rclDst.right = x + cx;
    pl->rclDst.bottom = y + cy;

    if (pl->fl & PLF_VISIBLE)
    {
        PresentpAddPresentDamage(ppc, &pl->rclDst);
    }

done:
    EngReleaseSemaphore(ppdev->hsemDevLock);
    return Status;
}

NTSTATUS
NTAPI
Present_Layer_SetZOrder(
    _In_ PPDEVOBJ ppdev,
    _In_ ULONG ulId,
    _In_ LONG lZOrder)
{
    PPRESENT_CONTEXT ppc;
    PPRESENT_LAYER pl;
    NTSTATUS Status = STATUS_SUCCESS;

    EngAcquireSemaphore(ppdev->hsemDevLock);

    ppc = ppdev->pPresent;
    pl = ppc ? PresentpFindLayer(ppc, ulId) : NULL;
    if (!pl)
    {
        Status = STATUS_NOT_FOUND;
        goto done;
    }

    RemoveEntryList(&pl->leLink);
    pl->lZOrder = lZOrder;
    PresentpInsertLayerSorted(ppc, pl);

    if (pl->fl & PLF_VISIBLE)
    {
        PresentpAddPresentDamage(ppc, &pl->rclDst);
    }

done:
    EngReleaseSemaphore(ppdev->hsemDevLock);
    return Status;
}

NTSTATUS
NTAPI
Present_Layer_SetAttributes(
    _In_ PPDEVOBJ ppdev,
    _In_ ULONG ulId,
    _In_ ULONG fl,
    _In_opt_ const BLENDFUNCTION *pblend,
    _In_ ULONG ulColorKey)
{
    PPRESENT_CONTEXT ppc;
    PPRESENT_LAYER pl;
    NTSTATUS Status = STATUS_SUCCESS;

    EngAcquireSemaphore(ppdev->hsemDevLock);

    ppc = ppdev->pPresent;
    pl = ppc ? PresentpFindLayer(ppc, ulId) : NULL;
    if (!pl)
    {
        Status = STATUS_NOT_FOUND;
        goto done;
    }

    pl->fl = fl;
    pl->ulColorKey = ulColorKey;
    PresentpFillBlend(&pl->blend, pblend);
    PresentpAddPresentDamage(ppc, &pl->rclDst);

done:
    EngReleaseSemaphore(ppdev->hsemDevLock);
    return Status;
}

NTSTATUS
NTAPI
Present_Layer_Update(
    _In_ PPDEVOBJ ppdev,
    _In_ ULONG ulId,
    _In_opt_ const RECTL *prclDirty)
{
    PPRESENT_CONTEXT ppc;
    PPRESENT_LAYER pl;
    NTSTATUS Status = STATUS_SUCCESS;
    RECTL rcl, rclSrcDirty;

    EngAcquireSemaphore(ppdev->hsemDevLock);

    ppc = ppdev->pPresent;
    pl = ppc ? PresentpFindLayer(ppc, ulId) : NULL;
    if (!pl)
    {
        Status = STATUS_NOT_FOUND;
        goto done;
    }

    if (!(pl->fl & PLF_VISIBLE))
    {
        goto done;
    }

    if (prclDirty)
    {
        rclSrcDirty = *prclDirty;
        rcl.left = pl->rclDst.left + (rclSrcDirty.left - pl->ptlSrc.x);
        rcl.top = pl->rclDst.top + (rclSrcDirty.top - pl->ptlSrc.y);
        rcl.right = pl->rclDst.left + (rclSrcDirty.right - pl->ptlSrc.x);
        rcl.bottom = pl->rclDst.top + (rclSrcDirty.bottom - pl->ptlSrc.y);
        if (!PresentpIntersect(&rcl, &rcl, &pl->rclDst))
        {
            goto done;
        }
    }
    else
    {
        rcl = pl->rclDst;
    }

    PresentpAddPresentDamage(ppc, &rcl);

done:
    EngReleaseSemaphore(ppdev->hsemDevLock);
    return Status;
}
