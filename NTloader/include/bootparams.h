/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Parameters the boot manager hands to the OS loader
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/*
 * bootmgfw.efi starts winload.efi with LoadImage/StartImage and puts this
 * block in the child's LoadedImage->LoadOptions. Firmware handles are only
 * valid for the current boot, which is exactly how long the block lives.
 */
#define BL_OSL_PARAMETERS_SIGNATURE     0x4C534F4E  /* "NOSL" */
#define BL_OSL_PARAMETERS_VERSION       1

/* The splash is on screen, winload keeps drawing it */
#define BL_OSL_FLAG_SPLASH              0x00000001
/* Boot media (CD, USB installer): no Boot#### registration, live options */
#define BL_OSL_FLAG_INSTALL_MEDIA       0x00000002
/* Text boot: winload lists what it loads instead of the splash */
#define BL_OSL_FLAG_TEXT_MODE           0x00000004
/* Use the LastKnownGood control set */
#define BL_OSL_FLAG_LAST_KNOWN_GOOD     0x00000008

#define BL_OSL_OPTIONS_LENGTH           512

typedef struct _BL_OSL_PARAMETERS
{
    ULONG Signature;
    ULONG Version;
    ULONG Size;
    ULONG Flags;

    /* Volume holding the system root */
    EFI_HANDLE OsDevice;
    /* Volume the boot manager was started from */
    EFI_HANDLE SystemDevice;

    /* Splash progress reached by the boot manager, 0..NOC_PROGRESS_MAX */
    ULONG SplashProgress;
    ULONG Reserved;

    /* "\ReactOS\", with both slashes */
    CHAR SystemRoot[BL_MAX_PATH];

    /* Kernel options, upper case, no slashes: "SAFEBOOT:MINIMAL SOS" */
    CHAR LoadOptions[BL_OSL_OPTIONS_LENGTH];
} BL_OSL_PARAMETERS, *PBL_OSL_PARAMETERS;

/* EOF */
