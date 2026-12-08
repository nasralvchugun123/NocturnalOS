/*
 * PROJECT:     NocturnalOS OS Loader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     OS loader entry point, parameters, progress and errors
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <osl.h>
#include <drivers/bootvid/nocsplash.h>

DBG_DEFAULT_CHANNEL(WINDOWS);

/* GLOBALS ********************************************************************/

BL_OSL_PARAMETERS OslParameters;
PBL_VOLUME OslSystemVolume;
CHAR OslSystemRoot[BL_MAX_PATH];
CHAR OslSystem32[BL_MAX_PATH];
ULONG OslSafeBootMode;
BOOLEAN OslTextMode;

static BOOLEAN OslpLaunchedByBootManager;

/* Progress: bytes read so far against a running estimate of the total */
static ULONG OslpProgressStart;
static ULONGLONG OslpProgressDone;
static ULONGLONG OslpProgressExpected = 28ULL * 1024 * 1024;

/* FUNCTIONS ******************************************************************/

VOID
OslListPaToVa(
    _Inout_ PLIST_ENTRY ListHead)
{
    PLIST_ENTRY Entry = ListHead, Next;

    /* Walk with physical links, store kernel ones */
    do
    {
        Next = Entry->Flink;
        Entry->Flink = OslPaToVa(Entry->Flink);
        Entry->Blink = OslPaToVa(Entry->Blink);
        Entry = Next;
    } while (Entry != ListHead);
}

static
PCSTR
OslpFindOption(
    _In_z_ PCSTR Name,
    _Out_opt_ PULONG ValueLength)
{
    PCSTR Token = OslParameters.LoadOptions;
    SIZE_T NameLength = strlen(Name);

    while (*Token)
    {
        PCSTR End;

        while (*Token == ' ')
            Token++;
        for (End = Token; *End && *End != ' '; End++);

        if ((SIZE_T)(End - Token) >= NameLength &&
            !_strnicmp(Token, Name, NameLength) &&
            (Token + NameLength == End || Token[NameLength] == '=' || Token[NameLength] == ':'))
        {
            if (ValueLength)
            {
                PCSTR Value = (Token + NameLength == End) ? End : Token + NameLength + 1;

                *ValueLength = (ULONG)(End - Value);
                return Value;
            }
            return Token;
        }

        Token = End;
    }

    return NULL;
}

BOOLEAN
OslHasOption(
    _In_z_ PCSTR Name)
{
    return OslpFindOption(Name, NULL) != NULL;
}

BOOLEAN
OslGetOptionValue(
    _In_z_ PCSTR Name,
    _Out_writes_(Size) PSTR Value,
    _In_ ULONG Size)
{
    ULONG Length;
    PCSTR Found = OslpFindOption(Name, &Length);

    if (!Found || Length == 0 || Length >= Size)
        return FALSE;

    RtlCopyMemory(Value, Found, Length);
    Value[Length] = ANSI_NULL;
    return TRUE;
}

DECLSPEC_NORETURN
VOID
__cdecl
OslFatalError(
    _In_z_ _Printf_format_string_ PCSTR Format,
    ...)
{
    CHAR Message[256];
    va_list Args;
    BL_KEY Key;

    va_start(Args, Format);
    _vsnprintf(Message, sizeof(Message) - 1, Format, Args);
    va_end(Args);
    Message[sizeof(Message) - 1] = ANSI_NULL;

    ERR("Fatal: %s\n", Message);

    /* Too late to return to the firmware: say it and stop */
    if (BlpBootServicesExited)
    {
        BlConsoleInitialize();
        BlConsoleSetColor(BL_RGB(255, 112, 124));
        BlConsolePrint("NocturnalOS cannot start\n\n%s\n\nRestart the computer.", Message);
        for (;;)
        {
            _disable();
            __halt();
        }
    }

    /* The boot manager shows the reason and offers the boot options */
    if (OslpLaunchedByBootManager)
    {
        SIZE_T Characters = strlen(Message) + 1;
        CHAR16 *ExitData = BlFwAllocatePool(Characters * sizeof(CHAR16));

        if (ExitData)
        {
            BlStringToWide(ExitData, (ULONG)Characters, Message);
            BlpBootServices->Exit(BlpImageHandle, EFI_LOAD_ERROR, Characters * sizeof(CHAR16), ExitData);
        }
        BlpBootServices->Exit(BlpImageHandle, EFI_LOAD_ERROR, 0, NULL);
    }

    BlSplashShutdown();
    BlConsoleInitialize();
    BlConsoleSetColor(BL_RGB(255, 112, 124));
    BlConsolePrint("NocturnalOS cannot start\n\n%s\n\n", Message);
    BlConsoleSetColor(BL_RGB(126, 118, 140));
    BlConsoleWrite("Press any key to return to the firmware.");
    BlInputFlush();
    BlInputWaitKey(&Key, MAXULONG);
    BlpBootServices->Exit(BlpImageHandle, EFI_LOAD_ERROR, 0, NULL);

    for (;;)
        __halt();
}

