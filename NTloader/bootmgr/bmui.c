/*
 * PROJECT:     NocturnalOS Boot Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Menus and message boxes, graphical and text mode
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <bm.h>

DBG_DEFAULT_CHANNEL(BOOTMGR);

/* GLOBALS ********************************************************************/

#define UI_PANEL_WIDTH          640
#define UI_PANEL_RADIUS         14
#define UI_ROW_RADIUS           9
#define UI_PADDING              30
#define UI_HEADER_HEIGHT        96
#define UI_ROW_HEIGHT           38
#define UI_ROW_HEIGHT_TWO_LINES 56
#define UI_SEPARATOR_HEIGHT     15
#define UI_DESCRIPTION_HEIGHT   48
#define UI_FOOTER_HEIGHT        40
#define UI_SCREEN_MARGIN        24

/* FUNCTIONS ******************************************************************/

static
LONG
BmpUiRowHeight(
    _In_ PBM_MENU_ITEM Item)
{
    if (Item->Kind == BmItemSeparator)
        return UI_SEPARATOR_HEIGHT;

    return Item->SubText ? UI_ROW_HEIGHT_TWO_LINES : UI_ROW_HEIGHT;
}

static
BOOLEAN
BmpUiSelectable(
    _In_ PBM_MENU_ITEM Item)
{
    return Item->Kind != BmItemSeparator;
}

VOID
BmUiClear(VOID)
{
    if (BlDisplay.Present)
    {
        BlDisplayClear(BM_UI_COLOR_BACKGROUND);
    }
    else if (BlpSystemTable->ConOut)
    {
        BlpSystemTable->ConOut->SetAttribute(BlpSystemTable->ConOut, EFI_LIGHTGRAY | EFI_BACKGROUND_BLACK);
        BlpSystemTable->ConOut->ClearScreen(BlpSystemTable->ConOut);
        BlpSystemTable->ConOut->EnableCursor(BlpSystemTable->ConOut, FALSE);
    }
}

/*
 * Draws Text in lines no wider than Width, at most MaxLines of them.
 * Returns the number of lines used.
 */
static
ULONG
BmpUiDrawWrapped(
    _In_ const BL_FONT *Font,
    _In_ LONG X,
    _In_ LONG Y,
    _In_ LONG Width,
    _In_ LONG LineHeight,
    _In_ ULONG MaxLines,
    _In_z_ PCSTR Text,
    _In_ ULONG Color)
{
    CHAR Line[160];
    ULONG Lines = 0;

    while (*Text && Lines < MaxLines)
    {
        ULONG Length = 0, Fit = 0;

        while (*Text == ' ')
            Text++;

        /* Grow word by word while it fits */
        for (;;)
        {
            ULONG Next = Length;

            while (Text[Next] == ' ')
                Next++;
            while (Text[Next] && Text[Next] != ' ' && Text[Next] != '\n')
                Next++;

            if (Next >= sizeof(Line))
                break;

            RtlCopyMemory(Line, Text, Next);
            Line[Next] = ANSI_NULL;

            if (Fit && BlGfxMeasureText(Font, Line) > Width)
                break;

            Fit = Next;
            Length = Next;
            if (!Text[Next] || Text[Next] == '\n')
                break;
        }

        if (Fit == 0)
            break;

        RtlCopyMemory(Line, Text, Fit);
        Line[Fit] = ANSI_NULL;
        BlGfxDrawText(Font, X, Y + (LONG)Lines * LineHeight, Line, Color);
        Lines++;

        Text += Fit;
        if (*Text == '\n')
            Text++;
    }

    return Lines;
}

