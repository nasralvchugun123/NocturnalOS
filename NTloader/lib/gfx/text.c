/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Anti-aliased text rendering
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

/* FUNCTIONS ******************************************************************/

static __inline const BL_GLYPH *
BlpGetGlyph(
    _In_ const BL_FONT *Font,
    _In_ UCHAR Char)
{
    if (Char < Font->FirstChar || Char > Font->LastChar)
        Char = '?';

    return &Font->Glyphs[Char - Font->FirstChar];
}

LONG
BlGfxMeasureText(
    _In_ const BL_FONT *Font,
    _In_z_ PCSTR Text)
{
    LONG Pen = 0;

    while (*Text)
        Pen += BlpGetGlyph(Font, (UCHAR)*Text++)->Advance;

    return (Pen + 8) >> 4;
}

LONG
BlGfxDrawText(
    _In_ const BL_FONT *Font,
    _In_ LONG X,
    _In_ LONG Y,
    _In_z_ PCSTR Text,
    _In_ ULONG Color)
{
    LONG Pen = X << 4;
    LONG Baseline = Y + Font->Ascent;

    while (*Text)
    {
        const BL_GLYPH *Glyph = BlpGetGlyph(Font, (UCHAR)*Text++);
        const UCHAR *Coverage = Font->Data + Glyph->Offset;
        LONG Left = ((Pen + 8) >> 4) + Glyph->BearingX;
        LONG Top = Baseline - Glyph->BearingY;
        LONG Row, Column;

        if (BlDisplay.Shadow)
        {
            for (Row = 0; Row < Glyph->Height; Row++)
            {
                LONG Py = Top + Row;
                PULONG Line;

                if (Py < 0 || Py >= (LONG)BlDisplay.Height)
                    continue;

                Line = BlDisplay.Shadow + (SIZE_T)Py * BlDisplay.Width;
                for (Column = 0; Column < Glyph->Width; Column++)
                {
                    LONG Px = Left + Column;
                    ULONG Alpha = Coverage[Row * Glyph->Width + Column];

                    if (Alpha == 0 || Px < 0 || Px >= (LONG)BlDisplay.Width)
                        continue;

                    Line[Px] = (Alpha == 255) ? Color : BlGfxBlend(Line[Px], Color, Alpha);
                }
            }
        }

        Pen += Glyph->Advance;
    }

    return ((Pen + 8) >> 4) - X;
}

/* EOF */