VOID
OslProgressInitialize(VOID)
{
    OslpProgressStart = min(OslParameters.SplashProgress, NOC_LOADER_SHARE / 4);
    OslpProgressDone = 0;
}

VOID
OslProgressAddWork(
    _In_ ULONGLONG Bytes)
{
    OslpProgressExpected += Bytes;
}

VOID
OslProgressFile(
    _In_z_ PCSTR Path,
    _In_ ULONG Bytes)
{
    ULONG Range = NOC_LOADER_SHARE - OslpProgressStart;

    if (OslTextMode)
    {
        BlConsolePrint("  %s\n", Path);
        return;
    }

    OslpProgressDone += Bytes;

    /* Never run into the end before the work is really done */
    if (OslpProgressDone * 10 > OslpProgressExpected * 9)
        OslpProgressExpected = OslpProgressDone + OslpProgressDone / 4;

    BlSplashSetProgress(OslpProgressStart + (ULONG)(OslpProgressDone * Range / OslpProgressExpected));
}

VOID
OslProgressFinish(VOID)
{
    if (!OslTextMode)
        BlSplashSetProgress(NOC_LOADER_SHARE);
    else
        BlConsoleWrite("\nStarting the kernel...\n");
}

NTSTATUS
OslLoadFile(
    _In_z_ PCSTR Path,
    _In_ TYPE_OF_MEMORY MemoryType,
    _Out_ PVOID *Buffer,
    _Out_ PULONG Size)
{
    NTSTATUS Status;

    Status = BlFileReadAll(OslSystemVolume, Path, MemoryType, Buffer, Size);
    if (NT_SUCCESS(Status))
        OslProgressFile(Path, *Size);

    return Status;
}

/* Started by hand from the firmware: the system root is around our own file */
static
VOID
OslpDeriveSystemRoot(VOID)
{
    EFI_DEVICE_PATH_PROTOCOL *Node = BlpLoadedImage->FilePath;

    RtlStringCbCopyA(OslParameters.SystemRoot, sizeof(OslParameters.SystemRoot), "\\ReactOS\\");

    while (Node && !BlDevicePathIsEnd(Node))
    {
        if (Node->Type == MEDIA_DEVICE_PATH && Node->SubType == MEDIA_FILEPATH_DP)
        {
            FILEPATH_DEVICE_PATH *File = (FILEPATH_DEVICE_PATH *)Node;
            CHAR Path[BL_MAX_PATH];
            PSTR System32;

            BlWideToString(Path, sizeof(Path), File->PathName);
            _strupr(Path);
            System32 = strstr(Path, "\\SYSTEM32\\");
            if (System32 && System32 > Path)
            {
                System32[1] = ANSI_NULL;
                RtlStringCbCopyA(OslParameters.SystemRoot, sizeof(OslParameters.SystemRoot), Path);
            }
            return;
        }
        Node = BlDevicePathNextNode(Node);
    }
}