VOID
BmUiDrawPanel(
    _In_ PBM_UI_PANEL Panel,
    _In_z_ PCSTR Title,
    _In_opt_z_ PCSTR Subtitle)
{
    /* The panel is the background itself, only its outline is drawn */
    BlGfxFillRect(Panel->X, Panel->Y, Panel->Width, Panel->Height, BM_UI_COLOR_BACKGROUND);
    BlGfxDrawRoundFrame(Panel->X, Panel->Y, Panel->Width, Panel->Height,
                        UI_PANEL_RADIUS, BM_UI_COLOR_OUTLINE);

    BlGfxDrawText(&BlFontTitle, Panel->X + UI_PADDING, Panel->Y + 22, Title, BM_UI_COLOR_TITLE);
    if (Subtitle)
        BlGfxDrawText(&BlFontSmall, Panel->X + UI_PADDING + 1, Panel->Y + 60, Subtitle, BM_UI_COLOR_DIM);

    BlGfxFillRect(Panel->X + UI_PADDING - 6, Panel->Y + UI_HEADER_HEIGHT - 10,
                  Panel->Width - 2 * (UI_PADDING - 6), 1, BM_UI_COLOR_SEPARATOR);
}

VOID
BmUiFlushPanel(
    _In_ PBM_UI_PANEL Panel)
{
    BlDisplayFlush(Panel->X, Panel->Y, Panel->Width, Panel->Height);
}

static
VOID
BmpUiDrawSwitch(
    _In_ LONG X,
    _In_ LONG Y,
    _In_ BOOLEAN On)
{
    /* On: white track, dark knob right. Off: outlined track, grey knob left */
    if (On)
    {
        BlGfxFillRoundRect(X, Y, 40, 20, 10, BM_UI_COLOR_FRAME);
        BlGfxFillRoundRect(X + 22, Y + 2, 16, 16, 8, BM_UI_COLOR_BACKGROUND);
    }
    else
    {
        BlGfxDrawRoundFrame(X, Y, 40, 20, 10, BM_UI_COLOR_DIM);
        BlGfxFillRoundRect(X + 3, Y + 3, 14, 14, 7, BM_UI_COLOR_DIM);
    }
}

static
VOID
BmpUiDrawKeyHint(
    _Inout_ PLONG X,
    _In_ LONG Y,
    _In_z_ PCSTR Key,
    _In_z_ PCSTR Action)
{
    LONG Width = BlGfxMeasureText(&BlFontSmall, Key) + 12;

    /* Key cap, then what it does */
    BlGfxDrawRoundFrame(*X, Y - 2, Width, 20, 5, BM_UI_COLOR_FAINT);
    BlGfxDrawText(&BlFontSmall, *X + 6, Y, Key, BM_UI_COLOR_TEXT);
    *X += Width + 7;
    *X += BlGfxDrawText(&BlFontSmall, *X, Y, Action, BM_UI_COLOR_DIM) + 20;
}

/* "Enter=select  Esc=back" in the footer string becomes key caps */
VOID
BmUiDrawFooter(
    _In_ PBM_UI_PANEL Panel,
    _In_z_ PCSTR Footer)
{
    LONG X = Panel->X + UI_PADDING - 4;
    LONG Y = Panel->Y + Panel->Height - UI_FOOTER_HEIGHT + 10;
    CHAR Key[24], Action[40];

    while (*Footer)
    {
        ULONG Length = 0;

        while (*Footer == ' ')
            Footer++;
        if (!*Footer)
            break;

        while (Footer[Length] && Footer[Length] != '=' && Length < sizeof(Key) - 1)
            Length++;
        RtlCopyMemory(Key, Footer, Length);
        Key[Length] = ANSI_NULL;
        Footer += Length;
        if (*Footer == '=')
            Footer++;

        /* Actions may contain spaces up to the next two-space gap */
        Length = 0;
        while (Footer[Length] && !(Footer[Length] == ' ' && Footer[Length + 1] == ' ') &&
               Length < sizeof(Action) - 1)
        {
            Length++;
        }
        RtlCopyMemory(Action, Footer, Length);
        Action[Length] = ANSI_NULL;
        Footer += Length;

        BmpUiDrawKeyHint(&X, Y, Key, Action);
    }
}

typedef struct _BM_UI_LAYOUT
{
    BM_UI_PANEL Panel;
    LONG ListTop;
    LONG ListHeight;
    ULONG FirstVisible;
} BM_UI_LAYOUT, *PBM_UI_LAYOUT;

