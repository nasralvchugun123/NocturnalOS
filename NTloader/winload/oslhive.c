/*
 * PROJECT:     NocturnalOS OS Loader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     SYSTEM hive, control set, NLS tables and the boot driver list
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <osl.h>
#include <cmlib.h>
#include <internal/cmboot.h>

DBG_DEFAULT_CHANNEL(REGISTRY);

/* GLOBALS ********************************************************************/

/* Defined by the shared boot code in cmboot.c */
extern ULONG InitSafeBootMode;

static CMHIVE OslpSystemHive;
static HCELL_INDEX OslpControlSet = HCELL_NIL;

/* FUNCTIONS ******************************************************************/

/* cmlib allocations: loader heap, the boot driver list goes to the kernel */
PVOID
NTAPI
CmpAllocate(
    _In_ SIZE_T Size,
    _In_ BOOLEAN Paged,
    _In_ ULONG Tag)
{
    UNREFERENCED_PARAMETER(Paged);
    UNREFERENCED_PARAMETER(Tag);
    return BlMmAllocateHeap(Size);
}

VOID
NTAPI
CmpFree(
    _In_ PVOID Ptr,
    _In_ ULONG Quota)
{
    UNREFERENCED_PARAMETER(Quota);
    BlMmFreeHeap(Ptr);
}

static
PHHIVE
OslpHive(VOID)
{
    return &OslpSystemHive.Hive;
}

static
BOOLEAN
OslpInitializeHive(
    _In_ PVOID Base,
    _In_ BOOLEAN Alternate)
{
    NTSTATUS Status;
    CM_CHECK_REGISTRY_STATUS Check;

    RtlZeroMemory(&OslpSystemHive, sizeof(OslpSystemHive));

    Status = HvInitialize(OslpHive(),
                          HINIT_FLAT,
                          0,
                          Alternate ? HFILE_TYPE_ALTERNATE : HFILE_TYPE_PRIMARY,
                          Base,
                          CmpAllocate,
                          CmpFree,
                          NULL,
                          NULL,
                          NULL,
                          NULL,
                          1,
                          NULL);
    if (!NT_SUCCESS(Status))
    {
        ERR("HvInitialize failed: 0x%lx\n", Status);
        return FALSE;
    }

    /* Volatile keys of the last run are not valid any more */
    Check = CmCheckRegistry(&OslpSystemHive,
                            CM_CHECK_REGISTRY_BOOTLOADER_PURGE_VOLATILES | CM_CHECK_REGISTRY_VALIDATE_HIVE);
    if (!CM_CHECK_REGISTRY_SUCCESS(Check))
    {
        ERR("The hive is damaged (check %lu)\n", Check);
        return FALSE;
    }

    return TRUE;
}

VOID
OslLoadSystemHive(VOID)
{
    CHAR Path[BL_MAX_PATH];
    UNICODE_STRING SetName;
    BOOLEAN AutoSelect, Alternate = FALSE;
    PVOID Base = NULL;
    ULONG Size = 0;
    NTSTATUS Status;

    BlPathCombine(Path, sizeof(Path), OslSystem32, "config\\SYSTEM");
    Status = OslLoadFile(Path, LoaderRegistryData, &Base, &Size);

    if (!NT_SUCCESS(Status) || Size < HBLOCK_SIZE || !OslpInitializeHive(Base, FALSE))
    {
        /* The mirror copy written at the end of every successful flush */
        WARN("SYSTEM hive unusable (0x%lx), trying SYSTEM.ALT\n", Status);
        if (Base)
            BlMmFreeMemory(Base);

        BlPathCombine(Path, sizeof(Path), OslSystem32, "config\\SYSTEM.ALT");
        Status = OslLoadFile(Path, LoaderRegistryData, &Base, &Size);
        if (!NT_SUCCESS(Status) || Size < HBLOCK_SIZE || !OslpInitializeHive(Base, TRUE))
            OslFatalError("The SYSTEM registry hive is missing or damaged, and so is SYSTEM.ALT.");

        Alternate = TRUE;
    }

    /* Tell the kernel the primary hive needs to be rewritten */
    if (Alternate)
        ((PHBASE_BLOCK)Base)->BootRecover = HBOOT_BOOT_RECOVERED_BY_ALTERNATE_HIVE;

    OslLoaderBlock->LoaderBlock.RegistryBase = OslPaToVa(Base);
    OslLoaderBlock->LoaderBlock.RegistryLength = Size;

    /* Default, or the set of the last start that reached the desktop */
    RtlInitUnicodeString(&SetName,
                         (OslParameters.Flags & BL_OSL_FLAG_LAST_KNOWN_GOOD) || OslHasOption("LASTKNOWNGOOD") ?
                         L"LastKnownGood" : L"Default");

    OslpControlSet = CmpFindControlSet(OslpHive(), OslpHive()->BaseBlock->RootCell, &SetName, &AutoSelect);
    if (OslpControlSet == HCELL_NIL)
        OslFatalError("The registry has no '%wZ' control set.", &SetName);

    TRACE("Control set %wZ is cell 0x%lx\n", &SetName, OslpControlSet);
}

