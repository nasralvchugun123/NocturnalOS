/*
 * PROJECT:     NocturnalOS Boot Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Boot manager entry point and boot flow
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <bm.h>

DBG_DEFAULT_CHANNEL(BOOTMGR);

/* GLOBALS ********************************************************************/

/* How long the boot options key is waited for, counted from our start */
#define BM_KEY_WINDOW_MS        600

/* Several systems: how long the choice is shown */
#define BM_CHOICE_TIMEOUT       5

#define BM_HINT_TEXT            "Press F3 for boot options"

/* FUNCTIONS ******************************************************************/

/*
 * The splash is drawn whole at once: no animation, so it looks the same
 * on every machine and costs nothing. Keys pressed before (held down from
 * power on) are in the firmware's buffer and count too.
 */
static
BOOLEAN
BmpRunIntro(
    _In_ ULONG StartMs)
{
    BL_KEY Key;
    BOOLEAN Pressed = FALSE;

    if (BlSplashIsActive())
    {
        BlSplashDraw(256, 256, 0, 256);
        BlSplashSetHint(BM_HINT_TEXT, 255);
    }
    else
    {
        BlConsoleWrite(BM_HINT_TEXT "\n");
    }

    for (;;)
    {
        ULONG Elapsed = BlTimeQueryMilliseconds() - StartMs;

        if (Elapsed >= BM_KEY_WINDOW_MS)
            break;

        /* The processor sleeps in the firmware until a key or the deadline */
        if (BlInputWaitKey(&Key, BM_KEY_WINDOW_MS - Elapsed) &&
            (Key.ScanCode == BL_KEY_F3 || Key.ScanCode == BL_KEY_F8))
        {
            Pressed = TRUE;
            break;
        }
    }

    BlSplashSetHint(NULL, 0);
    return Pressed;
}
/* Several systems: pick one, F3 for its options */
static
ULONG
BmpChooseSystem(
    _Inout_ PBM_INSTALLATION *Installation,
    _In_ BOOLEAN UseTimeout)
{
    BM_MENU_ITEM Items[16];
    BM_MENU Menu;
    ULONG Count = min(BmGetInstallationCount(), RTL_NUMBER_OF(Items));
    ULONG Index, Choice;

    RtlZeroMemory(Items, sizeof(Items));
    RtlZeroMemory(&Menu, sizeof(Menu));

    for (Index = 0; Index < Count; Index++)
    {
        PBM_INSTALLATION Candidate = BmGetInstallationByIndex(Index);

        Items[Index].Kind = BmItemAction;
        Items[Index].Text = Candidate->Name;
        Items[Index].SubText = Candidate->Location;
        Items[Index].Description = Candidate->InstallMedia ?
            "Boot media: starts the live system and setup, nothing on the disks changes until you install." :
            "Installed system.";

        if (Candidate == *Installation)
            Menu.Selected = Index;
    }

    Menu.Title = "Choose a system";
    Menu.Subtitle = "NocturnalOS Boot Manager";
    Menu.Items = Items;
    Menu.Count = Count;
    Menu.Footer = "Up/Down=move  Enter=start  F3=options";
    Menu.TimeoutSeconds = UseTimeout ? BM_CHOICE_TIMEOUT : 0;
    Menu.TimeoutText = "Starting in %lu s";
    Menu.ReturnOnF3 = TRUE;

    Choice = BmUiRunMenu(&Menu);

    if (Choice == BM_MENU_TIMEOUT)
        return Choice;

    *Installation = BmGetInstallationByIndex(Menu.Selected);
    return Choice;
}

