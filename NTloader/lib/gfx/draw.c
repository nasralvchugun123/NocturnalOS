/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Shape drawing into the shadow buffer
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

/* GLOBALS ********************************************************************/

/* Coverage math is done on a 1/16 pixel grid, the loader has no FPU state */
#define SUB             16

/* FUNCTIONS ******************************************************************/

static __inline PULONG
BlpPixel(
    _In_ LONG X,
    _In_ LONG Y)
{
    return BlDisplay.Shadow + (SIZE_T)Y * BlDisplay.Width + X;
}

static __inline BOOLEAN
BlpClip(
    _Inout_ PLONG X,
    _Inout_ PLONG Y,
    _Inout_ PLONG Width,
    _Inout_ PLONG Height)
{
    if (!BlDisplay.Shadow)
        return FALSE;

    if (*X < 0) { *Width += *X; *X = 0; }
    if (*Y < 0) { *Height += *Y; *Y = 0; }
    if (*X + *Width > (LONG)BlDisplay.Width) *Width = (LONG)BlDisplay.Width - *X;
    if (*Y + *Height > (LONG)BlDisplay.Height) *Height = (LONG)BlDisplay.Height - *Y;

    return (*Width > 0) && (*Height > 0);
}

VOID
BlGfxFillRect(
    _In_ LONG X,
    _In_ LONG Y,
    _In_ LONG Width,
    _In_ LONG Height,
    _In_ ULONG Color)
{
    LONG Row;

    if (!BlpClip(&X, &Y, &Width, &Height))
        return;

    for (Row = Y; Row < Y + Height; Row++)
        __stosd((PULONG)BlpPixel(X, Row), Color, Width);
}

VOID
BlGfxBlendRect(
    _In_ LONG X,
    _In_ LONG Y,
    _In_ LONG Width,
    _In_ LONG Height,
    _In_ ULONG Color,
    _In_ ULONG Alpha)
{
    LONG Row, Column;

    if (!BlpClip(&X, &Y, &Width, &Height))
        return;

    for (Row = Y; Row < Y + Height; Row++)
    {
        PULONG Line = BlpPixel(X, Row);

        for (Column = 0; Column < Width; Column++)
            Line[Column] = BlGfxBlend(Line[Column], Color, Alpha);
    }
}

/*
 * Coverage (0..255) of pixel (Px, Py) by a rounded rectangle, sampled at
 * the pixel center. Inside the straight edges the answer is 255.
 */
static
ULONG
BlpRoundCoverage(
    _In_ LONG Px,
    _In_ LONG Py,
    _In_ LONG X,
    _In_ LONG Y,
    _In_ LONG Width,
    _In_ LONG Height,
    _In_ LONG Radius)
{
    LONG Cx, Cy, Dx, Dy;
    LONGLONG Distance, Inner, Outer;

    if (Px < X || Py < Y || Px >= X + Width || Py >= Y + Height)
        return 0;

    if (Radius <= 0)
        return 255;

    /* Corner circle centers, in 1/16 pixels */
    if (Px < X + Radius)
        Cx = (X + Radius) * SUB;
    else if (Px >= X + Width - Radius)
        Cx = (X + Width - Radius) * SUB;
    else
        return 255;

    if (Py < Y + Radius)
        Cy = (Y + Radius) * SUB;
    else if (Py >= Y + Height - Radius)
        Cy = (Y + Height - Radius) * SUB;
    else
        return 255;

    Dx = Px * SUB + SUB / 2 - Cx;
    Dy = Py * SUB + SUB / 2 - Cy;
    Distance = (LONGLONG)Dx * Dx + (LONGLONG)Dy * Dy;

    Inner = (LONGLONG)(Radius * SUB - SUB / 2) * (Radius * SUB - SUB / 2);
    Outer = (LONGLONG)(Radius * SUB + SUB / 2) * (Radius * SUB + SUB / 2);

    if (Distance <= Inner)
        return 255;
    if (Distance >= Outer)
        return 0;

    return (ULONG)((Outer - Distance) * 255 / (Outer - Inner));
}