static
VOID
OslpReadParameters(VOID)
{
    PBL_OSL_PARAMETERS Parameters = BlpLoadedImage->LoadOptions;
    SIZE_T Length;

    if (Parameters &&
        BlpLoadedImage->LoadOptionsSize >= sizeof(*Parameters) &&
        Parameters->Signature == BL_OSL_PARAMETERS_SIGNATURE &&
        Parameters->Version == BL_OSL_PARAMETERS_VERSION &&
        Parameters->Size == sizeof(*Parameters))
    {
        OslParameters = *Parameters;
        OslpLaunchedByBootManager = TRUE;
    }
    else
    {
        RtlZeroMemory(&OslParameters, sizeof(OslParameters));
        OslParameters.OsDevice = BlpLoadedImage->DeviceHandle;
        OslParameters.SystemDevice = BlpLoadedImage->DeviceHandle;
        OslParameters.Flags = BL_OSL_FLAG_SPLASH;
        OslpDeriveSystemRoot();
    }

    /* Make sure of the shape of things the rest relies on */
    OslParameters.SystemRoot[sizeof(OslParameters.SystemRoot) - 1] = ANSI_NULL;
    OslParameters.LoadOptions[sizeof(OslParameters.LoadOptions) - 1] = ANSI_NULL;
    _strupr(OslParameters.LoadOptions);

    if (OslParameters.SystemRoot[0] != '\\')
    {
        CHAR Root[BL_MAX_PATH];

        RtlStringCbPrintfA(Root, sizeof(Root), "\\%s", OslParameters.SystemRoot);
        RtlStringCbCopyA(OslParameters.SystemRoot, sizeof(OslParameters.SystemRoot), Root);
    }

    Length = strlen(OslParameters.SystemRoot);
    if (OslParameters.SystemRoot[Length - 1] != '\\')
        RtlStringCbCatA(OslParameters.SystemRoot, sizeof(OslParameters.SystemRoot), "\\");

    RtlStringCbCopyA(OslSystemRoot, sizeof(OslSystemRoot), OslParameters.SystemRoot);
    BlPathCombine(OslSystem32, sizeof(OslSystem32), OslSystemRoot, "System32\\");

    /* What the kernel calls safe boot modes, cmboot reads the same numbers */
    if (OslHasOption("SAFEBOOT"))
    {
        CHAR Mode[40] = "";

        OslGetOptionValue("SAFEBOOT", Mode, sizeof(Mode));
        if (!strcmp(Mode, "NETWORK"))
            OslSafeBootMode = 2;
        else if (!strcmp(Mode, "DSREPAIR"))
            OslSafeBootMode = 3;
        else
            OslSafeBootMode = 1;
    }
}

EFI_STATUS
EFIAPI
EfiEntry(
    _In_ EFI_HANDLE ImageHandle,
    _In_ EFI_SYSTEM_TABLE *SystemTable)
{
    NTSTATUS Status;

    Status = BlInitializeLibrary(ImageHandle, SystemTable);
    if (!NT_SUCCESS(Status))
        return EFI_LOAD_ERROR;

    OslpReadParameters();

    /* The boot manager already chose the mode, keep the picture as it is */
    BlDisplayInitialize(FALSE);
    OslTextMode = TRUE;
    if ((OslParameters.Flags & BL_OSL_FLAG_SPLASH) && !(OslParameters.Flags & BL_OSL_FLAG_TEXT_MODE) &&
        BlDisplay.Present && NT_SUCCESS(BlSplashInitialize()))
    {
        OslTextMode = FALSE;
        BlSplashDraw(256, 256, OslParameters.SplashProgress, 256);
    }
    else
    {
        BlConsoleInitialize();
        BlConsoleSetColor(BL_RGB(246, 244, 252));
        BlConsoleWrite("NocturnalOS OS Loader\n\n");
        BlConsoleSetColor(BL_RGB(200, 196, 206));
        BlConsolePrint("System root  %s\n", OslSystemRoot);
        BlConsolePrint("Options      %s\n\n",
                       OslParameters.LoadOptions[0] ? OslParameters.LoadOptions : "none");
    }

    OslProgressInitialize();

    BlDeviceEnumerate();
    Status = BlVolumeOpen(OslParameters.OsDevice, &OslSystemVolume);
    if (!NT_SUCCESS(Status))
        OslFatalError("The system volume cannot be read (0x%08lx).", Status);

    TRACE("System %s on %s, options '%s'\n", OslSystemRoot,
          OslSystemVolume->Device ? OslSystemVolume->Device->ArcName : "?",
          OslParameters.LoadOptions);

    /* Everything the kernel needs, in the order it depends on each other */
    OslInitializeLoaderBlock();
    OslLoadSystemHive();
    OslLoadNlsData();
    OslBuildConfigurationTree();
    OslLoadKernel();
    OslLoadBootDrivers();
    OslLoadOptionalData();
    OslBuildArcDiskInformation();
    OslCollectFirmwareData();
    OslProgressFinish();

    /* No more files: build the kernel's world, leave the firmware, jump */
    OslPrepareArchitecture();
    OslPrepareMemoryDescriptors();
    OslFinalizeLoaderBlock();
    OslBuildAddressSpace();
    OslExitBootServices();
    OslBuildMemoryDescriptors();
    OslTransferToKernel();
}

/* EOF */