/* Key below the control set, path with backslashes */
static
HCELL_INDEX
OslpOpenKey(
    _In_ HCELL_INDEX Parent,
    _In_z_ PCWSTR Path)
{
    WCHAR Component[64];
    UNICODE_STRING Name;
    HCELL_INDEX Cell = Parent;

    while (*Path && Cell != HCELL_NIL)
    {
        PCM_KEY_NODE Node;
        ULONG Length = 0;

        while (Path[Length] && Path[Length] != L'\\' && Length < RTL_NUMBER_OF(Component) - 1)
        {
            Component[Length] = Path[Length];
            Length++;
        }
        Component[Length] = UNICODE_NULL;
        Path += Length;
        if (*Path == L'\\')
            Path++;

        Node = (PCM_KEY_NODE)HvGetCell(OslpHive(), Cell);
        if (!Node)
            return HCELL_NIL;

        RtlInitUnicodeString(&Name, Component);
        Cell = CmpFindSubKeyByName(OslpHive(), Node, &Name);
    }

    return Cell;
}

/* REG_SZ value as a string, empty on any trouble */
static
BOOLEAN
OslpQueryString(
    _In_ HCELL_INDEX KeyCell,
    _In_z_ PCWSTR ValueName,
    _Out_writes_(Count) PWCHAR Buffer,
    _In_ ULONG Count)
{
    PCM_KEY_NODE Node;
    PCM_KEY_VALUE Value;
    HCELL_INDEX ValueCell;
    UNICODE_STRING Name;
    PWCHAR Data;
    ULONG Length;

    Buffer[0] = UNICODE_NULL;
    if (KeyCell == HCELL_NIL)
        return FALSE;

    Node = (PCM_KEY_NODE)HvGetCell(OslpHive(), KeyCell);
    if (!Node)
        return FALSE;

    RtlInitUnicodeString(&Name, ValueName);
    ValueCell = CmpFindValueByName(OslpHive(), Node, &Name);
    if (ValueCell == HCELL_NIL)
        return FALSE;

    Value = (PCM_KEY_VALUE)HvGetCell(OslpHive(), ValueCell);
    if (!Value || (Value->Type != REG_SZ && Value->Type != REG_EXPAND_SZ))
        return FALSE;

    Data = (PWCHAR)CmpValueToData(OslpHive(), Value, &Length);
    if (!Data)
        return FALSE;

    Length = min(Length / sizeof(WCHAR), Count - 1);
    RtlCopyMemory(Buffer, Data, Length * sizeof(WCHAR));
    Buffer[Length] = UNICODE_NULL;

    /* Stored strings usually carry their terminator */
    while (Length && Buffer[Length - 1] == UNICODE_NULL)
        Length--;

    return Length != 0;
}

