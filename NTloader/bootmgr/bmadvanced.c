/*
 * PROJECT:     NocturnalOS Boot Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Boot options screen (F3) and screen resolution picker
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <bm.h>

DBG_DEFAULT_CHANNEL(BOOTMGR);

/* GLOBALS ********************************************************************/

typedef enum _BM_ADVANCED_ID
{
    BmIdStartNormally,
    BmIdSafeMode,
    BmIdSafeModeNetwork,
    BmIdSafeModeCommandPrompt,
    BmIdTextMode,
    BmIdDebug,
    BmIdLastKnownGood,
    BmIdSystem,
    BmIdResolution,
    BmIdConsole,
    BmIdFirmware,
    BmIdRestart,
    BmIdSeparator
} BM_ADVANCED_ID;

#define BM_MAX_MODES    64

/* FUNCTIONS ******************************************************************/

VOID
BmFormatResolution(
    _Out_writes_(Size) PSTR Buffer,
    _In_ ULONG Size)
{
    if (!BlDisplay.Present)
    {
        RtlStringCchCopyA(Buffer, Size, "Text mode");
        return;
    }

    if (BlDisplayGetSavedPreference() == BL_VIDEO_MODE_AUTOMATIC)
        RtlStringCchPrintfA(Buffer, Size, "Automatic, %lu x %lu", BlDisplay.Width, BlDisplay.Height);
    else
        RtlStringCchPrintfA(Buffer, Size, "%lu x %lu", BlDisplay.Width, BlDisplay.Height);
}

/*
 * The list of what the display can do; the choice is remembered in NVRAM
 * and used by the boot manager, the OS loader and the kernel's boot screen.
 */
BOOLEAN
BmChooseResolution(VOID)
{
    BM_MENU_ITEM Items[BM_MAX_MODES + 1];
    ULONG Modes[BM_MAX_MODES + 1];
    ULONG Count = 0, ModeCount, Mode, Index, Choice;
    ULONG Preference = BlDisplayGetSavedPreference();
    BM_MENU Menu;

    if (!BlDisplay.Present)
        return FALSE;

    RtlZeroMemory(Items, sizeof(Items));

    Items[0].Kind = BmItemAction;
    Items[0].Text = "Automatic";
    Items[0].Description = "The largest mode up to 1920 x 1080 in the screen's own aspect ratio. "
                           "Right for almost every screen.";
    Modes[0] = BL_VIDEO_MODE_AUTOMATIC;
    Count = 1;

    ModeCount = BlDisplayGetModeCount();
    for (Mode = 0; Mode < ModeCount && Count < RTL_NUMBER_OF(Items); Mode++)
    {
        ULONG Width, Height;
        BOOLEAN Duplicate = FALSE;

        if (!BlDisplayQueryMode(Mode, &Width, &Height) || Width < 640 || Height < 480)
            continue;

        /* Firmware lists some sizes twice */
        for (Index = 1; Index < Count; Index++)
        {
            if (Modes[Index] == ((Width << 16) | Height))
                Duplicate = TRUE;
        }
        if (Duplicate)
            continue;

        Modes[Count] = (Width << 16) | Height;
        Items[Count].Kind = BmItemAction;
        RtlStringCbPrintfA(Items[Count].Value, sizeof(Items[Count].Value), "%lu x %lu", Width, Height);
        Items[Count].Text = Items[Count].Value;
        Items[Count].Description = "Used from the next screen on and remembered for future boots.";
        Count++;
    }

    RtlZeroMemory(&Menu, sizeof(Menu));
    Menu.Title = "Screen resolution";
    Menu.Subtitle = "Boot screens and the kernel use this mode until a display driver starts";
    Menu.Items = Items;
    Menu.Count = Count;
    Menu.Footer = "Up/Down=move  Enter=use  Esc=back";

    for (Index = 0; Index < Count; Index++)
    {
        if (Modes[Index] == Preference)
            Menu.Selected = Index;
    }

    Choice = BmUiRunMenu(&Menu);
    if (Choice >= Count)
        return FALSE;

    if (Modes[Choice] == Preference)
        return FALSE;

    BlDisplaySavePreference(Modes[Choice]);

    /* Switch now so the user sees the result; automatic takes effect at next start */
    if (Modes[Choice] != BL_VIDEO_MODE_AUTOMATIC)
    {
        for (Mode = 0; Mode < ModeCount; Mode++)
        {
            ULONG Width, Height;

            if (BlDisplayQueryMode(Mode, &Width, &Height) &&
                ((Width << 16) | Height) == Modes[Choice])
            {
                BlDisplaySetMode(Mode);
                break;
            }
        }
    }

    return TRUE;
}

static
VOID
BmpAddItem(
    _Inout_ PBM_MENU_ITEM Items,
    _Inout_ PULONG Count,
    _In_ BM_ITEM_KIND Kind,
    _In_ ULONG Id,
    _In_opt_z_ PCSTR Text,
    _In_opt_z_ PCSTR Description,
    _In_opt_ PBOOLEAN Toggle)
{
    PBM_MENU_ITEM Item = &Items[(*Count)++];

    RtlZeroMemory(Item, sizeof(*Item));
    Item->Kind = Kind;
    Item->Id = Id;
    Item->Text = Text;
    Item->Description = Description;
    Item->Toggle = Toggle;
}

