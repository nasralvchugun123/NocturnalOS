/*
 * PROJECT:     NocturnalOS Boot Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Boot console: kernel options and diagnostics by hand
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <bm.h>

DBG_DEFAULT_CHANNEL(BOOTMGR);

/* GLOBALS ********************************************************************/

#define CON_MAX_LINES       256
#define CON_LINE_LENGTH     128
#define CON_INPUT_LENGTH    200
#define CON_HISTORY         8
#define CON_LINE_HEIGHT     19
#define CON_INPUT_HEIGHT    40
#define CON_FOOTER_HEIGHT   40
#define CON_HEADER_HEIGHT   96
#define CON_COLUMN_X        330

typedef struct _BM_CONSOLE_LINE
{
    ULONG Color;
    CHAR Text[CON_LINE_LENGTH];
} BM_CONSOLE_LINE;

static BM_CONSOLE_LINE BmpLines[CON_MAX_LINES];
static ULONG BmpLineCount;
static ULONG BmpLineHead;
static CHAR BmpHistory[CON_HISTORY][CON_INPUT_LENGTH];
static ULONG BmpHistoryCount;

static BM_UI_PANEL BmpPanel;
static PBM_INSTALLATION BmpInstallation;
static PBM_BOOT_OPTIONS BmpOptions;

/* FUNCTIONS ******************************************************************/

static
VOID
BmpConsoleAddLine(
    _In_z_ PCSTR Text,
    _In_ ULONG Color)
{
    BM_CONSOLE_LINE *Line = &BmpLines[(BmpLineHead + BmpLineCount) % CON_MAX_LINES];

    RtlStringCbCopyA(Line->Text, sizeof(Line->Text), Text);
    Line->Color = Color;

    if (BmpLineCount < CON_MAX_LINES)
        BmpLineCount++;
    else
        BmpLineHead = (BmpLineHead + 1) % CON_MAX_LINES;

    if (!BlDisplay.Present && BlpSystemTable->ConOut)
    {
        WCHAR Wide[CON_LINE_LENGTH + 2];

        BlStringToWide(Wide, CON_LINE_LENGTH, Text);
        BlpSystemTable->ConOut->OutputString(BlpSystemTable->ConOut, Wide);
        BlpSystemTable->ConOut->OutputString(BlpSystemTable->ConOut, L"\r\n");
    }
}

static
VOID
__cdecl
BmpConsolePrint(
    _In_ ULONG Color,
    _In_z_ _Printf_format_string_ PCSTR Format,
    ...)
{
    CHAR Buffer[512];
    PSTR Line, Next;
    va_list Args;

    va_start(Args, Format);
    _vsnprintf(Buffer, sizeof(Buffer) - 1, Format, Args);
    va_end(Args);
    Buffer[sizeof(Buffer) - 1] = ANSI_NULL;

    for (Line = Buffer; Line; Line = Next)
    {
        Next = strchr(Line, '\n');
        if (Next)
            *Next++ = ANSI_NULL;
        BmpConsoleAddLine(Line, Color);
    }
}

static
VOID
BmpConsoleLayout(VOID)
{
    BmpPanel.Width = min(940, (LONG)BlDisplay.Width - 48);
    BmpPanel.Height = min(660, (LONG)BlDisplay.Height - 48);
    BmpPanel.X = ((LONG)BlDisplay.Width - BmpPanel.Width) / 2;
    BmpPanel.Y = ((LONG)BlDisplay.Height - BmpPanel.Height) / 2;
}

