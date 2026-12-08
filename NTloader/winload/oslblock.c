/*
 * PROJECT:     NocturnalOS OS Loader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Loader parameter block: allocation and final conversion
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <osl.h>

DBG_DEFAULT_CHANNEL(WINDOWS);

/* GLOBALS ********************************************************************/

POSL_LOADER_BLOCK OslLoaderBlock;

/* Options only the loader acts on, the kernel never sees them */
static const PCSTR OslpLoaderOnlyOptions[] = { "LASTKNOWNGOOD", "KERNEL", "HAL" };

/* FUNCTIONS ******************************************************************/

VOID
OslInitializeLoaderBlock(VOID)
{
    PLOADER_PARAMETER_BLOCK LoaderBlock;
    PLOADER_PARAMETER_EXTENSION Extension;

    OslLoaderBlock = BlMmAllocateMemory(sizeof(OSL_LOADER_BLOCK), LoaderSystemBlock);
    if (!OslLoaderBlock)
        OslFatalError("Out of memory for the loader block.");

    RtlZeroMemory(OslLoaderBlock, sizeof(OSL_LOADER_BLOCK));
    LoaderBlock = &OslLoaderBlock->LoaderBlock;
    Extension = &OslLoaderBlock->Extension;

    InitializeListHead(&LoaderBlock->LoadOrderListHead);
    InitializeListHead(&LoaderBlock->MemoryDescriptorListHead);
    InitializeListHead(&LoaderBlock->BootDriverListHead);

    LoaderBlock->Extension = Extension;
    LoaderBlock->NlsData = &OslLoaderBlock->NlsData;
    LoaderBlock->ArcDiskInformation = &OslLoaderBlock->ArcDiskInformation;
    InitializeListHead(&OslLoaderBlock->ArcDiskInformation.DiskSignatureListHead);

    /* The kernel checks for at least a Server 2003 loader block */
    Extension->Size = sizeof(LOADER_PARAMETER_EXTENSION);
    Extension->MajorVersion = 5;
    Extension->MinorVersion = 2;
    Extension->Profile.Status = 2;
    Extension->BootViaWinload = 1;
    Extension->BootViaEFI = 1;
    InitializeListHead(&Extension->FirmwareDescriptorListHead);
    InitializeListHead(&Extension->BootApplicationPersistentData);

#if (NTDDI_VERSION >= NTDDI_LONGHORN)
    LoaderBlock->FirmwareInformation.FirmwareTypeEfi = 1;
#endif

    OslLoaderBlock->PerformanceData.StartTime = __rdtsc();
}

/* Configuration tree nodes point at each other and at their data */
static
VOID
OslpConvertConfigurationTree(
    _In_opt_ PCONFIGURATION_COMPONENT_DATA Node)
{
    while (Node)
    {
        PCONFIGURATION_COMPONENT_DATA Next = Node->Sibling;

        if (Node->Child)
            OslpConvertConfigurationTree(Node->Child);

        Node->Parent = OslPaToVa(Node->Parent);
        Node->Child = OslPaToVa(Node->Child);
        Node->Sibling = OslPaToVa(Node->Sibling);
        Node->ConfigurationData = OslPaToVa(Node->ConfigurationData);
        Node->ComponentEntry.Identifier = OslPaToVa(Node->ComponentEntry.Identifier);

        Node = Next;
    }
}

/* LoadOptions without the loader's own switches */
static
VOID
OslpCopyKernelOptions(
    _Out_writes_(Size) PSTR Destination,
    _In_ ULONG Size)
{
    PCSTR Token = OslParameters.LoadOptions;

    *Destination = ANSI_NULL;

    while (*Token)
    {
        PCSTR End;
        ULONG Index, Length;
        BOOLEAN LoaderOnly = FALSE;

        while (*Token == ' ')
            Token++;
        for (End = Token; *End && *End != ' '; End++);
        Length = (ULONG)(End - Token);
        if (!Length)
            break;

        for (Index = 0; Index < RTL_NUMBER_OF(OslpLoaderOnlyOptions); Index++)
        {
            SIZE_T NameLength = strlen(OslpLoaderOnlyOptions[Index]);

            if (Length >= NameLength && !_strnicmp(Token, OslpLoaderOnlyOptions[Index], NameLength) &&
                (Length == NameLength || Token[NameLength] == '='))
            {
                LoaderOnly = TRUE;
            }
        }

        if (!LoaderOnly)
        {
            if (*Destination)
                RtlStringCchCatA(Destination, Size, " ");
            RtlStringCchCatNA(Destination, Size, Token, Length);
        }

        Token = End;
    }
}

