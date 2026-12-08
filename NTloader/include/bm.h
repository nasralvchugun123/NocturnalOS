/*
 * PROJECT:     NocturnalOS Boot Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Boot manager internal interface
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/* INSTALLATIONS **************************************************************/

typedef struct _BM_INSTALLATION
{
    LIST_ENTRY ListEntry;
    PBL_VOLUME Volume;
    CHAR SystemRoot[BL_MAX_PATH];       /* "\ReactOS\" */
    CHAR Name[64];                      /* what the menu shows */
    CHAR Location[96];                  /* where it lives, second menu line */
    BOOLEAN InstallMedia;               /* CD or USB installer: live system */
    BOOLEAN OnBootDisk;                 /* same disk as the boot manager */
} BM_INSTALLATION, *PBM_INSTALLATION;

NTSTATUS
BmScanInstallations(VOID);

PLIST_ENTRY
BmGetInstallations(VOID);

ULONG
BmGetInstallationCount(VOID);

PBM_INSTALLATION
BmGetDefaultInstallation(VOID);

PBM_INSTALLATION
BmGetInstallationByIndex(
    _In_ ULONG Index);

/* BOOT OPTIONS ***************************************************************/

typedef enum _BM_SAFE_MODE
{
    BmSafeModeNone,
    BmSafeModeMinimal,
    BmSafeModeNetwork,
    BmSafeModeCommandPrompt
} BM_SAFE_MODE;

typedef struct _BM_BOOT_OPTIONS
{
    BM_SAFE_MODE SafeMode;
    BOOLEAN LastKnownGood;
    BOOLEAN TextMode;
    BOOLEAN Debug;
    /* Validated options typed in the boot console, kernel spelling */
    CHAR Custom[BL_OSL_OPTIONS_LENGTH];
} BM_BOOT_OPTIONS, *PBM_BOOT_OPTIONS;

typedef struct _BM_KERNEL_OPTION
{
    PCSTR Name;
    PCSTR Values;       /* NULL: a flag; "#": a number; "*": a file name; "A|B": a choice */
    CHAR Separator;     /* '=' or ':' before the value */
    BOOLEAN LoaderOnly; /* consumed by winload, not passed to the kernel */
    PCSTR Summary;
} BM_KERNEL_OPTION, *PBM_KERNEL_OPTION;

extern const BM_KERNEL_OPTION BmKernelOptions[];
extern const ULONG BmKernelOptionCount;

NTSTATUS
BmParseOptions(
    _In_z_ PCSTR Input,
    _Inout_ PBM_BOOT_OPTIONS Options,
    _Out_writes_(ErrorSize) PSTR Error,
    _In_ ULONG ErrorSize);

VOID
BmBuildLoadOptions(
    _In_ PBM_INSTALLATION Installation,
    _In_ PBM_BOOT_OPTIONS Options,
    _In_ BOOLEAN Splash,
    _Out_writes_(Size) PSTR LoadOptions,
    _In_ ULONG Size);

BOOLEAN
BmOptionsWantSplash(
    _In_ PBM_BOOT_OPTIONS Options);

/* USER INTERFACE *************************************************************/

/*
 * Monochrome on black: panels are only a white outline over the background,
 * the selected entry gets a white frame of its own.
 */
#define BM_UI_COLOR_BACKGROUND      BL_RGB(0, 0, 0)
#define BM_UI_COLOR_OUTLINE         BL_RGB(236, 236, 236)
#define BM_UI_COLOR_FRAME           BL_RGB(255, 255, 255)
#define BM_UI_COLOR_TITLE           BL_RGB(255, 255, 255)
#define BM_UI_COLOR_TEXT            BL_RGB(196, 196, 196)
#define BM_UI_COLOR_DIM             BL_RGB(140, 140, 140)
#define BM_UI_COLOR_FAINT           BL_RGB(88, 88, 88)
#define BM_UI_COLOR_SEPARATOR       BL_RGB(58, 58, 58)
#define BM_UI_COLOR_ERROR           BL_RGB(255, 120, 120)
#define BM_UI_COLOR_OK              BL_RGB(150, 230, 170)
typedef enum _BM_ITEM_KIND
{
    BmItemAction,
    BmItemToggle,
    BmItemValue,
    BmItemSeparator
} BM_ITEM_KIND;

typedef struct _BM_MENU_ITEM
{
    BM_ITEM_KIND Kind;
    ULONG Id;
    PCSTR Text;
    PCSTR SubText;          /* optional second line */
    PCSTR Description;      /* shown under the list for the selected item */
    PBOOLEAN Toggle;        /* BmItemToggle */
    CHAR Value[40];         /* BmItemValue */
} BM_MENU_ITEM, *PBM_MENU_ITEM;

typedef struct _BM_MENU
{
    PCSTR Title;
    PCSTR Subtitle;
    PBM_MENU_ITEM Items;
    ULONG Count;
    ULONG Selected;
    ULONG TimeoutSeconds;   /* 0: wait for the user */
    PCSTR Footer;
    PCSTR TimeoutText;      /* "Starting %s in %lu s" */
    BOOLEAN ReturnOnF3;
} BM_MENU, *PBM_MENU;

/* BmUiRunMenu results besides an item index */
#define BM_MENU_CANCELLED   0xFFFFFFFF
#define BM_MENU_TIMEOUT     0xFFFFFFFE
#define BM_MENU_F3          0xFFFFFFFD
#define BM_MENU_PREVIOUS    0x80000000  /* | index: Left on a value item */
#define BM_MENU_NEXT        0x40000000  /* | index: Right on a value item */
#define BM_MENU_INDEX_MASK  0x0FFFFFFF

ULONG
BmUiRunMenu(
    _Inout_ PBM_MENU Menu);

VOID
BmUiMessage(
    _In_z_ PCSTR Title,
    _In_z_ PCSTR Text,
    _In_ BOOLEAN Error);

VOID
BmUiClear(VOID);

/* Panel geometry shared with the console */
typedef struct _BM_UI_PANEL
{
    LONG X;
    LONG Y;
    LONG Width;
    LONG Height;
} BM_UI_PANEL, *PBM_UI_PANEL;

VOID
BmUiDrawPanel(
    _In_ PBM_UI_PANEL Panel,
    _In_z_ PCSTR Title,
    _In_opt_z_ PCSTR Subtitle);

VOID
BmUiDrawFooter(
    _In_ PBM_UI_PANEL Panel,
    _In_z_ PCSTR Footer);

VOID
BmUiFlushPanel(
    _In_ PBM_UI_PANEL Panel);

/* SCREENS ********************************************************************/

typedef enum _BM_ADVANCED_RESULT
{
    BmAdvancedBoot,
    BmAdvancedBack
} BM_ADVANCED_RESULT;

BM_ADVANCED_RESULT
BmAdvancedOptions(
    _Inout_ PBM_INSTALLATION *Installation,
    _Inout_ PBM_BOOT_OPTIONS Options);

BOOLEAN
BmBootConsole(
    _Inout_ PBM_INSTALLATION *Installation,
    _Inout_ PBM_BOOT_OPTIONS Options);

BOOLEAN
BmChooseResolution(VOID);

VOID
BmFormatResolution(
    _Out_writes_(Size) PSTR Buffer,
    _In_ ULONG Size);

/* LAUNCH *********************************************************************/

NTSTATUS
BmLaunchInstallation(
    _In_ PBM_INSTALLATION Installation,
    _In_ PBM_BOOT_OPTIONS Options);

VOID
BmEnsureFirmwareBootEntry(VOID);

PBL_BLOCK_DEVICE
BmGetBootDevice(VOID);

/* EOF */