static
VOID
BmpConsoleDraw(
    _In_z_ PCSTR Input,
    _In_ BOOLEAN Caret)
{
    CHAR Subtitle[200];
    LONG Top, Bottom, Y, InputY, Width;
    ULONG Visible, First, Index;

    if (!BlDisplay.Present)
        return;

    RtlStringCbPrintfA(Subtitle, sizeof(Subtitle), "%s   |   options: %s",
                       BmpInstallation->Name,
                       BmpOptions->Custom[0] ? BmpOptions->Custom : "none");
    BmUiDrawPanel(&BmpPanel, "Boot console", Subtitle);

    /* Output, newest at the bottom */
    Top = BmpPanel.Y + CON_HEADER_HEIGHT;
    Bottom = BmpPanel.Y + BmpPanel.Height - CON_FOOTER_HEIGHT - CON_INPUT_HEIGHT - 10;
    Visible = (ULONG)max((Bottom - Top) / CON_LINE_HEIGHT, 1);
    First = (BmpLineCount > Visible) ? BmpLineCount - Visible : 0;

    for (Index = First, Y = Top; Index < BmpLineCount; Index++, Y += CON_LINE_HEIGHT)
    {
        BM_CONSOLE_LINE *Line = &BmpLines[(BmpLineHead + Index) % CON_MAX_LINES];
        CHAR Column[CON_LINE_LENGTH];
        PCSTR Tab = strchr(Line->Text, '\t');

        /* "left\tright": the right part starts at a fixed column */
        if (Tab)
        {
            RtlStringCbCopyNA(Column, sizeof(Column), Line->Text, (SIZE_T)(Tab - Line->Text));
            BlGfxDrawText(&BlFontSmall, BmpPanel.X + 32, Y, Column, Line->Color);
            BlGfxDrawText(&BlFontSmall, BmpPanel.X + 32 + CON_COLUMN_X, Y, Tab + 1,
                          (Line->Color == BM_UI_COLOR_TEXT) ? BM_UI_COLOR_DIM : Line->Color);
        }
        else
        {
            BlGfxDrawText(&BlFontSmall, BmpPanel.X + 32, Y, Line->Text, Line->Color);
        }
    }

    /* Input field */
    InputY = BmpPanel.Y + BmpPanel.Height - CON_FOOTER_HEIGHT - CON_INPUT_HEIGHT;
    BlGfxDrawRoundFrame(BmpPanel.X + 20, InputY, BmpPanel.Width - 40, CON_INPUT_HEIGHT - 6, 9, BM_UI_COLOR_FRAME);
    BlGfxDrawText(&BlFontItem, BmpPanel.X + 34, InputY + 6, ">", BM_UI_COLOR_TITLE);

    Width = BlGfxDrawText(&BlFontSmall, BmpPanel.X + 58, InputY + 10, Input, BM_UI_COLOR_TITLE);
    if (Caret)
        BlGfxFillRect(BmpPanel.X + 59 + Width, InputY + 8, 2, 19, BM_UI_COLOR_FRAME);

    BmUiDrawFooter(&BmpPanel, "Enter=run  Up=last command  Tab=complete  Esc=back");
    BmUiFlushPanel(&BmpPanel);
}

static
VOID
BmpConsoleHelp(VOID)
{
    static const PCSTR Help[] =
    {
        "boot [options]\tstart the system, with these options added",
        "set <options>\tadd options for the next start",
        "reset\tforget the options typed so far",
        "show\tthe complete option line the kernel will get",
        "options\tevery option the kernel understands",
        "list\tthe systems found on this computer",
        "use <number>\tstart that system instead",
        "devices\tdisks, partitions and their ARC names",
        "mode [WxH|auto]\tshow or change the screen resolution",
        "firmware\trestart into the UEFI firmware settings",
        "reboot\trestart the computer",
        "clear\tclear this console",
        "exit\tback to the boot options",
    };
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(Help); Index++)
        BmpConsoleAddLine(Help[Index], BM_UI_COLOR_TEXT);
}

static
VOID
BmpConsoleListOptions(VOID)
{
    ULONG Index;

    for (Index = 0; Index < BmKernelOptionCount; Index++)
    {
        const BM_KERNEL_OPTION *Option = &BmKernelOptions[Index];
        CHAR Name[64];

        if (Option->Values)
        {
            RtlStringCbPrintfA(Name, sizeof(Name), "%s%c%s", Option->Name, Option->Separator,
                               (Option->Values[0] == '#') ? "<n>" :
                               (Option->Values[0] == '*') ? "<file>" : Option->Values);
        }
        else
        {
            RtlStringCbCopyA(Name, sizeof(Name), Option->Name);
        }

        BmpConsolePrint(BM_UI_COLOR_TEXT, "%s\t%s", Name, Option->Summary);
    }
}

static
VOID
BmpConsoleListSystems(VOID)
{
    ULONG Index, Count = BmGetInstallationCount();

    for (Index = 0; Index < Count; Index++)
    {
        PBM_INSTALLATION Installation = BmGetInstallationByIndex(Index);

        BmpConsolePrint(Installation == BmpInstallation ? BM_UI_COLOR_TITLE : BM_UI_COLOR_TEXT,
                        "%c %lu  %s\t%s", Installation == BmpInstallation ? '*' : ' ',
                        Index + 1, Installation->Name, Installation->Location);
    }
}