VOID
BlGfxFillRoundRect(
    _In_ LONG X,
    _In_ LONG Y,
    _In_ LONG Width,
    _In_ LONG Height,
    _In_ LONG Radius,
    _In_ ULONG Color)
{
    LONG Row, Column;

    Radius = min(Radius, min(Width, Height) / 2);

    /* The middle band and the inner part of the corner rows are plain fills */
    BlGfxFillRect(X, Y + Radius, Width, Height - 2 * Radius, Color);
    BlGfxFillRect(X + Radius, Y, Width - 2 * Radius, Radius, Color);
    BlGfxFillRect(X + Radius, Y + Height - Radius, Width - 2 * Radius, Radius, Color);

    if (Radius <= 0 || !BlDisplay.Shadow)
        return;

    /* Antialiased corners */
    for (Row = 0; Row < Radius; Row++)
    {
        for (Column = 0; Column < Radius; Column++)
        {
            LONG Corners[4][2] =
            {
                { X + Column, Y + Row },
                { X + Width - 1 - Column, Y + Row },
                { X + Column, Y + Height - 1 - Row },
                { X + Width - 1 - Column, Y + Height - 1 - Row },
            };
            ULONG Index;

            for (Index = 0; Index < 4; Index++)
            {
                LONG Px = Corners[Index][0], Py = Corners[Index][1];
                ULONG Coverage;

                if (Px < 0 || Py < 0 || Px >= (LONG)BlDisplay.Width || Py >= (LONG)BlDisplay.Height)
                    continue;

                Coverage = BlpRoundCoverage(Px, Py, X, Y, Width, Height, Radius);
                if (Coverage)
                    *BlpPixel(Px, Py) = BlGfxBlend(*BlpPixel(Px, Py), Color, Coverage);
            }
        }
    }
}

/* One pixel outline of a rounded rectangle */
VOID
BlGfxDrawRoundFrame(
    _In_ LONG X,
    _In_ LONG Y,
    _In_ LONG Width,
    _In_ LONG Height,
    _In_ LONG Radius,
    _In_ ULONG Color)
{
    LONG Row, Column;

    Radius = min(Radius, min(Width, Height) / 2);

    BlGfxFillRect(X + Radius, Y, Width - 2 * Radius, 1, Color);
    BlGfxFillRect(X + Radius, Y + Height - 1, Width - 2 * Radius, 1, Color);
    BlGfxFillRect(X, Y + Radius, 1, Height - 2 * Radius, Color);
    BlGfxFillRect(X + Width - 1, Y + Radius, 1, Height - 2 * Radius, Color);

    if (Radius <= 0 || !BlDisplay.Shadow)
        return;

    for (Row = 0; Row < Radius; Row++)
    {
        for (Column = 0; Column < Radius; Column++)
        {
            LONG Corners[4][2] =
            {
                { X + Column, Y + Row },
                { X + Width - 1 - Column, Y + Row },
                { X + Column, Y + Height - 1 - Row },
                { X + Width - 1 - Column, Y + Height - 1 - Row },
            };
            ULONG Index;

            for (Index = 0; Index < 4; Index++)
            {
                LONG Px = Corners[Index][0], Py = Corners[Index][1];
                LONG Outer, Inner, Coverage;

                if (Px < 0 || Py < 0 || Px >= (LONG)BlDisplay.Width || Py >= (LONG)BlDisplay.Height)
                    continue;

                Outer = (LONG)BlpRoundCoverage(Px, Py, X, Y, Width, Height, Radius);
                Inner = (LONG)BlpRoundCoverage(Px, Py, X + 1, Y + 1, Width - 2, Height - 2, Radius - 1);
                Coverage = Outer - Inner;
                if (Coverage > 0)
                    *BlpPixel(Px, Py) = BlGfxBlend(*BlpPixel(Px, Py), Color, (ULONG)Coverage);
            }
        }
    }
}

/* EOF */