static
VOID
BmpUiLayout(
    _In_ PBM_MENU Menu,
    _Inout_ PBM_UI_LAYOUT Layout)
{
    LONG ListHeight = 0, MaxList;
    ULONG Index;

    for (Index = 0; Index < Menu->Count; Index++)
        ListHeight += BmpUiRowHeight(&Menu->Items[Index]);

    Layout->Panel.Width = min(UI_PANEL_WIDTH, (LONG)BlDisplay.Width - 2 * UI_SCREEN_MARGIN);
    MaxList = (LONG)BlDisplay.Height - 2 * UI_SCREEN_MARGIN - UI_HEADER_HEIGHT -
              UI_DESCRIPTION_HEIGHT - UI_FOOTER_HEIGHT - 8;
    Layout->ListHeight = min(ListHeight, max(MaxList, UI_ROW_HEIGHT));

    Layout->Panel.Height = UI_HEADER_HEIGHT + Layout->ListHeight + 8 +
                           UI_DESCRIPTION_HEIGHT + UI_FOOTER_HEIGHT;
    Layout->Panel.X = ((LONG)BlDisplay.Width - Layout->Panel.Width) / 2;
    Layout->Panel.Y = ((LONG)BlDisplay.Height - Layout->Panel.Height) / 2;
    Layout->ListTop = Layout->Panel.Y + UI_HEADER_HEIGHT;

    /* Keep the selection visible when the list scrolls */
    if (Menu->Selected < Layout->FirstVisible)
        Layout->FirstVisible = Menu->Selected;

    for (;;)
    {
        LONG Height = 0;

        for (Index = Layout->FirstVisible; Index <= Menu->Selected && Index < Menu->Count; Index++)
            Height += BmpUiRowHeight(&Menu->Items[Index]);

        if (Height <= Layout->ListHeight || Layout->FirstVisible >= Menu->Selected)
            break;
        Layout->FirstVisible++;
    }
}