static
PCSTR
OslpArcNameOfHandle(
    _In_ EFI_HANDLE Handle)
{
    PBL_BLOCK_DEVICE Device = Handle ? BlDeviceFromHandle(Handle) : NULL;

    return Device ? Device->ArcName : "multi(0)disk(0)rdisk(0)partition(1)";
}

/*
 * Last step before the address space is built: fill in the strings and
 * turn every pointer the kernel follows into a KSEG0 address.
 */
VOID
OslFinalizeLoaderBlock(VOID)
{
    PLOADER_PARAMETER_BLOCK LoaderBlock = &OslLoaderBlock->LoaderBlock;
    PLOADER_PARAMETER_EXTENSION Extension = &OslLoaderBlock->Extension;

    OslpCopyKernelOptions(OslLoaderBlock->LoadOptions, sizeof(OslLoaderBlock->LoadOptions));
    RtlStringCbCopyA(OslLoaderBlock->ArcBootDeviceName, sizeof(OslLoaderBlock->ArcBootDeviceName),
                     OslpArcNameOfHandle(OslParameters.OsDevice));
    RtlStringCbCopyA(OslLoaderBlock->ArcHalDeviceName, sizeof(OslLoaderBlock->ArcHalDeviceName),
                     OslpArcNameOfHandle(OslParameters.SystemDevice));
    RtlStringCbCopyA(OslLoaderBlock->NtBootPathName, sizeof(OslLoaderBlock->NtBootPathName), OslSystemRoot);
    RtlStringCbCopyA(OslLoaderBlock->NtHalPathName, sizeof(OslLoaderBlock->NtHalPathName), "\\");

    TRACE("Boot device %s, system partition %s, options '%s'\n",
          OslLoaderBlock->ArcBootDeviceName, OslLoaderBlock->ArcHalDeviceName,
          OslLoaderBlock->LoadOptions);

    LoaderBlock->LoadOptions = OslPaToVa(OslLoaderBlock->LoadOptions);
    LoaderBlock->ArcBootDeviceName = OslPaToVa(OslLoaderBlock->ArcBootDeviceName);
    LoaderBlock->ArcHalDeviceName = OslPaToVa(OslLoaderBlock->ArcHalDeviceName);
    LoaderBlock->NtBootPathName = OslPaToVa(OslLoaderBlock->NtBootPathName);
    LoaderBlock->NtHalPathName = OslPaToVa(OslLoaderBlock->NtHalPathName);

    OslListPaToVa(&LoaderBlock->LoadOrderListHead);
    OslListPaToVa(&LoaderBlock->BootDriverListHead);

    OslListPaToVa(&OslLoaderBlock->ArcDiskInformation.DiskSignatureListHead);
    LoaderBlock->ArcDiskInformation = OslPaToVa(&OslLoaderBlock->ArcDiskInformation);

    OslpConvertConfigurationTree(LoaderBlock->ConfigurationRoot);
    LoaderBlock->ConfigurationRoot = OslPaToVa(LoaderBlock->ConfigurationRoot);

    LoaderBlock->NlsData = OslPaToVa(&OslLoaderBlock->NlsData);

    OslLoaderBlock->PerformanceData.EndTime = __rdtsc();
    Extension->LoaderPerformanceData = OslPaToVa(&OslLoaderBlock->PerformanceData);
    OslListPaToVa(&Extension->BootApplicationPersistentData);
    OslListPaToVa(&Extension->FirmwareDescriptorListHead);
    LoaderBlock->Extension = OslPaToVa(Extension);
}

/* EOF */
