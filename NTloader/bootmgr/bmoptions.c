/*
 * PROJECT:     NocturnalOS Boot Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel options: the supported set, parsing and assembly
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <bm.h>

DBG_DEFAULT_CHANNEL(BOOTMGR);

/* GLOBALS ********************************************************************/

/*
 * Every option here is read by this kernel, HAL or a boot driver today.
 * Options of the NT boot.ini era that nothing reads any more (/FASTDETECT,
 * /BASEVIDEO, /3GB, /PAE, /YEAR...) are rejected on purpose.
 * docs/system/NTloader/options.md describes each one.
 */
const BM_KERNEL_OPTION BmKernelOptions[] =
{
    /* Startup modes */
    { "SAFEBOOT",       "MINIMAL|NETWORK|ALTERNATESHELL", ':', FALSE, "Safe mode: only essential drivers and services" },
    { "LASTKNOWNGOOD",  NULL,       0,   TRUE,  "Use the last configuration that started fine" },
    { "MININT",         NULL,       0,   FALSE, "Live mode: registry in memory, nothing saved" },

    /* What is shown while starting */
    { "SOS",            NULL,       0,   FALSE, "List drivers on screen as they load" },
    { "NOGUIBOOT",      NULL,       0,   FALSE, "No boot graphics from the kernel" },
    { "BOOTLOG",        NULL,       0,   FALSE, "Write the driver load log to ntbtlog.txt" },

    /* Debugging */
    { "DEBUG",          NULL,       0,   FALSE, "Enable the kernel debugger" },
    { "NODEBUG",        NULL,       0,   FALSE, "Disable the kernel debugger" },
    { "CRASHDEBUG",     NULL,       0,   FALSE, "Debugger only wakes up on a crash" },
    { "DEBUGPORT",      "COM1|COM2|COM3|COM4|SCREEN", '=', FALSE, "Where debug output goes" },
    { "BAUDRATE",       "#",        '=', FALSE, "Debug serial port speed" },
    { "BREAK",          NULL,       0,   FALSE, "Stop in the debugger when the HAL starts" },

    /* Processors and memory */
    { "ONECPU",         NULL,       0,   FALSE, "Start only the boot processor" },
    { "NUMPROC",        "#",        '=', FALSE, "Start at most this many processors" },
    { "BURNMEMORY",     "#",        '=', FALSE, "Hide this many MB of RAM from the system" },
    { "NOEXECUTE",      "OPTIN|OPTOUT|ALWAYSON|ALWAYSOFF", '=', FALSE, "Data execution prevention policy" },

    /* Hardware workarounds */
    { "NOPSTATE",       NULL,       0,   FALSE, "Do not change processor performance states" },
    { "NOMWAIT",        NULL,       0,   FALSE, "Idle with HLT instead of MWAIT" },
    { "PCILOCK",        NULL,       0,   FALSE, "Keep the PCI resources the firmware assigned" },

    /* Development */
    { "KERNEL",         "*",        '=', TRUE,  "Start another kernel from System32" },
    { "HAL",            "*",        '=', TRUE,  "Start another HAL from System32" },
};

const ULONG BmKernelOptionCount = RTL_NUMBER_OF(BmKernelOptions);

/* FUNCTIONS ******************************************************************/

static
const BM_KERNEL_OPTION *
BmpFindOption(
    _In_reads_(Length) PCSTR Name,
    _In_ ULONG Length)
{
    ULONG Index;

    for (Index = 0; Index < BmKernelOptionCount; Index++)
    {
        if (strlen(BmKernelOptions[Index].Name) == Length &&
            _strnicmp(BmKernelOptions[Index].Name, Name, Length) == 0)
        {
            return &BmKernelOptions[Index];
        }
    }

    return NULL;
}

static
BOOLEAN
BmpValueAllowed(
    _In_ const BM_KERNEL_OPTION *Option,
    _In_z_ PCSTR Value)
{
    PCSTR Choice;
    SIZE_T Length = strlen(Value);

    if (Length == 0)
        return FALSE;

    if (strcmp(Option->Values, "#") == 0)
    {
        while (*Value)
        {
            if (*Value < '0' || *Value > '9')
                return FALSE;
            Value++;
        }
        return Length <= 9;
    }

    if (strcmp(Option->Values, "*") == 0)
    {
        /* A plain file name in System32, no path tricks */
        return strchr(Value, '\\') == NULL && strchr(Value, '/') == NULL &&
               strchr(Value, ':') == NULL && Length < 64;
    }

    for (Choice = Option->Values; *Choice; )
    {
        PCSTR End = strchr(Choice, '|');
        SIZE_T ChoiceLength = End ? (SIZE_T)(End - Choice) : strlen(Choice);

        if (ChoiceLength == Length && _strnicmp(Choice, Value, Length) == 0)
            return TRUE;

        if (!End)
            break;
        Choice = End + 1;
    }

    return FALSE;
}