static
VOID
BmpNothingFound(VOID)
{
    BM_MENU_ITEM Items[3];
    BM_MENU Menu;
    ULONG Count = 0, Choice;
    BOOLEAN FirmwareUi = BlFwCanBootToFirmwareUi();

    RtlZeroMemory(Items, sizeof(Items));
    RtlZeroMemory(&Menu, sizeof(Menu));

    Items[Count].Kind = BmItemAction;
    Items[Count].Text = "Search again";
    Items[Count++].Description = "Look at all disks once more, after plugging in a drive.";
    if (FirmwareUi)
    {
        Items[Count].Kind = BmItemAction;
        Items[Count].Text = "UEFI firmware settings";
        Items[Count++].Description = "Check the storage mode (AHCI/RAID/NVMe) and the boot order.";
    }
    Items[Count].Kind = BmItemAction;
    Items[Count].Text = "Restart";
    Items[Count++].Description = "Restart the computer.";

    Menu.Title = "No system found";
    Menu.Subtitle = "No disk holds \\ReactOS\\System32\\ntoskrnl.exe with its winload.efi";
    Menu.Items = Items;
    Menu.Count = Count;
    Menu.Footer = "Up/Down=move  Enter=select";

    Choice = BmUiRunMenu(&Menu);
    if (Choice == 1 && FirmwareUi)
    {
        if (NT_SUCCESS(BlFwRequestBootToFirmwareUi()))
            BlFwResetSystem(EfiResetCold);
    }
    else if (Choice == Count - 1)
    {
        BlFwResetSystem(EfiResetCold);
    }
}

EFI_STATUS
EFIAPI
EfiEntry(
    _In_ EFI_HANDLE ImageHandle,
    _In_ EFI_SYSTEM_TABLE *SystemTable)
{
    PBM_INSTALLATION Installation;
    BM_BOOT_OPTIONS Options;
    BOOLEAN ShowOptions, Chosen = FALSE;
    ULONG StartMs;
    NTSTATUS Status;

    Status = BlInitializeLibrary(ImageHandle, SystemTable);
    if (!NT_SUCCESS(Status))
    {
        SystemTable->ConOut->OutputString(SystemTable->ConOut,
                                          L"NocturnalOS Boot Manager: initialization failed\r\n");
        return EFI_LOAD_ERROR;
    }

    StartMs = BlTimeQueryMilliseconds();

    if (NT_SUCCESS(BlDisplayInitialize(TRUE)) && NT_SUCCESS(BlSplashInitialize()))
        BlDisplayClear(BL_SPLASH_BACKGROUND);
    else
        BlConsoleInitialize();

    /* Disks first: a fast-boot firmware may not have connected all of them */
    Status = BmScanInstallations();
    if (!NT_SUCCESS(Status))
    {
        BlFwConnectAllControllers();
        Status = BmScanInstallations();
    }

    BmEnsureFirmwareBootEntry();

    ShowOptions = BmpRunIntro(StartMs);

    while (BmGetInstallationCount() == 0)
    {
        BmpNothingFound();
        BlFwConnectAllControllers();
        BmScanInstallations();
    }

    Installation = BmGetDefaultInstallation();
    RtlZeroMemory(&Options, sizeof(Options));

    for (;;)
    {
        /* Several systems and nothing asked for yet: let the user pick */
        if (!ShowOptions && !Chosen && BmGetInstallationCount() > 1)
        {
            ULONG Choice = BmpChooseSystem(&Installation, TRUE);

            Chosen = TRUE;
            if (Choice == BM_MENU_F3)
                ShowOptions = TRUE;
        }

        if (ShowOptions)
        {
            BlSplashShutdown();
            if (BmAdvancedOptions(&Installation, &Options) == BmAdvancedBack)
            {
                if (BmGetInstallationCount() > 1)
                {
                    if (BmpChooseSystem(&Installation, FALSE) != BM_MENU_F3)
                        ShowOptions = FALSE;
                    continue;
                }

                /* One system: Esc means start it as configured */
            }
        }

        BmLaunchInstallation(Installation, &Options);

        /* Back here only when the OS loader could not start: offer the options */
        ShowOptions = TRUE;
    }
}

/* EOF */