static
VOID
BmpUiDrawMenu(
    _In_ PBM_MENU Menu,
    _Inout_ PBM_UI_LAYOUT Layout,
    _In_ ULONG SecondsLeft)
{
    PBM_UI_PANEL Panel = &Layout->Panel;
    LONG Y, Bottom;
    ULONG Index;
    PBM_MENU_ITEM Selected = &Menu->Items[Menu->Selected];

    BmpUiLayout(Menu, Layout);
    BmUiDrawPanel(Panel, Menu->Title, Menu->Subtitle);

    Y = Layout->ListTop;
    Bottom = Layout->ListTop + Layout->ListHeight;

    for (Index = Layout->FirstVisible; Index < Menu->Count; Index++)
    {
        PBM_MENU_ITEM Item = &Menu->Items[Index];
        LONG Height = BmpUiRowHeight(Item);
        BOOLEAN IsSelected = (Index == Menu->Selected);
        ULONG TextColor = IsSelected ? BM_UI_COLOR_TITLE : BM_UI_COLOR_TEXT;
        LONG TextX = Panel->X + UI_PADDING + 8;

        if (Y + Height > Bottom)
            break;

        if (Item->Kind == BmItemSeparator)
        {
            BlGfxFillRect(Panel->X + UI_PADDING + 8, Y + Height / 2,
                          Panel->Width - 2 * (UI_PADDING + 8), 1, BM_UI_COLOR_SEPARATOR);
            Y += Height;
            continue;
        }

        if (IsSelected)
        {
            BlGfxDrawRoundFrame(Panel->X + 16, Y + 2, Panel->Width - 32, Height - 4, UI_ROW_RADIUS, BM_UI_COLOR_FRAME);
        }

        if (Item->SubText)
        {
            BlGfxDrawText(&BlFontItem, TextX, Y + 7, Item->Text, TextColor);
            BlGfxDrawText(&BlFontSmall, TextX + 1, Y + 32, Item->SubText,
                          IsSelected ? BM_UI_COLOR_TEXT : BM_UI_COLOR_DIM);
        }
        else
        {
            BlGfxDrawText(&BlFontItem, TextX, Y + (Height - BlFontItem.Height) / 2, Item->Text, TextColor);
        }

        if (Item->Kind == BmItemToggle && Item->Toggle)
        {
            BmpUiDrawSwitch(Panel->X + Panel->Width - UI_PADDING - 48, Y + (Height - 20) / 2, *Item->Toggle);
        }
        else if (Item->Kind == BmItemValue)
        {
            CHAR Value[56];
            LONG Width;

            RtlStringCbPrintfA(Value, sizeof(Value), IsSelected ? "<  %s  >" : "%s", Item->Value);
            Width = BlGfxMeasureText(&BlFontSmall, Value);
            BlGfxDrawText(&BlFontSmall, Panel->X + Panel->Width - UI_PADDING - 8 - Width,
                          Y + (Height - BlFontSmall.Height) / 2, Value,
                          IsSelected ? BM_UI_COLOR_TITLE : BM_UI_COLOR_DIM);
        }

        Y += Height;
    }

    /* Scroll marks */
    if (Layout->FirstVisible > 0)
        BlGfxDrawText(&BlFontSmall, Panel->X + Panel->Width - UI_PADDING, Layout->ListTop - 8, "^", BM_UI_COLOR_DIM);
    if (Index < Menu->Count)
        BlGfxDrawText(&BlFontSmall, Panel->X + Panel->Width - UI_PADDING, Bottom - 12, "v", BM_UI_COLOR_DIM);

    /* What the selected item does */
    Y = Bottom + 12;
    BlGfxFillRect(Panel->X + UI_PADDING - 6, Y - 6, Panel->Width - 2 * (UI_PADDING - 6), 1, BM_UI_COLOR_SEPARATOR);
    if (Selected->Description)
    {
        BmpUiDrawWrapped(&BlFontSmall, Panel->X + UI_PADDING, Y + 4, Panel->Width - 2 * UI_PADDING,
                         18, 2, Selected->Description, BM_UI_COLOR_DIM);
    }

    if (Menu->Footer)
        BmUiDrawFooter(Panel, Menu->Footer);

    if (SecondsLeft && Menu->TimeoutText)
    {
        CHAR Countdown[96];
        LONG Width;

        RtlStringCbPrintfA(Countdown, sizeof(Countdown), Menu->TimeoutText, SecondsLeft);
        Width = BlGfxMeasureText(&BlFontSmall, Countdown);
        BlGfxDrawText(&BlFontSmall, Panel->X + Panel->Width - UI_PADDING - Width,
                      Panel->Y + Panel->Height - UI_FOOTER_HEIGHT + 10, Countdown, BM_UI_COLOR_TITLE);
    }

    BmUiFlushPanel(Panel);
}

/* Firmware text console: same menu, plainer */
static
VOID
BmpUiTextPrint(
    _In_ ULONG Column,
    _In_ ULONG Row,
    _In_ ULONG Attribute,
    _In_z_ PCSTR Text)
{
    WCHAR Buffer[128];

    BlStringToWide(Buffer, RTL_NUMBER_OF(Buffer), Text);
    BlpSystemTable->ConOut->SetAttribute(BlpSystemTable->ConOut, Attribute);
    BlpSystemTable->ConOut->SetCursorPosition(BlpSystemTable->ConOut, Column, Row);
    BlpSystemTable->ConOut->OutputString(BlpSystemTable->ConOut, Buffer);
}