static
VOID
BmpConsoleListDevices(VOID)
{
    PLIST_ENTRY Entry;

    for (Entry = BlDeviceGetList()->Flink; Entry != BlDeviceGetList(); Entry = Entry->Flink)
    {
        PBL_BLOCK_DEVICE Device = CONTAINING_RECORD(Entry, BL_BLOCK_DEVICE, ListEntry);
        static const PCSTR Kinds[] = { "disk", "partition", "cd/dvd", "boot image" };
        ULONGLONG Megabytes = (Device->BlockCount * Device->BlockSize) >> 20;

        BmpConsolePrint(BM_UI_COLOR_TEXT, "%s\t%s, %I64u MB%s%s%s",
                        Device->ArcName,
                        Kinds[Device->Kind],
                        Megabytes,
                        Device->Usb ? "  usb" : "",
                        Device->Removable ? "  removable" : "",
                        Device->IsGpt ? "  gpt" : "");
    }
}

static
VOID
BmpConsoleMode(
    _In_z_ PCSTR Argument)
{
    ULONG Mode, Count = BlDisplayGetModeCount();
    ULONG Width, Height, WantWidth = 0, WantHeight = 0;
    CHAR Line[CON_LINE_LENGTH];

    if (!BlDisplay.Present)
    {
        BmpConsoleAddLine("No graphics output on this machine", BM_UI_COLOR_ERROR);
        return;
    }

    if (!*Argument)
    {
        BmFormatResolution(Line, sizeof(Line));
        BmpConsolePrint(BM_UI_COLOR_TEXT, "Current: %s", Line);

        Line[0] = ANSI_NULL;
        for (Mode = 0; Mode < Count; Mode++)
        {
            CHAR Item[24];

            if (!BlDisplayQueryMode(Mode, &Width, &Height))
                continue;
            RtlStringCbPrintfA(Item, sizeof(Item), "%lux%lu ", Width, Height);
            if (strlen(Line) + strlen(Item) >= 100)
            {
                BmpConsoleAddLine(Line, BM_UI_COLOR_DIM);
                Line[0] = ANSI_NULL;
            }
            RtlStringCbCatA(Line, sizeof(Line), Item);
        }
        if (Line[0])
            BmpConsoleAddLine(Line, BM_UI_COLOR_DIM);
        return;
    }

    if (_stricmp(Argument, "auto") == 0)
    {
        BlDisplaySavePreference(BL_VIDEO_MODE_AUTOMATIC);
        BmpConsoleAddLine("Automatic resolution from the next start on", BM_UI_COLOR_OK);
        return;
    }

    WantWidth = strtoul(Argument, (char **)&Argument, 10);
    if (*Argument == 'x' || *Argument == 'X')
        WantHeight = strtoul(Argument + 1, NULL, 10);

    for (Mode = 0; Mode < Count; Mode++)
    {
        if (BlDisplayQueryMode(Mode, &Width, &Height) && Width == WantWidth && Height == WantHeight)
        {
            BlDisplaySavePreference((Width << 16) | Height);
            BlDisplaySetMode(Mode);
            BmUiClear();
            BmpConsoleLayout();
            BmpConsolePrint(BM_UI_COLOR_OK, "Switched to %lu x %lu, remembered for next starts", Width, Height);
            return;
        }
    }

    BmpConsoleAddLine("No such mode, 'mode' lists them", BM_UI_COLOR_ERROR);
}

