/*
 * PROJECT:     NocturnalOS Boot Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Starting the OS loader of an installation
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <bm.h>

DBG_DEFAULT_CHANNEL(BOOTMGR);

/* GLOBALS ********************************************************************/

/* Where the boot manager leaves the bar for winload */
#define BM_SPLASH_PROGRESS      120

/* FUNCTIONS ******************************************************************/

/*
 * winload.efi belongs to the installation it loads, it is read from the
 * system's own System32 so the loader always matches its kernel.
 */
NTSTATUS
BmLaunchInstallation(
    _In_ PBM_INSTALLATION Installation,
    _In_ PBM_BOOT_OPTIONS Options)
{
    PBL_OSL_PARAMETERS Parameters;
    EFI_LOADED_IMAGE_PROTOCOL *ChildImage;
    EFI_DEVICE_PATH_PROTOCOL *VolumePath, *FilePath;
    EFI_HANDLE Child = NULL;
    CHAR Path[BL_MAX_PATH];
    CHAR Message[200];
    PVOID Image;
    ULONG ImageSize;
    UINTN ExitDataSize = 0;
    CHAR16 *ExitData = NULL;
    EFI_STATUS EfiStatus;
    NTSTATUS Status;
    BOOLEAN Splash;

    BlPathCombine(Path, sizeof(Path), Installation->SystemRoot, "System32\\winload.efi");

    Status = BlFileReadAll(Installation->Volume, Path, LoaderFirmwareTemporary, &Image, &ImageSize);
    if (!NT_SUCCESS(Status))
    {
        RtlStringCbPrintfA(Message, sizeof(Message),
                           "Could not read %s (status 0x%08lx). The system files may be damaged.",
                           Path, Status);
        BmUiMessage("Cannot start the OS loader", Message, TRUE);
        return Status;
    }

    /* Parameters live in loader memory until winload copies them */
    Parameters = BlMmAllocateHeap(sizeof(*Parameters));
    if (!Parameters)
    {
        BlMmFreeMemory(Image);
        return STATUS_NO_MEMORY;
    }

    Splash = BlDisplay.Present && BmOptionsWantSplash(Options);

    Parameters->Signature = BL_OSL_PARAMETERS_SIGNATURE;
    Parameters->Version = BL_OSL_PARAMETERS_VERSION;
    Parameters->Size = sizeof(*Parameters);
    Parameters->OsDevice = Installation->Volume->Handle;
    Parameters->SystemDevice = BlpLoadedImage->DeviceHandle;
    RtlStringCbCopyA(Parameters->SystemRoot, sizeof(Parameters->SystemRoot), Installation->SystemRoot);
    BmBuildLoadOptions(Installation, Options, Splash, Parameters->LoadOptions, sizeof(Parameters->LoadOptions));

    if (Installation->InstallMedia)
        Parameters->Flags |= BL_OSL_FLAG_INSTALL_MEDIA;
    if (Options->LastKnownGood)
        Parameters->Flags |= BL_OSL_FLAG_LAST_KNOWN_GOOD;
    if (!Splash)
        Parameters->Flags |= BL_OSL_FLAG_TEXT_MODE;

    TRACE("Starting %s%s with '%s'\n", Installation->SystemRoot, "System32\\winload.efi",
          Parameters->LoadOptions);

    /* Screen as winload expects it: splash with the bar started, or a clean console */
    if (Splash)
    {
        /* Coming from a menu: put the splash back, else it is already there */
        if (!BlSplashIsActive())
        {
            BlDisplayClear(BL_SPLASH_BACKGROUND);
            if (NT_SUCCESS(BlSplashInitialize()))
                BlSplashDraw(256, 256, 0, 256);
        }

        if (BlSplashIsActive())
        {
            BlSplashSetHint(NULL, 0);
            BlSplashSetProgress(BM_SPLASH_PROGRESS);
            Parameters->Flags |= BL_OSL_FLAG_SPLASH;
            Parameters->SplashProgress = BlSplashGetProgress();
        }
    }
    else
    {
        BlConsoleInitialize();
    }

    VolumePath = BlFwGetDevicePath(Installation->Volume->Handle);
    FilePath = VolumePath ? BlDevicePathAppendFile(VolumePath, Path) : NULL;

    EfiStatus = BlpBootServices->LoadImage(FALSE, BlpImageHandle, FilePath, Image, ImageSize, &Child);
    BlMmFreeMemory(Image);

    if (EFI_ERROR(EfiStatus))
    {
        if (EfiStatus == EFI_SECURITY_VIOLATION || EfiStatus == EFI_ACCESS_DENIED)
        {
            BmUiMessage("Secure Boot blocked the OS loader",
                        "winload.efi is not signed with a key this firmware trusts. "
                        "Turn off Secure Boot in the firmware settings to start NocturnalOS.",
                        TRUE);
        }
        else
        {
            RtlStringCbPrintfA(Message, sizeof(Message),
                               "The firmware could not load %s (EFI status 0x%Ix).", Path, EfiStatus);
            BmUiMessage("Cannot start the OS loader", Message, TRUE);
        }
        return EfiStatusToNtStatus(EfiStatus);
    }

    Status = BlFwGetProtocol(Child, &BlpLoadedImageProtocolGuid, (PVOID *)&ChildImage);
    if (!NT_SUCCESS(Status))
    {
        BlpBootServices->UnloadImage(Child);
        return Status;
    }

    ChildImage->LoadOptions = Parameters;
    ChildImage->LoadOptionsSize = sizeof(*Parameters);

    BlInputFlush();

    /* Only comes back if winload failed before taking over the machine */
    EfiStatus = BlpBootServices->StartImage(Child, &ExitDataSize, &ExitData);

    BlDisplayInitialize(FALSE);
    BlSplashShutdown();

    if (ExitData && ExitDataSize)
    {
        CHAR Reason[160];

        BlWideToString(Reason, sizeof(Reason), ExitData);
        RtlStringCbPrintfA(Message, sizeof(Message), "%s", Reason);
        BlFwFreePool(ExitData);
    }
    else
    {
        RtlStringCbPrintfA(Message, sizeof(Message),
                           "The OS loader returned EFI status 0x%Ix.", EfiStatus);
    }

    BmUiMessage("The system could not be started", Message, TRUE);
    return EfiStatusToNtStatus(EfiStatus);
}

/* EOF */