static
VOID
BmpUiDrawTextMenu(
    _In_ PBM_MENU Menu,
    _In_ ULONG SecondsLeft)
{
    ULONG Index, Row = 2;
    CHAR Line[120];

    if (!BlpSystemTable->ConOut)
        return;

    BlpSystemTable->ConOut->ClearScreen(BlpSystemTable->ConOut);
    BmpUiTextPrint(2, 0, EFI_WHITE | EFI_BACKGROUND_BLACK, Menu->Title);
    if (Menu->Subtitle)
        BmpUiTextPrint(2, 1, EFI_DARKGRAY | EFI_BACKGROUND_BLACK, Menu->Subtitle);

    for (Index = 0; Index < Menu->Count; Index++)
    {
        PBM_MENU_ITEM Item = &Menu->Items[Index];
        BOOLEAN IsSelected = (Index == Menu->Selected);

        Row++;
        if (Item->Kind == BmItemSeparator)
            continue;

        if (Item->Kind == BmItemToggle && Item->Toggle)
            RtlStringCbPrintfA(Line, sizeof(Line), "%s [%c] %s", IsSelected ? ">" : " ", *Item->Toggle ? 'x' : ' ', Item->Text);
        else if (Item->Kind == BmItemValue)
            RtlStringCbPrintfA(Line, sizeof(Line), "%s %s: %s", IsSelected ? ">" : " ", Item->Text, Item->Value);
        else
            RtlStringCbPrintfA(Line, sizeof(Line), "%s %s", IsSelected ? ">" : " ", Item->Text);

        BmpUiTextPrint(2, Row, IsSelected ? (EFI_WHITE | EFI_BACKGROUND_BLUE) : (EFI_LIGHTGRAY | EFI_BACKGROUND_BLACK), Line);
        if (Item->SubText)
            BmpUiTextPrint(6, ++Row, EFI_DARKGRAY | EFI_BACKGROUND_BLACK, Item->SubText);
    }

    if (Menu->Items[Menu->Selected].Description)
        BmpUiTextPrint(2, Row + 2, EFI_DARKGRAY | EFI_BACKGROUND_BLACK, Menu->Items[Menu->Selected].Description);
    if (Menu->Footer)
        BmpUiTextPrint(2, Row + 4, EFI_LIGHTGRAY | EFI_BACKGROUND_BLACK, Menu->Footer);
    if (SecondsLeft && Menu->TimeoutText)
    {
        RtlStringCbPrintfA(Line, sizeof(Line), Menu->TimeoutText, SecondsLeft);
        BmpUiTextPrint(2, Row + 5, EFI_LIGHTGRAY | EFI_BACKGROUND_BLACK, Line);
    }
}

static
VOID
BmpUiMoveSelection(
    _Inout_ PBM_MENU Menu,
    _In_ LONG Step)
{
    ULONG Tries;
    ULONG Index = Menu->Selected;

    for (Tries = 0; Tries < Menu->Count; Tries++)
    {
        Index = (ULONG)(((LONG)Index + Step + (LONG)Menu->Count) % (LONG)Menu->Count);
        if (BmpUiSelectable(&Menu->Items[Index]))
        {
            Menu->Selected = Index;
            return;
        }
    }
}