/* Returns TRUE when the user asked to boot */
static
BOOLEAN
BmpConsoleExecute(
    _In_z_ PSTR Line,
    _Out_ PBOOLEAN Exit)
{
    CHAR Error[128];
    PSTR Argument;

    *Exit = FALSE;

    while (*Line == ' ')
        Line++;
    if (!*Line)
        return FALSE;

    for (Argument = Line; *Argument && *Argument != ' '; Argument++);
    if (*Argument)
        *Argument++ = ANSI_NULL;
    while (*Argument == ' ')
        Argument++;

    if (!_stricmp(Line, "help") || !strcmp(Line, "?"))
    {
        BmpConsoleHelp();
    }
    else if (!_stricmp(Line, "boot") || !_stricmp(Line, "set"))
    {
        BM_BOOT_OPTIONS Trial = *BmpOptions;

        if (!NT_SUCCESS(BmParseOptions(Argument, &Trial, Error, sizeof(Error))))
        {
            BmpConsoleAddLine(Error, BM_UI_COLOR_ERROR);
            return FALSE;
        }

        *BmpOptions = Trial;
        if (!_stricmp(Line, "boot"))
            return TRUE;

        BmpConsolePrint(BM_UI_COLOR_OK, "Options: %s", BmpOptions->Custom[0] ? BmpOptions->Custom : "none");
    }
    else if (!_stricmp(Line, "reset"))
    {
        BmpOptions->Custom[0] = ANSI_NULL;
        BmpOptions->SafeMode = BmSafeModeNone;
        BmpOptions->TextMode = FALSE;
        BmpOptions->Debug = FALSE;
        BmpOptions->LastKnownGood = FALSE;
        BmpConsoleAddLine("All options cleared", BM_UI_COLOR_OK);
    }
    else if (!_stricmp(Line, "show"))
    {
        CHAR Options[BL_OSL_OPTIONS_LENGTH];

        BmBuildLoadOptions(BmpInstallation, BmpOptions, BmOptionsWantSplash(BmpOptions),
                           Options, sizeof(Options));
        BmpConsolePrint(BM_UI_COLOR_TEXT, "%s%s", BmpInstallation->SystemRoot, "System32\\ntoskrnl.exe");
        BmpConsolePrint(BM_UI_COLOR_TITLE, "  %s", Options[0] ? Options : "(no options)");
    }
    else if (!_stricmp(Line, "options"))
    {
        BmpConsoleListOptions();
    }
    else if (!_stricmp(Line, "list"))
    {
        BmpConsoleListSystems();
    }
    else if (!_stricmp(Line, "use"))
    {
        ULONG Number = strtoul(Argument, NULL, 10);
        PBM_INSTALLATION Installation = Number ? BmGetInstallationByIndex(Number - 1) : NULL;

        if (!Installation)
        {
            BmpConsoleAddLine("No such system, 'list' shows them", BM_UI_COLOR_ERROR);
            return FALSE;
        }

        BmpInstallation = Installation;
        BmpConsolePrint(BM_UI_COLOR_OK, "Will start %s (%s)", Installation->Name, Installation->Location);
    }
    else if (!_stricmp(Line, "devices"))
    {
        BmpConsoleListDevices();
    }
    else if (!_stricmp(Line, "mode"))
    {
        BmpConsoleMode(Argument);
    }
    else if (!_stricmp(Line, "firmware"))
    {
        if (!BlFwCanBootToFirmwareUi() || !NT_SUCCESS(BlFwRequestBootToFirmwareUi()))
            BmpConsoleAddLine("This firmware cannot be asked to open its settings", BM_UI_COLOR_ERROR);
        else
            BlFwResetSystem(EfiResetCold);
    }
    else if (!_stricmp(Line, "reboot"))
    {
        BlFwResetSystem(EfiResetCold);
    }
    else if (!_stricmp(Line, "clear") || !_stricmp(Line, "cls"))
    {
        BmpLineCount = 0;
        BmpLineHead = 0;
    }
    else if (!_stricmp(Line, "exit") || !_stricmp(Line, "back"))
    {
        *Exit = TRUE;
    }
    else
    {
        BmpConsolePrint(BM_UI_COLOR_ERROR, "Unknown command '%s', type 'help'", Line);
    }

    return FALSE;
}

/* Complete the command or option name under the cursor */
static
VOID
BmpConsoleComplete(
    _Inout_updates_z_(Size) PSTR Input,
    _In_ ULONG Size)
{
    static const PCSTR Commands[] =
    {
        "boot", "set", "reset", "show", "options", "list", "use", "devices",
        "mode", "firmware", "reboot", "clear", "exit", "help"
    };
    PSTR Word = strrchr(Input, ' ');
    PCSTR Match = NULL;
    SIZE_T Length;
    ULONG Index, Matches = 0;

    Word = Word ? Word + 1 : Input;
    Length = strlen(Word);
    if (Length == 0)
        return;

    if (Word == Input)
    {
        for (Index = 0; Index < RTL_NUMBER_OF(Commands); Index++)
        {
            if (!_strnicmp(Commands[Index], Word, Length))
            {
                Match = Commands[Index];
                Matches++;
            }
        }
    }
    else
    {
        for (Index = 0; Index < BmKernelOptionCount; Index++)
        {
            if (!_strnicmp(BmKernelOptions[Index].Name, Word, Length))
            {
                Match = BmKernelOptions[Index].Name;
                Matches++;
            }
        }
    }

    if (Matches == 1)
    {
        *Word = ANSI_NULL;
        RtlStringCchCatA(Input, Size, Match);
        if (Word == Input)
            RtlStringCchCatA(Input, Size, " ");
    }
}