/* Remove the option named Name (with whatever value) from a token string */
static
VOID
BmpRemoveOption(
    _Inout_z_ PSTR Options,
    _In_z_ PCSTR Name)
{
    PSTR Token = Options;
    SIZE_T NameLength = strlen(Name);

    while (*Token)
    {
        PSTR End;

        while (*Token == ' ')
            Token++;
        if (!*Token)
            break;

        for (End = Token; *End && *End != ' '; End++);

        if (_strnicmp(Token, Name, NameLength) == 0 &&
            (Token[NameLength] == ' ' || Token[NameLength] == '=' ||
             Token[NameLength] == ':' || Token[NameLength] == ANSI_NULL))
        {
            while (*End == ' ')
                End++;
            RtlMoveMemory(Token, End, strlen(End) + 1);
            continue;
        }

        Token = End;
    }

    /* Trailing blanks */
    NameLength = strlen(Options);
    while (NameLength && Options[NameLength - 1] == ' ')
        Options[--NameLength] = ANSI_NULL;
}

static
VOID
BmpAppendOption(
    _Inout_updates_z_(Size) PSTR Options,
    _In_ ULONG Size,
    _In_z_ PCSTR Option)
{
    if (*Options)
        RtlStringCchCatA(Options, Size, " ");
    RtlStringCchCatA(Options, Size, Option);
}

/*
 * Console input: "safeboot:network /sos debugport=com1". Each word must be
 * a known option with an allowed value; the result is stored upper case,
 * a later occurrence of an option replaces the earlier one.
 */
NTSTATUS
BmParseOptions(
    _In_z_ PCSTR Input,
    _Inout_ PBM_BOOT_OPTIONS Options,
    _Out_writes_(ErrorSize) PSTR Error,
    _In_ ULONG ErrorSize)
{
    CHAR Result[BL_OSL_OPTIONS_LENGTH];
    CHAR Token[96];

    *Error = ANSI_NULL;
    RtlStringCbCopyA(Result, sizeof(Result), Options->Custom);

    while (*Input)
    {
        const BM_KERNEL_OPTION *Option;
        ULONG Length = 0, NameLength;
        PSTR Value;

        while (*Input == ' ' || *Input == '/' || *Input == '\t')
            Input++;
        if (!*Input)
            break;

        while (Input[Length] && Input[Length] != ' ' && Input[Length] != '\t')
            Length++;

        if (Length >= sizeof(Token))
        {
            RtlStringCchPrintfA(Error, ErrorSize, "Option too long: %.20s...", Input);
            return STATUS_INVALID_PARAMETER;
        }

        RtlCopyMemory(Token, Input, Length);
        Token[Length] = ANSI_NULL;
        Input += Length;
        _strupr(Token);

        /* NAME, NAME=VALUE or NAME:VALUE */
        for (NameLength = 0; Token[NameLength] && Token[NameLength] != '=' && Token[NameLength] != ':'; NameLength++);

        Option = BmpFindOption(Token, NameLength);
        if (!Option)
        {
            Token[NameLength] = ANSI_NULL;
            RtlStringCchPrintfA(Error, ErrorSize, "Unknown option '%s', type 'options' for the list", Token);
            return STATUS_INVALID_PARAMETER;
        }

        Value = Token[NameLength] ? &Token[NameLength + 1] : NULL;

        if (Option->Values && (!Value || Token[NameLength] != Option->Separator))
        {
            RtlStringCchPrintfA(Error, ErrorSize, "%s needs a value: %s%c%s",
                                Option->Name, Option->Name, Option->Separator,
                                (Option->Values[0] == '#') ? "<number>" :
                                (Option->Values[0] == '*') ? "<file>" : Option->Values);
            return STATUS_INVALID_PARAMETER;
        }

        if (!Option->Values && Value)
        {
            RtlStringCchPrintfA(Error, ErrorSize, "%s takes no value", Option->Name);
            return STATUS_INVALID_PARAMETER;
        }

        if (Value && !BmpValueAllowed(Option, Value))
        {
            RtlStringCchPrintfA(Error, ErrorSize, "Bad value for %s: %s", Option->Name, Value);
            return STATUS_INVALID_PARAMETER;
        }

        /* Debugger switches exclude each other */
        if (!strcmp(Option->Name, "DEBUG") || !strcmp(Option->Name, "NODEBUG") ||
            !strcmp(Option->Name, "CRASHDEBUG"))
        {
            BmpRemoveOption(Result, "DEBUG");
            BmpRemoveOption(Result, "NODEBUG");
            BmpRemoveOption(Result, "CRASHDEBUG");
        }
        else
        {
            BmpRemoveOption(Result, Option->Name);
        }

        if (Value && !strcmp(Option->Name, "SAFEBOOT") && !strcmp(Value, "ALTERNATESHELL"))
        {
            /* The kernel spells it this way */
            BmpAppendOption(Result, sizeof(Result), "SAFEBOOT:MINIMAL(ALTERNATESHELL)");
        }
        else
        {
            BmpAppendOption(Result, sizeof(Result), Token);
        }
    }

    RtlStringCbCopyA(Options->Custom, sizeof(Options->Custom), Result);
    return STATUS_SUCCESS;
}

