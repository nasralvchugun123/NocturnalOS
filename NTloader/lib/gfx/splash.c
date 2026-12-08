/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Boot splash: logo and progress bar shared with the kernel
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <drivers/bootvid/nocsplash.h>

/* GLOBALS ********************************************************************/

static NOC_SPLASH BlpSplash;
static BOOLEAN BlpSplashActive;
static ULONG BlpSplashProgress;
static PUCHAR BlpSplashLogo;

/* Hint line under the bar */
#define SPLASH_HINT_COLOR       BL_RGB(132, 126, 142)
#define SPLASH_HINT_HEIGHT      24

/* FUNCTIONS ******************************************************************/

NTSTATUS
BlSplashInitialize(VOID)
{
    if (!BlDisplay.Present)
        return STATUS_DEVICE_DOES_NOT_EXIST;

    /* The kernel draws the same artwork on the same framebuffer layout */
    NocSplashSetup(&BlpSplash, BlDisplay.Shadow, BlDisplay.Width, BlDisplay.Height, BlDisplay.Width);

    if (!BlpSplashLogo)
    {
        BlpSplashLogo = BlMmAllocateMemory(NocSplashLogoBytes(&BlpSplash), LoaderFirmwareTemporary);
        if (!BlpSplashLogo)
            return STATUS_NO_MEMORY;
    }

    NocSplashBuildLogo(&BlpSplash, BlpSplashLogo);
    BlpSplashActive = TRUE;
    BlpSplashProgress = 0;
    return STATUS_SUCCESS;
}

BOOLEAN
BlSplashIsActive(VOID)
{
    return BlpSplashActive;
}

VOID
BlSplashDraw(
    _In_ ULONG Reveal,
    _In_ ULONG LogoAlpha,
    _In_ ULONG Progress,
    _In_ ULONG BarAlpha)
{
    if (!BlpSplashActive)
        return;

    NocSplashDrawLogo(&BlpSplash, min(Reveal, 256), min(LogoAlpha, 256));
    BlDisplayFlush(BlpSplash.LogoX, BlpSplash.LogoY, BlpSplash.LogoW, BlpSplash.LogoH);

    BlpSplashProgress = min(Progress, NOC_PROGRESS_MAX);
    NocSplashDrawBar(&BlpSplash, BlpSplashProgress, min(BarAlpha, 256));
    BlDisplayFlush(BlpSplash.BarX, BlpSplash.BarY, BlpSplash.BarW, BlpSplash.BarH);
}

VOID
BlSplashSetProgress(
    _In_ ULONG Progress)
{
    if (!BlpSplashActive)
        return;

    Progress = min(Progress, NOC_PROGRESS_MAX);
    if (Progress <= BlpSplashProgress)
        return;

    /* Only the columns that moved reach the framebuffer */
    NocSplashAdvanceBar(&BlpSplash, BlpSplashProgress, Progress);
    {
        ULONG From = NocSplashBarFilled(&BlpSplash, BlpSplashProgress) >> 8;
        ULONG To = (NocSplashBarFilled(&BlpSplash, Progress) >> 8) + 1;

        BlDisplayFlush(BlpSplash.BarX + From, BlpSplash.BarY, To - From + 1, BlpSplash.BarH);
    }

    BlpSplashProgress = Progress;
}

ULONG
BlSplashGetProgress(VOID)
{
    return BlpSplashProgress;
}

VOID
BlSplashSetHint(
    _In_opt_z_ PCSTR Text,
    _In_ ULONG Alpha)
{
    LONG Y, Width;

    if (!BlpSplashActive)
        return;

    /* Well below the bar, out of the kernel's way */
    Y = (LONG)BlDisplay.Height - (LONG)BlDisplay.Height / 8;

    BlGfxFillRect(0, Y, (LONG)BlDisplay.Width, SPLASH_HINT_HEIGHT, BL_SPLASH_BACKGROUND);
    if (Text && Alpha)
    {
        Width = BlGfxMeasureText(&BlFontSmall, Text);
        BlGfxDrawText(&BlFontSmall,
                      ((LONG)BlDisplay.Width - Width) / 2,
                      Y + (SPLASH_HINT_HEIGHT - BlFontSmall.Height) / 2,
                      Text,
                      BlGfxBlend(BL_SPLASH_BACKGROUND, SPLASH_HINT_COLOR, min(Alpha, 255)));
    }

    BlDisplayFlush(0, Y, (LONG)BlDisplay.Width, SPLASH_HINT_HEIGHT);
}

VOID
BlSplashShutdown(VOID)
{
    BlpSplashActive = FALSE;
}

/* EOF */