BOOLEAN
BmBootConsole(
    _Inout_ PBM_INSTALLATION *Installation,
    _Inout_ PBM_BOOT_OPTIONS Options)
{
    CHAR Input[CON_INPUT_LENGTH];
    ULONG Length = 0, HistoryIndex = 0;
    BOOLEAN Caret = TRUE, Exit;
    BL_KEY Key;

    BmpInstallation = *Installation;
    BmpOptions = Options;
    Input[0] = ANSI_NULL;

    BmUiClear();
    if (BlDisplay.Present)
        BmpConsoleLayout();

    if (BmpLineCount == 0)
    {
        BmpConsoleAddLine("NocturnalOS boot console. 'help' lists the commands.", BM_UI_COLOR_DIM);
        BmpConsoleAddLine("Example:  boot safeboot:minimal sos", BM_UI_COLOR_DIM);
    }

    for (;;)
    {
        if (BlDisplay.Present)
        {
            BmpConsoleDraw(Input, Caret);
        }
        else if (BlpSystemTable->ConOut)
        {
            WCHAR Wide[CON_INPUT_LENGTH + 8];

            BlpSystemTable->ConOut->OutputString(BlpSystemTable->ConOut, L"\rntl> ");
            BlStringToWide(Wide, CON_INPUT_LENGTH, Input);
            BlpSystemTable->ConOut->OutputString(BlpSystemTable->ConOut, Wide);
            BlpSystemTable->ConOut->OutputString(BlpSystemTable->ConOut, L" \b");
        }

        /* Blink the caret twice a second while waiting */
        if (!BlInputWaitKey(&Key, 530))
        {
            Caret = !Caret;
            continue;
        }
        Caret = TRUE;

        if (Key.ScanCode == BL_KEY_ESCAPE)
        {
            *Installation = BmpInstallation;
            return FALSE;
        }

        if (Key.ScanCode == BL_KEY_UP || Key.ScanCode == BL_KEY_DOWN)
        {
            if (BmpHistoryCount)
            {
                if (Key.ScanCode == BL_KEY_UP && HistoryIndex < BmpHistoryCount)
                    HistoryIndex++;
                else if (Key.ScanCode == BL_KEY_DOWN && HistoryIndex > 0)
                    HistoryIndex--;

                if (HistoryIndex)
                    RtlStringCbCopyA(Input, sizeof(Input), BmpHistory[(BmpHistoryCount - HistoryIndex) % CON_HISTORY]);
                else
                    Input[0] = ANSI_NULL;
                Length = (ULONG)strlen(Input);
            }
            continue;
        }

        if (Key.Char == L'\t')
        {
            BmpConsoleComplete(Input, sizeof(Input));
            Length = (ULONG)strlen(Input);
            continue;
        }

        if (Key.Char == L'\b')
        {
            if (Length)
                Input[--Length] = ANSI_NULL;
            continue;
        }

        if (Key.Char == L'\r' || Key.Char == L'\n')
        {
            CHAR Echo[CON_INPUT_LENGTH + 4];
            BOOLEAN Boot;

            RtlStringCbPrintfA(Echo, sizeof(Echo), "> %s", Input);
            if (!BlDisplay.Present && BlpSystemTable->ConOut)
                BlpSystemTable->ConOut->OutputString(BlpSystemTable->ConOut, L"\r\n");
            else
                BmpConsoleAddLine(Echo, BM_UI_COLOR_TITLE);

            if (Length)
            {
                RtlStringCbCopyA(BmpHistory[BmpHistoryCount % CON_HISTORY], sizeof(BmpHistory[0]), Input);
                BmpHistoryCount++;
            }

            Boot = BmpConsoleExecute(Input, &Exit);
            Input[0] = ANSI_NULL;
            Length = 0;
            HistoryIndex = 0;

            if (Boot || Exit)
            {
                *Installation = BmpInstallation;
                return Boot;
            }
            continue;
        }

        if (Key.Char >= 0x20 && Key.Char < 0x7F && Length < sizeof(Input) - 1)
        {
            Input[Length++] = (CHAR)Key.Char;
            Input[Length] = ANSI_NULL;
        }
    }
}

/* EOF */
