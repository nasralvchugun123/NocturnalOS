/*
 * PROJECT:     NocturnalOS OS Loader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel mode PE image loader: placement, relocation, imports
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <osl.h>

DBG_DEFAULT_CHANNEL(PELOADER);

/* GLOBALS ********************************************************************/

#define OSL_MAX_FORWARD_DEPTH   8

#ifndef COOKIE_MAX
#define COOKIE_MAX              0x0000FFFFFFFFFFFFULL
#endif
#define OSL_DEFAULT_COOKIE      0x00002B992DDFA232ULL

/* FUNCTIONS ******************************************************************/

static
PLIST_ENTRY
OslpLoadOrderList(VOID)
{
    return &OslLoaderBlock->LoaderBlock.LoadOrderListHead;
}

/* Compares an ASCII name with a DTE name (kept as a kernel address) */
static
BOOLEAN
OslpNameMatches(
    _In_z_ PCSTR Name,
    _In_ PCUNICODE_STRING DllName)
{
    PCWSTR Buffer = OslVaToPa(DllName->Buffer);
    ULONG Length = DllName->Length / sizeof(WCHAR);
    ULONG Index;

    for (Index = 0; Index < Length && Name[Index]; Index++)
    {
        if (RtlUpcaseUnicodeChar(Buffer[Index]) != RtlUpcaseUnicodeChar((WCHAR)(UCHAR)Name[Index]))
            return FALSE;
    }

    /* Full match, or the import omits the extension */
    return (Index == Length && !Name[Index]) ||
           (!Name[Index] && Index < Length && Buffer[Index] == L'.');
}

PLDR_DATA_TABLE_ENTRY
OslFindLoadedImage(
    _In_z_ PCSTR BaseName)
{
    PLIST_ENTRY ListHead = OslpLoadOrderList();
    PLIST_ENTRY Entry;

    for (Entry = ListHead->Flink; Entry != ListHead; Entry = Entry->Flink)
    {
        PLDR_DATA_TABLE_ENTRY Dte = CONTAINING_RECORD(Entry, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);

        if (OslpNameMatches(BaseName, &Dte->BaseDllName))
            return Dte;
    }

    return NULL;
}

static
BOOLEAN
OslpMakeUnicodeString(
    _Out_ PUNICODE_STRING String,
    _In_z_ PCSTR Source)
{
    SIZE_T Length = strlen(Source);
    PWCHAR Buffer = BlMmAllocateHeap((Length + 1) * sizeof(WCHAR));

    if (!Buffer)
        return FALSE;

    BlStringToWide(Buffer, (ULONG)Length + 1, Source);
    String->Length = (USHORT)(Length * sizeof(WCHAR));
    String->MaximumLength = (USHORT)((Length + 1) * sizeof(WCHAR));
    String->Buffer = OslPaToVa(Buffer);
    return TRUE;
}

/* Security cookie: replace the link time default with something per boot */
static
VOID
OslpInitializeSecurityCookie(
    _In_ PVOID Base,
    _In_ ULONG SizeOfImage)
{
    PIMAGE_LOAD_CONFIG_DIRECTORY ConfigDirectory;
    ULONG DirectorySize;
    PULONGLONG Cookie;
    ULONGLONG NewCookie;

    ConfigDirectory = RtlImageDirectoryEntryToData(Base, TRUE, IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG, &DirectorySize);
    if (!ConfigDirectory ||
        DirectorySize < RTL_SIZEOF_THROUGH_FIELD(IMAGE_LOAD_CONFIG_DIRECTORY, SecurityCookie) ||
        !ConfigDirectory->SecurityCookie)
    {
        return;
    }

    Cookie = OslVaToPa((PVOID)(ULONG_PTR)ConfigDirectory->SecurityCookie);
    if ((PUCHAR)Cookie < (PUCHAR)Base ||
        (PUCHAR)Cookie + sizeof(*Cookie) > (PUCHAR)Base + SizeOfImage)
    {
        return;
    }

    if (*Cookie != OSL_DEFAULT_COOKIE && *Cookie != 0)
        return;

    NewCookie = ((ULONG_PTR)Cookie ^ BlTimeGetEntropy()) & COOKIE_MAX;
    if (NewCookie == 0 || NewCookie == OSL_DEFAULT_COOKIE)
        NewCookie = OSL_DEFAULT_COOKIE + 1;

    *Cookie = NewCookie;
}

