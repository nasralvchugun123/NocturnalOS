/*
 * PROJECT:     NocturnalOS Desktop Window Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     dwmcore.dll: frames from win32k, composed and presented
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "dwmcore.h"

static struct
{
    HANDLE hWake;
    DWM_SURF Back;
    PDWMK_FRAME pFrame;
    ULONG cjFrame;
    PDWM_SPRITE aSprites;
    ULONG cSpritesMax;
    ULONGLONG ullFrames;
    NTSTATUS LastStatus;        /* of the last call into win32k */
    ULONG LastStep;             /* 1 startup, 2 get frame, 3 present */
    BOOL bOverlay;
} gCore;

BOOL
WINAPI
DwmCoreStartup(VOID)
{
    DWMK_STARTUP Startup;
    NTSTATUS Status;

    DwmCoreShutdown();

    gCore.hWake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!gCore.hWake)
        return FALSE;

    ZeroMemory(&Startup, sizeof(Startup));
    Startup.cjSize = sizeof(Startup);
    Startup.Version = DWMK_VERSION;
    Startup.hWake = gCore.hWake;

    Status = NtUserDwmStartup(&Startup);
    gCore.LastStatus = Status;
    gCore.LastStep = 1;
    if (!NT_SUCCESS(Status))
    {
        DbgPrint("dwm: win32k said 0x%lx to the startup\n", Status);
        CloseHandle(gCore.hWake);
        gCore.hWake = NULL;
        return FALSE;
    }

    InitializeListHead(&gDwmc.leSprites);
    gDwmc.rclScreen.left = 0;
    gDwmc.rclScreen.top = 0;
    gDwmc.rclScreen.right = (LONG)Startup.cx;
    gDwmc.rclScreen.bottom = (LONG)Startup.cy;
    gDwmc.TierNow = Startup.Tier;
    DwmcInitialize();

    gCore.Back.pvScan0 = Startup.pvBack;
    gCore.Back.lDelta = Startup.lBackDelta;

    DbgPrint("dwm: composing %lux%lu, loops tier %u\n", Startup.cx, Startup.cy, Startup.Tier);
    return TRUE;
}

VOID
WINAPI
DwmCoreShutdown(VOID)
{
    if (gCore.hWake)
    {
        CloseHandle(gCore.hWake);
        gCore.hWake = NULL;
    }
    DwmcFreeScratch();
}

/* The sprites of the frame, top first, into the list of the compositor */
static
BOOL
DwmpLoadScene(
    _In_ PDWMK_FRAME pFrame)
{
    PDWMK_SPRITE aIn = DWMK_FRAME_SPRITES(pFrame);
    PRECTL prclRgn = DWMK_FRAME_RGN(pFrame);
    ULONG i;

    if (pFrame->cSprites > gCore.cSpritesMax)
    {
        PDWM_SPRITE aNew = HeapAlloc(GetProcessHeap(), 0, pFrame->cSprites * sizeof(DWM_SPRITE));

        if (!aNew)
            return FALSE;
        if (gCore.aSprites)
            HeapFree(GetProcessHeap(), 0, gCore.aSprites);
        gCore.aSprites = aNew;
        gCore.cSpritesMax = pFrame->cSprites;
    }

    InitializeListHead(&gDwmc.leSprites);

    for (i = 0; i < pFrame->cSprites; i++)
    {
        const DWMK_SPRITE *pIn = &aIn[i];
        PDWM_SPRITE ps = &gCore.aSprites[i];

        ZeroMemory(ps, sizeof(*ps));
        ps->fl = pIn->fl;
        ps->rcl = pIn->rcl;
        ps->rclBounds = pIn->rclBounds;
        ps->bAlpha = pIn->bAlpha;
        ps->cBlur = pIn->cBlur;
        ps->cCorner = pIn->cCorner;
        ps->fCorners = pIn->fCorners;
        ps->cShadowCorner = pIn->cShadowCorner;
        ps->crOutline = pIn->crOutline;
        ps->ulKey = pIn->ulKey;
        ps->rclSolid = pIn->rclSolid;
        ps->sizl = pIn->sizl;
        ps->Surf.pvScan0 = pIn->pvBits;
        ps->Surf.lDelta = pIn->lDelta;

        if ((pIn->fl & DWMSF_REGION) &&
            pIn->iRgn + pIn->cRgn <= pFrame->cRgnRects)
        {
            ps->cRgnRects = pIn->cRgn;
            ps->prclRgn = prclRgn + pIn->iRgn;
        }
        else
        {
            ps->fl &= ~DWMSF_REGION;
        }

        InsertTailList(&gDwmc.leSprites, &ps->leZ);
    }

    return TRUE;
}

/* Debugging aid: frames, commit and last status as hex digits in the top
 * left corner. On while registry ...\NocturnalOS\DWM\Overlay is not 0 */
static const UCHAR gajHex[16][5] =
{
    {7,5,5,5,7},{2,6,2,2,7},{7,1,7,4,7},{7,1,7,1,7},{5,5,7,1,1},{7,4,7,1,7},{7,4,7,5,7},{7,1,1,1,1},
    {7,5,7,5,7},{7,5,7,1,7},{7,5,7,5,5},{6,5,6,5,6},{7,4,4,4,7},{6,5,5,5,6},{7,4,6,4,7},{7,4,6,4,4}
};