ULONG
BmUiRunMenu(
    _Inout_ PBM_MENU Menu)
{
    BM_UI_LAYOUT Layout;
    ULONG Deadline = 0, SecondsLeft = 0;
    BL_KEY Key;

    if (Menu->Count == 0)
        return BM_MENU_CANCELLED;

    RtlZeroMemory(&Layout, sizeof(Layout));

    if (Menu->Selected >= Menu->Count || !BmpUiSelectable(&Menu->Items[Menu->Selected]))
    {
        Menu->Selected = 0;
        if (!BmpUiSelectable(&Menu->Items[0]))
            BmpUiMoveSelection(Menu, 1);
    }

    if (Menu->TimeoutSeconds)
    {
        Deadline = BlTimeQueryMilliseconds() + Menu->TimeoutSeconds * 1000;
        SecondsLeft = Menu->TimeoutSeconds;
    }

    BmUiClear();

    for (;;)
    {
        ULONG Wait = MAXULONG;

        if (BlDisplay.Present)
            BmpUiDrawMenu(Menu, &Layout, SecondsLeft);
        else
            BmpUiDrawTextMenu(Menu, SecondsLeft);

        if (Deadline)
        {
            ULONG Now = BlTimeQueryMilliseconds();

            if (Now >= Deadline)
                return BM_MENU_TIMEOUT;

            /* Wake up when the countdown changes */
            Wait = ((Deadline - Now - 1) % 1000) + 1;
        }

        if (!BlInputWaitKey(&Key, Wait))
        {
            if (Deadline)
                SecondsLeft = (Deadline - min(Deadline, BlTimeQueryMilliseconds()) + 999) / 1000;
            continue;
        }

        /* Any key stops the countdown */
        Deadline = 0;
        SecondsLeft = 0;

        switch (Key.ScanCode)
        {
            case BL_KEY_UP:
                BmpUiMoveSelection(Menu, -1);
                continue;

            case BL_KEY_DOWN:
                BmpUiMoveSelection(Menu, 1);
                continue;

            case BL_KEY_HOME:
            case BL_KEY_PAGE_UP:
                Menu->Selected = Menu->Count - 1;
                BmpUiMoveSelection(Menu, 1);
                continue;

            case BL_KEY_END:
            case BL_KEY_PAGE_DOWN:
                Menu->Selected = 0;
                BmpUiMoveSelection(Menu, -1);
                continue;

            case BL_KEY_LEFT:
            case BL_KEY_RIGHT:
                if (Menu->Items[Menu->Selected].Kind == BmItemValue)
                    return Menu->Selected | ((Key.ScanCode == BL_KEY_LEFT) ? BM_MENU_PREVIOUS : BM_MENU_NEXT);
                if (Menu->Items[Menu->Selected].Kind == BmItemToggle && Menu->Items[Menu->Selected].Toggle)
                    *Menu->Items[Menu->Selected].Toggle = (Key.ScanCode == BL_KEY_RIGHT);
                continue;

            case BL_KEY_ESCAPE:
                return BM_MENU_CANCELLED;

            case BL_KEY_F3:
            case BL_KEY_F8:
                if (Menu->ReturnOnF3)
                    return BM_MENU_F3;
                continue;

            default:
                break;
        }

        if (Key.Char == L'\r' || Key.Char == L'\n' || Key.Char == L' ')
        {
            PBM_MENU_ITEM Item = &Menu->Items[Menu->Selected];

            if (Item->Kind == BmItemToggle && Item->Toggle)
            {
                *Item->Toggle = !*Item->Toggle;
                continue;
            }

            if (Key.Char != L' ' || Item->Kind == BmItemValue)
                return Menu->Selected;
        }
    }
}

VOID
BmUiMessage(
    _In_z_ PCSTR Title,
    _In_z_ PCSTR Text,
    _In_ BOOLEAN Error)
{
    BL_KEY Key;

    BlInputFlush();
    BmUiClear();

    if (BlDisplay.Present)
    {
        BM_UI_PANEL Panel;
        ULONG Lines;

        Panel.Width = min(UI_PANEL_WIDTH, (LONG)BlDisplay.Width - 2 * UI_SCREEN_MARGIN);
        Panel.Height = UI_HEADER_HEIGHT + 6 * 20 + UI_FOOTER_HEIGHT + 10;
        Panel.X = ((LONG)BlDisplay.Width - Panel.Width) / 2;
        Panel.Y = ((LONG)BlDisplay.Height - Panel.Height) / 2;

        BmUiDrawPanel(&Panel, Title, NULL);
        Lines = BmpUiDrawWrapped(&BlFontSmall, Panel.X + UI_PADDING, Panel.Y + UI_HEADER_HEIGHT,
                                 Panel.Width - 2 * UI_PADDING, 20, 6, Text,
                                 Error ? BM_UI_COLOR_ERROR : BM_UI_COLOR_TEXT);
        UNREFERENCED_PARAMETER(Lines);
        BmUiDrawFooter(&Panel, "Any key=continue");
        BmUiFlushPanel(&Panel);
    }
    else if (BlpSystemTable->ConOut)
    {
        BmpUiTextPrint(2, 1, EFI_WHITE | EFI_BACKGROUND_BLACK, Title);
        BmpUiTextPrint(2, 3, Error ? (EFI_LIGHTRED | EFI_BACKGROUND_BLACK) : (EFI_LIGHTGRAY | EFI_BACKGROUND_BLACK), Text);
        BmpUiTextPrint(2, 5, EFI_DARKGRAY | EFI_BACKGROUND_BLACK, "Press any key to continue");
    }

    BlInputWaitKey(&Key, MAXULONG);
}

/* EOF */