NTSTATUS
OslLoadImage(
    _In_z_ PCSTR Directory,
    _In_z_ PCSTR FileName,
    _In_opt_z_ PCSTR BaseName,
    _In_ TYPE_OF_MEMORY MemoryType,
    _In_ ULONG Flags,
    _Out_ PLDR_DATA_TABLE_ENTRY *DataTableEntry)
{
    CHAR Path[BL_MAX_PATH], FullName[BL_MAX_PATH];
    PUCHAR File, Image;
    ULONG FileSize, Index;
    PIMAGE_NT_HEADERS Nt;
    PIMAGE_SECTION_HEADER Section;
    ULONGLONG Physical, Preferred, Virtual;
    PFN_NUMBER Pages;
    PLDR_DATA_TABLE_ENTRY Dte;
    NTSTATUS Status;

    *DataTableEntry = NULL;

    BlPathCombine(Path, sizeof(Path), Directory, FileName);
    Status = OslLoadFile(Path, LoaderFirmwareTemporary, (PVOID *)&File, &FileSize);
    if (!NT_SUCCESS(Status))
    {
        ERR("Cannot read %s: 0x%lx\n", Path, Status);
        return Status;
    }

    Status = RtlImageNtHeaderEx(0, File, FileSize, &Nt);
    if (!NT_SUCCESS(Status) ||
        Nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        Nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        Nt->OptionalHeader.SizeOfImage == 0 ||
        Nt->OptionalHeader.SizeOfHeaders > FileSize)
    {
        ERR("%s is not an x64 kernel mode image\n", Path);
        BlMmFreeMemory(File);
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    /* Where the image was linked, if that is free and visible, else anywhere low */
    Pages = BL_PAGES(Nt->OptionalHeader.SizeOfImage);
    Preferred = Nt->OptionalHeader.ImageBase & 0xFFFFFFFFULL & ~(ULONGLONG)(EFI_PAGE_SIZE - 1);
    Physical = Preferred;
    if (!Preferred || !NT_SUCCESS(BlMmAllocatePagesAt(MemoryType, Pages, Preferred)))
    {
        Status = BlMmAllocatePages(MemoryType, Pages, &Physical);
        if (!NT_SUCCESS(Status))
        {
            BlMmFreeMemory(File);
            return Status;
        }
    }

    Image = (PUCHAR)(ULONG_PTR)Physical;
    RtlZeroMemory(Image, Pages << EFI_PAGE_SHIFT);
    RtlCopyMemory(Image, File, Nt->OptionalHeader.SizeOfHeaders);

    Section = IMAGE_FIRST_SECTION(Nt);
    for (Index = 0; Index < Nt->FileHeader.NumberOfSections; Index++, Section++)
    {
        ULONG Size = min(Section->SizeOfRawData, Section->Misc.VirtualSize ? Section->Misc.VirtualSize : Section->SizeOfRawData);

        if (Section->VirtualAddress >= Nt->OptionalHeader.SizeOfImage)
            continue;

        Size = min(Size, Nt->OptionalHeader.SizeOfImage - Section->VirtualAddress);
        if (Size && Section->PointerToRawData)
        {
            if (Section->PointerToRawData > FileSize || Size > FileSize - Section->PointerToRawData)
            {
                ERR("%s: section %.8s lies outside the file\n", Path, Section->Name);
                BlMmFreeMemory(File);
                BlMmFreePages(Physical);
                return STATUS_INVALID_IMAGE_FORMAT;
            }

            RtlCopyMemory(Image + Section->VirtualAddress, File + Section->PointerToRawData, Size);
        }
    }

    BlMmFreeMemory(File);

    Nt = RtlImageNtHeader(Image);
    Virtual = Physical | OSL_KSEG0_BASE;

    if (Virtual != Nt->OptionalHeader.ImageBase)
    {
        if (Nt->FileHeader.Characteristics & IMAGE_FILE_RELOCS_STRIPPED)
        {
            ERR("%s cannot be relocated\n", Path);
            BlMmFreePages(Physical);
            return STATUS_CONFLICTING_ADDRESSES;
        }

        Status = (NTSTATUS)LdrRelocateImageWithBias(Image,
                                                    (LONGLONG)(Virtual - Physical),
                                                    "NTLoader",
                                                    STATUS_SUCCESS,
                                                    STATUS_CONFLICTING_ADDRESSES,
                                                    STATUS_INVALID_IMAGE_FORMAT);
        if (!NT_SUCCESS(Status))
        {
            ERR("Relocating %s failed: 0x%lx\n", Path, Status);
            BlMmFreePages(Physical);
            return Status;
        }
    }

    OslpInitializeSecurityCookie(Image, Nt->OptionalHeader.SizeOfImage);

    /* The entry the kernel keeps in its module list */
    Dte = BlMmAllocateHeap(sizeof(*Dte));
    if (!Dte)
    {
        BlMmFreePages(Physical);
        return STATUS_NO_MEMORY;
    }

    /* Paths below the system root are spelled the way the kernel resolves them */
    if (!_strnicmp(Path, OslSystemRoot, strlen(OslSystemRoot)))
        RtlStringCbPrintfA(FullName, sizeof(FullName), "\\SystemRoot\\%s", Path + strlen(OslSystemRoot));
    else
        RtlStringCbCopyA(FullName, sizeof(FullName), Path);

    if (!OslpMakeUnicodeString(&Dte->BaseDllName, BaseName ? BaseName : FileName) ||
        !OslpMakeUnicodeString(&Dte->FullDllName, FullName))
    {
        BlMmFreePages(Physical);
        return STATUS_NO_MEMORY;
    }

    Dte->DllBase = (PVOID)(ULONG_PTR)Virtual;
    Dte->SizeOfImage = Nt->OptionalHeader.SizeOfImage;
    Dte->EntryPoint = Nt->OptionalHeader.AddressOfEntryPoint ?
                      (PVOID)(ULONG_PTR)(Virtual + Nt->OptionalHeader.AddressOfEntryPoint) : NULL;
    Dte->CheckSum = Nt->OptionalHeader.CheckSum;
    Dte->LoadCount = 1;
    Dte->Flags = LDRP_ENTRY_PROCESSED | Flags;
    if (Nt->OptionalHeader.DllCharacteristics & IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY)
        Dte->Flags |= LDRP_IMAGE_INTEGRITY_FORCED;

    InsertTailList(OslpLoadOrderList(), &Dte->InLoadOrderLinks);

    TRACE("%s at %p (phys 0x%I64x), %lu bytes\n", Path, Dte->DllBase, Physical, Dte->SizeOfImage);

    *DataTableEntry = Dte;
    return STATUS_SUCCESS;
}

static
NTSTATUS
OslpLoadDependency(
    _In_z_ PCSTR Directory,
    _In_z_ PCSTR Name,
    _Out_ PLDR_DATA_TABLE_ENTRY *Dte);

/* Address (kernel VA) of an export, following forwarders */
static
NTSTATUS
OslpFindExport(
    _In_z_ PCSTR Directory,
    _In_ PLDR_DATA_TABLE_ENTRY Exporter,
    _In_opt_z_ PCSTR Name,
    _In_ ULONG Hint,
    _In_ ULONG Ordinal,
    _In_ ULONG Depth,
    _Out_ PULONG_PTR Address)
{
    PUCHAR Base = OslVaToPa(Exporter->DllBase);
    PIMAGE_EXPORT_DIRECTORY Exports;
    ULONG ExportSize, FunctionRva;
    PULONG Names, Functions;
    PUSHORT NameOrdinals;

    Exports = RtlImageDirectoryEntryToData(Base, TRUE, IMAGE_DIRECTORY_ENTRY_EXPORT, &ExportSize);
    if (!Exports)
        return STATUS_INVALID_IMAGE_FORMAT;

    Names = (PULONG)(Base + Exports->AddressOfNames);
    NameOrdinals = (PUSHORT)(Base + Exports->AddressOfNameOrdinals);
    Functions = (PULONG)(Base + Exports->AddressOfFunctions);

    if (Name)
    {
        LONG Low = 0, High = (LONG)Exports->NumberOfNames - 1, Middle = -1;

        /* The hint is right as long as the DLL matches the import library */
        if (Hint < Exports->NumberOfNames && !strcmp((PCSTR)(Base + Names[Hint]), Name))
        {
            Middle = (LONG)Hint;
        }
        else
        {
            while (Low <= High)
            {
                LONG Compare;

                Middle = (Low + High) / 2;
                Compare = strcmp((PCSTR)(Base + Names[Middle]), Name);
                if (Compare == 0)
                    break;
                if (Compare < 0)
                    Low = Middle + 1;
                else
                    High = Middle - 1;
            }

            if (Low > High)
                return STATUS_ENTRYPOINT_NOT_FOUND;
        }

        Ordinal = NameOrdinals[Middle];
    }
    else
    {
        Ordinal -= Exports->Base;
    }

    if (Ordinal >= Exports->NumberOfFunctions)
        return STATUS_ORDINAL_NOT_FOUND;

    FunctionRva = Functions[Ordinal];
    if (FunctionRva == 0)
        return STATUS_ENTRYPOINT_NOT_FOUND;

    /* A forwarder is a string inside the export directory: "DLL.Name" or "DLL.#7" */
    if (FunctionRva >= (ULONG)((PUCHAR)Exports - Base) &&
        FunctionRva < (ULONG)((PUCHAR)Exports - Base) + ExportSize)
    {
        PCSTR Forward = (PCSTR)(Base + FunctionRva);
        PCSTR Dot = strrchr(Forward, '.');
        CHAR DllName[64];
        PLDR_DATA_TABLE_ENTRY Target;
        NTSTATUS Status;

        if (!Dot || Dot == Forward || (SIZE_T)(Dot - Forward) >= sizeof(DllName) - 5 ||
            Depth >= OSL_MAX_FORWARD_DEPTH)
        {
            return STATUS_INVALID_IMAGE_FORMAT;
        }

        RtlCopyMemory(DllName, Forward, Dot - Forward);
        DllName[Dot - Forward] = ANSI_NULL;

        /* "NTOSKRNL.RtlZeroMemory" means the loaded ntoskrnl.exe, whatever its extension */
        Target = OslFindLoadedImage(DllName);
        if (!Target)
        {
            if (!strchr(DllName, '.'))
                RtlStringCbCatA(DllName, sizeof(DllName), ".dll");

            Status = OslpLoadDependency(Directory, DllName, &Target);
            if (!NT_SUCCESS(Status))
                return Status;
        }

        if (Dot[1] == '#')
            return OslpFindExport(Directory, Target, NULL, 0, strtoul(Dot + 2, NULL, 10), Depth + 1, Address);

        return OslpFindExport(Directory, Target, Dot + 1, 0, 0, Depth + 1, Address);
    }

    *Address = (ULONG_PTR)Exporter->DllBase + FunctionRva;
    return STATUS_SUCCESS;
}

/* Bound by name: the DLL may already be there under its base name */
static
NTSTATUS
OslpLoadDependency(
    _In_z_ PCSTR Directory,
    _In_z_ PCSTR Name,
    _Out_ PLDR_DATA_TABLE_ENTRY *Dte)
{
    NTSTATUS Status;

    *Dte = OslFindLoadedImage(Name);
    if (*Dte)
        return STATUS_SUCCESS;

    /* Next to the importer, then System32, then the drivers directory */
    Status = OslLoadImage(Directory, Name, NULL, LoaderBootDriver, LDRP_DRIVER_DEPENDENT_DLL, Dte);
    if (Status == STATUS_OBJECT_NAME_NOT_FOUND || Status == STATUS_NOT_FOUND || Status == STATUS_OBJECT_PATH_NOT_FOUND)
    {
        CHAR Drivers[BL_MAX_PATH];

        Status = OslLoadImage(OslSystem32, Name, NULL, LoaderBootDriver, LDRP_DRIVER_DEPENDENT_DLL, Dte);
        if (!NT_SUCCESS(Status))
        {
            BlPathCombine(Drivers, sizeof(Drivers), OslSystem32, "drivers\\");
            Status = OslLoadImage(Drivers, Name, NULL, LoaderBootDriver, LDRP_DRIVER_DEPENDENT_DLL, Dte);
        }
    }

    if (!NT_SUCCESS(Status))
    {
        ERR("Dependency %s not found: 0x%lx\n", Name, Status);
        return Status;
    }

    return OslResolveImports(Directory, *Dte);
}

NTSTATUS
OslResolveImports(
    _In_z_ PCSTR Directory,
    _In_ PLDR_DATA_TABLE_ENTRY DataTableEntry)
{
    PUCHAR Base = OslVaToPa(DataTableEntry->DllBase);
    PIMAGE_IMPORT_DESCRIPTOR Import;
    ULONG ImportSize;
    NTSTATUS Status;

    Import = RtlImageDirectoryEntryToData(Base, TRUE, IMAGE_DIRECTORY_ENTRY_IMPORT, &ImportSize);
    if (!Import)
        return STATUS_SUCCESS;

    for (; Import->Name && Import->FirstThunk; Import++)
    {
        PCSTR DllName = (PCSTR)(Base + Import->Name);
        PIMAGE_THUNK_DATA NameThunk, AddressThunk;
        PLDR_DATA_TABLE_ENTRY Exporter;

        Status = OslpLoadDependency(Directory, DllName, &Exporter);
        if (!NT_SUCCESS(Status))
        {
            ERR("Import %s cannot be loaded\n", DllName);
            return Status;
        }

        AddressThunk = (PIMAGE_THUNK_DATA)(Base + Import->FirstThunk);
        NameThunk = Import->OriginalFirstThunk ?
                    (PIMAGE_THUNK_DATA)(Base + Import->OriginalFirstThunk) : AddressThunk;

        for (; NameThunk->u1.AddressOfData; NameThunk++, AddressThunk++)
        {
            ULONG_PTR Address;

            if (IMAGE_SNAP_BY_ORDINAL(NameThunk->u1.Ordinal))
            {
                Status = OslpFindExport(Directory, Exporter, NULL, 0,
                                        (ULONG)IMAGE_ORDINAL(NameThunk->u1.Ordinal), 0, &Address);
            }
            else
            {
                PIMAGE_IMPORT_BY_NAME ByName = (PIMAGE_IMPORT_BY_NAME)(Base + NameThunk->u1.AddressOfData);

                Status = OslpFindExport(Directory, Exporter, (PCSTR)ByName->Name, ByName->Hint, 0, 0, &Address);
                if (!NT_SUCCESS(Status))
                    ERR("%s!%s not found\n", DllName, (PCSTR)ByName->Name);
            }

            if (!NT_SUCCESS(Status))
                return Status;

            AddressThunk->u1.Function = Address;
        }
    }

    return STATUS_SUCCESS;
}

/* EOF */