BM_ADVANCED_RESULT
BmAdvancedOptions(
    _Inout_ PBM_INSTALLATION *Installation,
    _Inout_ PBM_BOOT_OPTIONS Options)
{
    BM_MENU_ITEM Items[16];
    BM_MENU Menu;
    CHAR Subtitle[160];
    ULONG Count, Choice, Index, SystemIndex = 0;
    BOOLEAN FirmwareUi = BlFwCanBootToFirmwareUi();

    RtlZeroMemory(&Menu, sizeof(Menu));

    for (;;)
    {
        PBM_MENU_ITEM Item;

        Count = 0;
        BmpAddItem(Items, &Count, BmItemAction, BmIdStartNormally, "Start normally",
                   "Boot with the switches below. Without changes this is a regular start.", NULL);
        BmpAddItem(Items, &Count, BmItemAction, BmIdSafeMode, "Safe mode",
                   "Only essential drivers and services, basic display. For fixing a system "
                   "that does not start any more.", NULL);
        BmpAddItem(Items, &Count, BmItemAction, BmIdSafeModeNetwork, "Safe mode with networking",
                   "Safe mode plus the network drivers and services.", NULL);
        BmpAddItem(Items, &Count, BmItemAction, BmIdSafeModeCommandPrompt, "Safe mode with command prompt",
                   "Safe mode with a command prompt instead of the desktop.", NULL);

        BmpAddItem(Items, &Count, BmItemSeparator, BmIdSeparator, NULL, NULL, NULL);

        BmpAddItem(Items, &Count, BmItemToggle, BmIdTextMode, "Text mode boot",
                   "No splash: the loader and the kernel list every file and driver they load.",
                   &Options->TextMode);
        BmpAddItem(Items, &Count, BmItemToggle, BmIdDebug, "Debugging mode",
                   "Kernel debugger on COM1 at 115200 baud.", &Options->Debug);
        BmpAddItem(Items, &Count, BmItemToggle, BmIdLastKnownGood, "Last known good configuration",
                   "Drivers and settings from the last start that reached the desktop.",
                   &Options->LastKnownGood);

        BmpAddItem(Items, &Count, BmItemSeparator, BmIdSeparator, NULL, NULL, NULL);

        if (BmGetInstallationCount() > 1)
        {
            Item = &Items[Count];
            BmpAddItem(Items, &Count, BmItemValue, BmIdSystem, "System",
                       (*Installation)->Location, NULL);
            RtlStringCbCopyA(Item->Value, sizeof(Item->Value), (*Installation)->Name);
        }

        if (BlDisplay.Present)
        {
            Item = &Items[Count];
            BmpAddItem(Items, &Count, BmItemValue, BmIdResolution, "Screen resolution",
                       "Resolution of the boot screens, kept until a display driver takes over.",
                       NULL);
            BmFormatResolution(Item->Value, sizeof(Item->Value));
        }

        BmpAddItem(Items, &Count, BmItemAction, BmIdConsole, "Boot console",
                   "Type kernel options by hand. 'help' lists the commands, "
                   "'options' everything the kernel understands.", NULL);
        if (FirmwareUi)
        {
            BmpAddItem(Items, &Count, BmItemAction, BmIdFirmware, "UEFI firmware settings",
                       "Restart straight into the firmware setup.", NULL);
        }
        BmpAddItem(Items, &Count, BmItemAction, BmIdRestart, "Restart", "Restart the computer.", NULL);

        RtlStringCbPrintfA(Subtitle, sizeof(Subtitle), "%s  -  %s",
                           (*Installation)->Name, (*Installation)->Location);

        Menu.Title = "Boot options";
        Menu.Subtitle = Subtitle;
        Menu.Items = Items;
        Menu.Count = Count;
        Menu.Footer = "Up/Down=move  Enter=select  Esc=back";

        Choice = BmUiRunMenu(&Menu);
        if (Choice == BM_MENU_CANCELLED)
            return BmAdvancedBack;
        if ((Choice & BM_MENU_INDEX_MASK) >= Count)
            continue;

        Item = &Items[Choice & BM_MENU_INDEX_MASK];
        switch (Item->Id)
        {
            case BmIdStartNormally:
                Options->SafeMode = BmSafeModeNone;
                return BmAdvancedBoot;

            case BmIdSafeMode:
                Options->SafeMode = BmSafeModeMinimal;
                return BmAdvancedBoot;

            case BmIdSafeModeNetwork:
                Options->SafeMode = BmSafeModeNetwork;
                return BmAdvancedBoot;

            case BmIdSafeModeCommandPrompt:
                Options->SafeMode = BmSafeModeCommandPrompt;
                return BmAdvancedBoot;

            case BmIdSystem:
            {
                ULONG Total = BmGetInstallationCount();

                for (Index = 0; Index < Total; Index++)
                {
                    if (BmGetInstallationByIndex(Index) == *Installation)
                        SystemIndex = Index;
                }

                if (Choice & BM_MENU_PREVIOUS)
                    SystemIndex = (SystemIndex + Total - 1) % Total;
                else
                    SystemIndex = (SystemIndex + 1) % Total;

                *Installation = BmGetInstallationByIndex(SystemIndex);
                break;
            }

            case BmIdResolution:
                BmChooseResolution();
                break;

            case BmIdConsole:
                if (BmBootConsole(Installation, Options))
                    return BmAdvancedBoot;
                break;

            case BmIdFirmware:
                if (NT_SUCCESS(BlFwRequestBootToFirmwareUi()))
                    BlFwResetSystem(EfiResetCold);
                BmUiMessage("UEFI firmware settings", "The firmware refused the request.", TRUE);
                break;

            case BmIdRestart:
                BlFwResetSystem(EfiResetCold);

            default:
                break;
        }
    }
}

/* EOF */
