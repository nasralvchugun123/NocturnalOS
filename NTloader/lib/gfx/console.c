/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Scrolling text console for text mode boot and fatal errors
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

/* GLOBALS ********************************************************************/

#define CONSOLE_MARGIN_X        40
#define CONSOLE_MARGIN_Y        32
#define CONSOLE_LINE_HEIGHT     20
#define CONSOLE_DEFAULT_COLOR   BL_RGB(200, 196, 206)

static LONG BlpConsoleX;
static LONG BlpConsoleY;
static ULONG BlpConsoleColor = CONSOLE_DEFAULT_COLOR;
static BOOLEAN BlpConsoleReady;

/* FUNCTIONS ******************************************************************/

VOID
BlConsoleInitialize(VOID)
{
    BlpConsoleX = CONSOLE_MARGIN_X;
    BlpConsoleY = CONSOLE_MARGIN_Y;
    BlpConsoleColor = CONSOLE_DEFAULT_COLOR;
    BlpConsoleReady = TRUE;

    if (BlDisplay.Present)
    {
        BlDisplayClear(BL_RGB(0, 0, 0));
    }
    else if (BlpSystemTable->ConOut)
    {
        BlpSystemTable->ConOut->EnableCursor(BlpSystemTable->ConOut, FALSE);
        BlpSystemTable->ConOut->ClearScreen(BlpSystemTable->ConOut);
    }
}

VOID
BlConsoleSetColor(
    _In_ ULONG Color)
{
    BlpConsoleColor = Color;
}

/* Scroll by a third of the screen at once: a full repaint per line is slow */
static
VOID
BlpConsoleScroll(VOID)
{
    LONG Bottom = (LONG)BlDisplay.Height - CONSOLE_MARGIN_Y;
    LONG Shift = ((Bottom - CONSOLE_MARGIN_Y) / 3 / CONSOLE_LINE_HEIGHT) * CONSOLE_LINE_HEIGHT;
    SIZE_T LineBytes = (SIZE_T)BlDisplay.Width * sizeof(ULONG);

    if (Shift <= 0)
        Shift = CONSOLE_LINE_HEIGHT;

    RtlMoveMemory(BlDisplay.Shadow + (SIZE_T)CONSOLE_MARGIN_Y * BlDisplay.Width,
                  BlDisplay.Shadow + (SIZE_T)(CONSOLE_MARGIN_Y + Shift) * BlDisplay.Width,
                  (SIZE_T)(Bottom - CONSOLE_MARGIN_Y - Shift) * LineBytes);

    BlGfxFillRect(0, Bottom - Shift, (LONG)BlDisplay.Width, Shift, BL_RGB(0, 0, 0));
    BlDisplayFlush(0, CONSOLE_MARGIN_Y, (LONG)BlDisplay.Width, Bottom - CONSOLE_MARGIN_Y);
    BlpConsoleY -= Shift;
}

static
VOID
BlpConsoleNewLine(VOID)
{
    BlpConsoleX = CONSOLE_MARGIN_X;
    BlpConsoleY += CONSOLE_LINE_HEIGHT;

    if (BlpConsoleY + CONSOLE_LINE_HEIGHT > (LONG)BlDisplay.Height - CONSOLE_MARGIN_Y)
        BlpConsoleScroll();
}

static
VOID
BlpConsoleWriteFirmware(
    _In_z_ PCSTR Text)
{
    WCHAR Buffer[128];
    ULONG Length = 0;

    if (!BlpSystemTable->ConOut || BlpBootServicesExited)
        return;

    while (*Text)
    {
        if (*Text == '\n')
            Buffer[Length++] = L'\r';
        Buffer[Length++] = (WCHAR)(UCHAR)*Text++;

        if (Length >= RTL_NUMBER_OF(Buffer) - 2 || !*Text)
        {
            Buffer[Length] = UNICODE_NULL;
            BlpSystemTable->ConOut->OutputString(BlpSystemTable->ConOut, Buffer);
            Length = 0;
        }
    }
}

VOID
BlConsoleWrite(
    _In_z_ PCSTR Text)
{
    CHAR Word[160];

    if (!BlpConsoleReady)
        BlConsoleInitialize();

    BlDbgWriteString(Text);

    if (!BlDisplay.Present)
    {
        BlpConsoleWriteFirmware(Text);
        return;
    }

    while (*Text)
    {
        ULONG Length = 0;
        LONG Width;

        if (*Text == '\n')
        {
            BlpConsoleNewLine();
            Text++;
            continue;
        }

        /* One word (and the spaces after it) at a time, wrapping before it */
        while (Text[Length] && Text[Length] != '\n' && Text[Length] != ' ' && Length < sizeof(Word) - 2)
            Length++;
        while (Text[Length] == ' ' && Length < sizeof(Word) - 1)
            Length++;
        if (Length == 0)
            Length = 1;

        RtlCopyMemory(Word, Text, Length);
        Word[Length] = ANSI_NULL;
        Text += Length;

        Width = BlGfxMeasureText(&BlFontSmall, Word);
        if (BlpConsoleX + Width > (LONG)BlDisplay.Width - CONSOLE_MARGIN_X &&
            BlpConsoleX > CONSOLE_MARGIN_X)
        {
            BlpConsoleNewLine();
        }

        BlGfxDrawText(&BlFontSmall, BlpConsoleX, BlpConsoleY, Word, BlpConsoleColor);
        BlDisplayFlush(BlpConsoleX, BlpConsoleY, Width + 2, CONSOLE_LINE_HEIGHT);
        BlpConsoleX += Width;
    }
}

VOID
__cdecl
BlConsolePrint(
    _In_z_ _Printf_format_string_ PCSTR Format,
    ...)
{
    CHAR Buffer[512];
    va_list Args;

    va_start(Args, Format);
    _vsnprintf(Buffer, sizeof(Buffer) - 1, Format, Args);
    va_end(Args);
    Buffer[sizeof(Buffer) - 1] = ANSI_NULL;

    BlConsoleWrite(Buffer);
}

/* EOF */
