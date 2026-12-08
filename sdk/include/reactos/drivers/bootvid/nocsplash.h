/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Boot splash drawing shared by the loader and the kernel
 */

#pragma once

#include <drivers/bootvid/nocsplash_data.h>

/* layout at 1280x720, taken from the boot artwork */
#define NOC_REF_W           1280
#define NOC_REF_H           720
#define NOC_LOGO_X          285
#define NOC_LOGO_Y          305
#define NOC_BAR_X           410
#define NOC_BAR_Y           416
#define NOC_BAR_W           460
#define NOC_BAR_H           6
#define NOC_TRACK_GRAY      0x23
#define NOC_REVEAL_SOFT     24

/* progress is in 1/100 %, the loader owns the first part of the bar */
#define NOC_PROGRESS_MAX    10000
#define NOC_LOADER_SHARE    3500

/* gray needs no channel masks */
#define NOC_GRAY(v)         (0xFF000000UL | ((ULONG)(v) * 0x010101UL))

typedef struct _NOC_SPLASH
{
    PULONG Fb;
    ULONG Width;
    ULONG Height;
    ULONG Pitch;
    ULONG LogoX;
    ULONG LogoY;
    ULONG LogoW;
    ULONG LogoH;
    ULONG BarX;
    ULONG BarY;
    ULONG BarW;
    ULONG BarH;
    PUCHAR Logo;
} NOC_SPLASH, *PNOC_SPLASH;

static __inline VOID
NocSplashSetup(
    _Out_ PNOC_SPLASH S,
    _In_ PULONG Fb,
    _In_ ULONG Width,
    _In_ ULONG Height,
    _In_ ULONG Pitch)
{
    ULONG Scale = min((Width << 16) / NOC_REF_W, (Height << 16) / NOC_REF_H);
    ULONG OriginX = (Width - ((NOC_REF_W * Scale) >> 16)) / 2;
    ULONG OriginY = (Height - ((NOC_REF_H * Scale) >> 16)) / 2;

    S->Fb = Fb;
    S->Width = Width;
    S->Height = Height;
    S->Pitch = Pitch;
    S->LogoX = OriginX + ((NOC_LOGO_X * Scale) >> 16);
    S->LogoY = OriginY + ((NOC_LOGO_Y * Scale) >> 16);
    S->LogoW = max((NOC_LOGO_W * Scale) >> 16, 1);
    S->LogoH = max((NOC_LOGO_H * Scale) >> 16, 1);
    S->BarX = OriginX + ((NOC_BAR_X * Scale) >> 16);
    S->BarY = OriginY + ((NOC_BAR_Y * Scale) >> 16);
    S->BarW = max((NOC_BAR_W * Scale) >> 16, 1);
    S->BarH = max((NOC_BAR_H * Scale) >> 16, 2);
    S->Logo = NULL;
}

static __inline SIZE_T
NocSplashLogoBytes(
    _In_ PNOC_SPLASH S)
{
    return (SIZE_T)S->LogoW * S->LogoH + NOC_LOGO_W * NOC_LOGO_H;
}

/* Memory must hold NocSplashLogoBytes() */
static __inline VOID
NocSplashBuildLogo(
    _Inout_ PNOC_SPLASH S,
    _Out_ PUCHAR Memory)
{
    PUCHAR Src = Memory + S->LogoW * S->LogoH;
    ULONG Total = NOC_LOGO_W * NOC_LOGO_H;
    ULONG In = 0;
    ULONG Out = 0;
    ULONG StepX, StepY;
    ULONG x, y;

    while (Out < Total && In < sizeof(NocLogoRle))
    {
        UCHAR Value = NocLogoRle[In++];
        ULONG Run = 1;

        if (Value == 0x00 || Value == 0xFF)
            Run = NocLogoRle[In++];

        while (Run-- && Out < Total)
            Src[Out++] = Value;
    }

    StepX = ((NOC_LOGO_W - 1) << 16) / max(S->LogoW - 1, 1);
    StepY = ((NOC_LOGO_H - 1) << 16) / max(S->LogoH - 1, 1);

    for (y = 0; y < S->LogoH; y++)
    {
        ULONG Fy = y * StepY;
        ULONG Sy = Fy >> 16;
        ULONG Wy = (Fy >> 8) & 0xFF;
        PUCHAR Top = Src + Sy * NOC_LOGO_W;
        PUCHAR Bottom = (Sy + 1 < NOC_LOGO_H) ? Top + NOC_LOGO_W : Top;

        for (x = 0; x < S->LogoW; x++)
        {
            ULONG Fx = x * StepX;
            ULONG Sx = Fx >> 16;
            ULONG Wx = (Fx >> 8) & 0xFF;
            ULONG Nx = (Sx + 1 < NOC_LOGO_W) ? Sx + 1 : Sx;
            ULONG A = (Top[Sx] * (256 - Wx) + Top[Nx] * Wx) >> 8;
            ULONG B = (Bottom[Sx] * (256 - Wx) + Bottom[Nx] * Wx) >> 8;

            Memory[y * S->LogoW + x] = (UCHAR)((A * (256 - Wy) + B * Wy) >> 8);
        }
    }

    S->Logo = Memory;
}