/* "ACP" = "1252", "1252" = "c_1252.nls" */
static
VOID
OslpGetNlsFileName(
    _In_ HCELL_INDEX KeyCell,
    _In_z_ PCWSTR Selector,
    _In_z_ PCSTR Default,
    _Out_writes_(Size) PSTR FileName,
    _In_ ULONG Size)
{
    WCHAR Id[32], Name[64];

    if (OslpQueryString(KeyCell, Selector, Id, RTL_NUMBER_OF(Id)) &&
        OslpQueryString(KeyCell, Id, Name, RTL_NUMBER_OF(Name)))
    {
        BlWideToString(FileName, Size, Name);
    }
    else
    {
        WARN("NLS %S not in the registry, using %s\n", Selector, Default);
        RtlStringCchCopyA(FileName, Size, Default);
    }
}

/*
 * The kernel expects the ANSI, OEM and case tables back to back in one
 * LoaderNlsData run, each starting on a page.
 */
VOID
OslLoadNlsData(VOID)
{
    HCELL_INDEX CodePage, Language;
    CHAR Ansi[64], Oem[64], Case[64], Path[BL_MAX_PATH];
    PVOID Files[3] = { NULL, NULL, NULL };
    ULONG Sizes[3] = { 0, 0, 0 };
    PCSTR Names[3];
    PUCHAR Block;
    ULONG Index, Offsets[3], Total = 0;
    BOOLEAN SameOem;
    NTSTATUS Status;

    CodePage = OslpOpenKey(OslpControlSet, L"Control\\NLS\\CodePage");
    Language = OslpOpenKey(OslpControlSet, L"Control\\NLS\\Language");

    OslpGetNlsFileName(CodePage, L"ACP", "c_1252.nls", Ansi, sizeof(Ansi));
    OslpGetNlsFileName(CodePage, L"OEMCP", "c_437.nls", Oem, sizeof(Oem));
    OslpGetNlsFileName(Language, L"Default", "l_intl.nls", Case, sizeof(Case));

    SameOem = (_stricmp(Ansi, Oem) == 0);
    Names[0] = Ansi;
    Names[1] = Oem;
    Names[2] = Case;

    for (Index = 0; Index < 3; Index++)
    {
        if (Index == 1 && SameOem)
            continue;

        BlPathCombine(Path, sizeof(Path), OslSystem32, Names[Index]);
        Status = OslLoadFile(Path, LoaderFirmwareTemporary, &Files[Index], &Sizes[Index]);
        if (!NT_SUCCESS(Status))
            OslFatalError("The language table %s cannot be read (0x%08lx).", Path, Status);
    }

    for (Index = 0; Index < 3; Index++)
    {
        Offsets[Index] = Total;
        Total += (ULONG)(BL_PAGES(Sizes[Index]) << EFI_PAGE_SHIFT);
    }

    Block = BlMmAllocateMemory(Total, LoaderNlsData);
    if (!Block)
        OslFatalError("Out of memory for the language tables.");

    for (Index = 0; Index < 3; Index++)
    {
        if (!Files[Index])
            continue;

        RtlCopyMemory(Block + Offsets[Index], Files[Index], Sizes[Index]);
        BlMmFreeMemory(Files[Index]);
    }

    OslLoaderBlock->NlsData.AnsiCodePageData = OslPaToVa(Block + Offsets[0]);
    OslLoaderBlock->NlsData.OemCodePageData = OslPaToVa(Block + (SameOem ? Offsets[0] : Offsets[1]));
    OslLoaderBlock->NlsData.UnicodeCodePageData = OslPaToVa(Block + Offsets[2]);

    TRACE("NLS %s %s %s, %lu bytes\n", Ansi, Oem, Case, Total);
}

/* Drivers the kernel needs before it can read the disk itself */
VOID
OslBuildBootDriverList(
    _In_opt_z_ PCWSTR BootFileSystem)
{
    PLIST_ENTRY ListHead = &OslLoaderBlock->LoaderBlock.BootDriverListHead;

    /* cmboot leaves out what is not marked safe for the mode */
    InitSafeBootMode = OslSafeBootMode;

    if (!CmpFindDrivers(OslpHive(), OslpControlSet, BootLoad, BootFileSystem, ListHead) ||
        !CmpSortDriverList(OslpHive(), OslpControlSet, ListHead) ||
        !CmpResolveDriverDependencies(ListHead))
    {
        CmpFreeDriverList(OslpHive(), ListHead);
        OslFatalError("The boot driver list in the registry is damaged.");
    }
}

/* EOF */