static
VOID
DwmpOverlay(
    _Out_ PRECTL prcl,
    _In_ const ULONG *aul,
    _In_ ULONG c)
{
    /* Each digit a cell of 8x12, its glyph 3x5 at two pixels a dot */
    ULONG i, n, x, y, s;

    prcl->left = 0;
    prcl->top = 0;
    prcl->right = min((LONG)(c * 9 * 8 + 4), gDwmc.rclScreen.right);
    prcl->bottom = min(14L, gDwmc.rclScreen.bottom);

    for (y = 0; y < (ULONG)prcl->bottom; y++)
    {
        PULONG pul = (PULONG)((PUCHAR)gCore.Back.pvScan0 + y * gCore.Back.lDelta);
        for (x = 0; x < (ULONG)prcl->right; x++)
            pul[x] = 0x00200000;
    }

    for (i = 0; i < c; i++)
    {
        for (n = 0; n < 8; n++)
        {
            ULONG d = (aul[i] >> ((7 - n) * 4)) & 0xF;
            LONG x0 = 2 + (LONG)(i * 9 + n) * 8;

            for (y = 0; y < 5; y++)
                for (x = 0; x < 3; x++)
                {
                    if (!(gajHex[d][y] & (4 >> x)))
                        continue;
                    for (s = 0; s < 4; s++)
                    {
                        LONG xx = x0 + (LONG)x * 2 + (LONG)(s & 1);
                        LONG yy = 2 + (LONG)y * 2 + (LONG)(s >> 1);
                        if (xx < prcl->right && yy < prcl->bottom)
                            *(PULONG)((PUCHAR)gCore.Back.pvScan0 + yy * gCore.Back.lDelta + xx * 4) = 0x00FFFF00;
                    }
                }
        }
    }
}
VOID
WINAPI
DwmCoreSetOverlay(
    _In_ BOOL bOn)
{
    gCore.bOverlay = bOn;
}

/* For the log of dwm.exe: last status, step, frames composed */
VOID
WINAPI
DwmCoreQuery(
    _Out_writes_(3) PULONG aul)
{
    aul[0] = (ULONG)gCore.LastStatus;
    aul[1] = gCore.LastStep;
    aul[2] = (ULONG)gCore.ullFrames;
}

/* dwm.exe crashed: what and where, on the screen while it waits to be killed */
VOID
WINAPI
DwmCoreShowFault(
    _In_ const ULONG *aul,
    _In_ ULONG c)
{
    RECTL rcl;

    if (!gCore.Back.pvScan0)
        return;
    DwmpOverlay(&rcl, aul, c);
    NtUserDwmPresent(&rcl, 1);
}

/* Waits for the next frame, composes and presents it. FALSE: win32k took
 * the screen back (or dwm.exe is in trouble), start over */
BOOL
WINAPI
DwmCoreRunFrame(
    _In_ DWORD dwTimeoutMs)
{
    RECTL arclDone[DWMK_MAX_DAMAGE];
    ULONG cDone = 0, cjNeeded = 0, i, j;
    NTSTATUS Status;

    if (!gCore.hWake)
        return FALSE;

    if (WaitForSingleObject(gCore.hWake, dwTimeoutMs) == WAIT_FAILED)
        return FALSE;

    for (;;)
    {
        Status = NtUserDwmGetFrame(gCore.pFrame, gCore.cjFrame, &cjNeeded);
        gCore.LastStatus = Status;
        gCore.LastStep = 2;
        if (Status != STATUS_BUFFER_TOO_SMALL)
            break;

        if (gCore.pFrame)
            HeapFree(GetProcessHeap(), 0, gCore.pFrame);
        gCore.cjFrame = cjNeeded + 4096;
        gCore.pFrame = HeapAlloc(GetProcessHeap(), 0, gCore.cjFrame);
        if (!gCore.pFrame)
        {
            gCore.cjFrame = 0;
            return FALSE;
        }
    }

    /* A wake that found nothing: a timeout, or the frame was taken already */
    if (Status == STATUS_NO_MORE_ENTRIES)
        return TRUE;
    if (!NT_SUCCESS(Status))
        return FALSE;

    if (!DwmpLoadScene(gCore.pFrame))
    {
        /* Nothing composed is still a frame: win32k waits for the present */
        NtUserDwmPresent(NULL, 0);
        return TRUE;
    }

    for (i = 0; i < gCore.pFrame->cDamage; i++)
    {
        RECTL rcl;

        if (!DwmpIntersect(&rcl, &gCore.pFrame->arclDamage[i], &gDwmc.rclScreen))
            continue;

        DwmpGrowForGlass(&rcl);

        for (j = 0; j < cDone; j++)
        {
            if (DwmpContains(&arclDone[j], &rcl))
                break;
        }
        if (j < cDone)
            continue;

        DwmpComposeRect(&gCore.Back, &rcl);
        arclDone[cDone++] = rcl;
    }

    gCore.ullFrames++;
    if (gCore.bOverlay && cDone < DWMK_MAX_DAMAGE)
    {
        ULONG aul[4] = { (ULONG)gCore.ullFrames, (ULONG)gCore.pFrame->ullSeq, gCore.pFrame->cSprites, gCore.pFrame->cDamage };
        DwmpOverlay(&arclDone[cDone++], aul, 4);
    }
    Status = NtUserDwmPresent(arclDone, cDone);
    gCore.LastStatus = Status;
    gCore.LastStep = 3;
    return NT_SUCCESS(Status);
}

BOOL
WINAPI
DllMain(
    _In_ HINSTANCE hInstance,
    _In_ DWORD dwReason,
    _In_ LPVOID pvReserved)
{
    UNREFERENCED_PARAMETER(pvReserved);

    if (dwReason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(hInstance);
    return TRUE;
}