/* Reveal and Alpha are 0..256 */
static __inline VOID
NocSplashDrawLogo(
    _In_ PNOC_SPLASH S,
    _In_ ULONG Reveal,
    _In_ ULONG Alpha)
{
    LONG Edge = (LONG)(((S->LogoW + NOC_REVEAL_SOFT) * Reveal) >> 8);
    ULONG x, y;

    for (y = 0; y < S->LogoH; y++)
    {
        PULONG Row = S->Fb + (S->LogoY + y) * S->Pitch + S->LogoX;
        PUCHAR Src = S->Logo + y * S->LogoW;

        for (x = 0; x < S->LogoW; x++)
        {
            LONG Gap = Edge - (LONG)x;
            ULONG Value = Src[x];

            /* always black behind the logo, framebuffer writes are not free */
            if (Value == 0)
                continue;

            if (Gap <= 0)
                Value = 0;
            else if (Gap < NOC_REVEAL_SOFT)
                Value = Value * (ULONG)Gap / NOC_REVEAL_SOFT;

            Row[x] = NOC_GRAY((Value * Alpha) >> 8);
        }
    }
}

static __inline ULONG
NocSplashBarFilled(
    _In_ PNOC_SPLASH S,
    _In_ ULONG Fill)
{
    return (ULONG)(((ULONGLONG)S->BarW << 8) * Fill / NOC_PROGRESS_MAX);
}

/* Fill is 0..NOC_PROGRESS_MAX, Alpha is 0..256 */
static __inline VOID
NocSplashDrawBarColumns(
    _In_ PNOC_SPLASH S,
    _In_ ULONG Fill,
    _In_ ULONG Alpha,
    _In_ ULONG First,
    _In_ ULONG Last)
{
    ULONG Filled = NocSplashBarFilled(S, Fill);
    ULONG Full = Filled >> 8;
    ULONG Tip = Filled & 0xFF;
    ULONG Track = (NOC_TRACK_GRAY * Alpha) >> 8;
    ULONG White = (0xFF * Alpha) >> 8;
    ULONG End = min(Last + 1, S->BarW);
    ULONG x, y;

    for (y = 0; y < S->BarH; y++)
    {
        PULONG Row = S->Fb + (S->BarY + y) * S->Pitch + S->BarX;

        for (x = First; x < End; x++)
        {
            ULONG Value = Track;

            if (x < Full)
                Value = White;
            else if (x == Full)
                Value = Track + (((White - Track) * Tip) >> 8);

            Row[x] = NOC_GRAY(Value);
        }
    }
}

static __inline VOID
NocSplashDrawBar(
    _In_ PNOC_SPLASH S,
    _In_ ULONG Fill,
    _In_ ULONG Alpha)
{
    NocSplashDrawBarColumns(S, Fill, Alpha, 0, S->BarW - 1);
}

/* only the columns that moved */
static __inline VOID
NocSplashAdvanceBar(
    _In_ PNOC_SPLASH S,
    _In_ ULONG From,
    _In_ ULONG To)
{
    NocSplashDrawBarColumns(S,
                            To,
                            256,
                            NocSplashBarFilled(S, From) >> 8,
                            NocSplashBarFilled(S, To) >> 8);
}