BOOLEAN
BmOptionsWantSplash(
    _In_ PBM_BOOT_OPTIONS Options)
{
    CHAR Custom[BL_OSL_OPTIONS_LENGTH];

    if (Options->SafeMode != BmSafeModeNone || Options->TextMode)
        return FALSE;

    RtlStringCbCopyA(Custom, sizeof(Custom), Options->Custom);
    return !strstr(Custom, "SOS") &&
           !strstr(Custom, "NOGUIBOOT") &&
           !strstr(Custom, "SAFEBOOT") &&
           !strstr(Custom, "DEBUGPORT=SCREEN");
}

/* Everything the OS loader passes on, in kernel spelling */
VOID
BmBuildLoadOptions(
    _In_ PBM_INSTALLATION Installation,
    _In_ PBM_BOOT_OPTIONS Options,
    _In_ BOOLEAN Splash,
    _Out_writes_(Size) PSTR LoadOptions,
    _In_ ULONG Size)
{
    BM_BOOT_OPTIONS Merged = *Options;
    CHAR Error[96];

    *LoadOptions = ANSI_NULL;
    Merged.Custom[0] = ANSI_NULL;

    /*
     * Install media run live. Setup still copies files with one CPU until
     * the SMP file copy corruption is understood, as the old boot CD did.
     */
    if (Installation->InstallMedia)
        BmParseOptions("MININT ONECPU", &Merged, Error, sizeof(Error));

    switch (Options->SafeMode)
    {
        case BmSafeModeMinimal:
            BmParseOptions("SAFEBOOT:MINIMAL SOS BOOTLOG", &Merged, Error, sizeof(Error));
            break;
        case BmSafeModeNetwork:
            BmParseOptions("SAFEBOOT:NETWORK SOS BOOTLOG", &Merged, Error, sizeof(Error));
            break;
        case BmSafeModeCommandPrompt:
            BmParseOptions("SAFEBOOT:ALTERNATESHELL SOS BOOTLOG", &Merged, Error, sizeof(Error));
            break;
        default:
            break;
    }

    if (Options->TextMode)
        BmParseOptions("SOS", &Merged, Error, sizeof(Error));

    if (Options->Debug)
        BmParseOptions("DEBUG DEBUGPORT=COM1 BAUDRATE=115200", &Merged, Error, sizeof(Error));

    if (Options->LastKnownGood)
        BmParseOptions("LASTKNOWNGOOD", &Merged, Error, sizeof(Error));

    /* What the user typed in the console wins */
    if (Options->Custom[0])
        BmParseOptions(Options->Custom, &Merged, Error, sizeof(Error));

    RtlStringCchCopyA(LoadOptions, Size, Merged.Custom);

    /* The kernel keeps the loader's splash on screen and continues the bar */
    if (Splash)
        BmpAppendOption(LoadOptions, Size, "BOOTLOGO");
}

/* EOF */
