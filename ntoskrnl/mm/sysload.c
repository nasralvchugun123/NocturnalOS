/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Loading and unloading of system images (drivers, DLLs)
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * A system image is read through an image section mapped in system space,
 * copied into resident pages of its own system PTE range, relocated, linked
 * against the images it imports and finally write protected section by
 * section. The loaded module list is protected by PsLoadedModuleResource for
 * writers and PsLoadedModuleSpinLock for lookups at raised IRQL.
 */

/* GLOBALS *******************************************************************/

LIST_ENTRY PsLoadedModuleList;
ERESOURCE PsLoadedModuleResource;
KSPIN_LOCK PsLoadedModuleSpinLock;
ULONG_PTR PsNtosImageBase;

#define MI_DEFAULT_SECURITY_COOKIE          0x00002B992DDFA232ULL

static UNICODE_STRING MiServicesKeyName =
    RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\");

/* LOADED MODULE LIST ********************************************************/

VOID
NTAPI
MiProcessLoaderEntry(
    _In_ PLDR_DATA_TABLE_ENTRY LdrEntry,
    _In_ BOOLEAN Insert)
{
    KIRQL OldIrql;

    KeEnterCriticalRegion();
    ExAcquireResourceExclusiveLite(&PsLoadedModuleResource, TRUE);
    KeAcquireSpinLock(&PsLoadedModuleSpinLock, &OldIrql);

    if (Insert) InsertTailList(&PsLoadedModuleList, &LdrEntry->InLoadOrderLinks);
    else RemoveEntryList(&LdrEntry->InLoadOrderLinks);

    KeReleaseSpinLock(&PsLoadedModuleSpinLock, OldIrql);
    ExReleaseResourceLite(&PsLoadedModuleResource);
    KeLeaveCriticalRegion();
}

PLDR_DATA_TABLE_ENTRY
NTAPI
MiLookupDataTableEntry(
    _In_ PVOID Address)
{
    PLDR_DATA_TABLE_ENTRY LdrEntry;
    PLIST_ENTRY Entry;

    for (Entry = PsLoadedModuleList.Flink; Entry != &PsLoadedModuleList; Entry = Entry->Flink)
    {
        LdrEntry = CONTAINING_RECORD(Entry, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
        if (((ULONG_PTR)Address >= (ULONG_PTR)LdrEntry->DllBase) &&
            ((ULONG_PTR)Address < (ULONG_PTR)LdrEntry->DllBase + LdrEntry->SizeOfImage))
        {
            return LdrEntry;
        }
    }

    return NULL;
}

static
PLDR_DATA_TABLE_ENTRY
MiFindLoadedImage(
    _In_ PCUNICODE_STRING BaseName)
{
    PLDR_DATA_TABLE_ENTRY LdrEntry;
    PLIST_ENTRY Entry;

    for (Entry = PsLoadedModuleList.Flink; Entry != &PsLoadedModuleList; Entry = Entry->Flink)
    {
        LdrEntry = CONTAINING_RECORD(Entry, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
        if (RtlEqualUnicodeString(BaseName, &LdrEntry->BaseDllName, TRUE)) return LdrEntry;
    }

    return NULL;
}

CODE_SEG("INIT")
BOOLEAN
NTAPI
MiInitializeLoadedModuleList(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    PLDR_DATA_TABLE_ENTRY LdrEntry, NewEntry;
    PLIST_ENTRY Entry;
    ULONG Index = 0;

    ExInitializeResourceLite(&PsLoadedModuleResource);
    KeInitializeSpinLock(&PsLoadedModuleSpinLock);
    InitializeListHead(&PsLoadedModuleList);

    for (Entry = LoaderBlock->LoadOrderListHead.Flink;
         Entry != &LoaderBlock->LoadOrderListHead;
         Entry = Entry->Flink)
    {
        LdrEntry = CONTAINING_RECORD(Entry, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
        if (!RtlImageNtHeader(LdrEntry->DllBase)) continue;

        NewEntry = ExAllocatePoolWithTag(NonPagedPool,
                                         sizeof(LDR_DATA_TABLE_ENTRY) +
                                         LdrEntry->BaseDllName.MaximumLength + sizeof(UNICODE_NULL),
                                         TAG_MODULE_OBJECT);
        if (!NewEntry) return FALSE;

        *NewEntry = *LdrEntry;

        NewEntry->FullDllName.Buffer = ExAllocatePoolWithTag(PagedPool,
                                                             LdrEntry->FullDllName.MaximumLength + sizeof(UNICODE_NULL),
                                                             TAG_LDR_WSTR);
        if (!NewEntry->FullDllName.Buffer)
        {
            ExFreePoolWithTag(NewEntry, TAG_MODULE_OBJECT);
            return FALSE;
        }

        RtlCopyMemory(NewEntry->FullDllName.Buffer, LdrEntry->FullDllName.Buffer, LdrEntry->FullDllName.MaximumLength);
        NewEntry->FullDllName.Buffer[NewEntry->FullDllName.Length / sizeof(WCHAR)] = UNICODE_NULL;

        NewEntry->BaseDllName.Buffer = (PWSTR)(NewEntry + 1);
        RtlCopyMemory(NewEntry->BaseDllName.Buffer, LdrEntry->BaseDllName.Buffer, LdrEntry->BaseDllName.MaximumLength);
        NewEntry->BaseDllName.Buffer[NewEntry->BaseDllName.Length / sizeof(WCHAR)] = UNICODE_NULL;

        NewEntry->LoadedImports = MM_SYSLDR_BOOT_LOADED;

        InsertTailList(&PsLoadedModuleList, &NewEntry->InLoadOrderLinks);

        if (Index == 0)
        {
            MiKernelLdrEntry = NewEntry;
            PsNtosImageBase = (ULONG_PTR)NewEntry->DllBase;
        }
        else if (Index == 1)
        {
            MiHalLdrEntry = NewEntry;
        }
        Index++;
    }

    return TRUE;
}

CODE_SEG("INIT")
VOID
NTAPI
MiReloadBootLoadedDrivers(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    //
    // Boot drivers stay where the loader put them; that memory is never
    // returned by MmFreeLoaderBlock
    //
    UNREFERENCED_PARAMETER(LoaderBlock);
    MiBootDriversRelocated = TRUE;
}

/* EXPORT LOOKUP *************************************************************/

static
USHORT
MiNameToOrdinal(
    _In_ PCSTR ExportName,
    _In_ PVOID DllBase,
    _In_ ULONG NumberOfNames,
    _In_ PULONG NameTable,
    _In_ PUSHORT OrdinalTable,
    _In_ ULONG Hint)
{
    LONG Low, Middle, High, Result;

    //
    // The hint is right most of the time
    //
    if ((Hint < NumberOfNames) && !strcmp(ExportName, (PCHAR)DllBase + NameTable[Hint]))
    {
        return OrdinalTable[Hint];
    }

    Low = 0;
    High = (LONG)NumberOfNames - 1;
    while (High >= Low)
    {
        Middle = (Low + High) >> 1;
        Result = strcmp(ExportName, (PCHAR)DllBase + NameTable[Middle]);
        if (Result < 0) High = Middle - 1;
        else if (Result > 0) Low = Middle + 1;
        else return OrdinalTable[Middle];
    }

    return (USHORT)-1;
}

NTSTATUS
NTAPI
RtlpFindExportedRoutineByName(
    _In_ PVOID ImageBase,
    _In_ PCSTR ExportName,
    _Out_ PVOID *Function,
    _Out_opt_ PBOOLEAN IsForwarder,
    _In_ NTSTATUS NotFoundStatus)
{
    PIMAGE_EXPORT_DIRECTORY ExportDirectory;
    PULONG NameTable, FunctionTable;
    PUSHORT OrdinalTable;
    ULONG ExportSize;
    USHORT Ordinal;
    PVOID Address;

    ExportDirectory = RtlImageDirectoryEntryToData(ImageBase, TRUE, IMAGE_DIRECTORY_ENTRY_EXPORT, &ExportSize);
    if (!ExportDirectory) return NotFoundStatus;

    NameTable = (PULONG)((ULONG_PTR)ImageBase + ExportDirectory->AddressOfNames);
    OrdinalTable = (PUSHORT)((ULONG_PTR)ImageBase + ExportDirectory->AddressOfNameOrdinals);
    FunctionTable = (PULONG)((ULONG_PTR)ImageBase + ExportDirectory->AddressOfFunctions);

    Ordinal = MiNameToOrdinal(ExportName, ImageBase, ExportDirectory->NumberOfNames, NameTable, OrdinalTable, 0);
    if (Ordinal >= ExportDirectory->NumberOfFunctions) return NotFoundStatus;

    Address = (PVOID)((ULONG_PTR)ImageBase + FunctionTable[Ordinal]);

    if (IsForwarder)
    {
        *IsForwarder = ((ULONG_PTR)Address >= (ULONG_PTR)ExportDirectory) &&
                       ((ULONG_PTR)Address < (ULONG_PTR)ExportDirectory + ExportSize);
    }

    *Function = Address;
    return STATUS_SUCCESS;
}

PVOID
NTAPI
RtlFindExportedRoutineByName(
    _In_ PVOID ImageBase,
    _In_ PCSTR ExportName)
{
    PVOID Function;
    BOOLEAN IsForwarder = FALSE;

    if (!NT_SUCCESS(RtlpFindExportedRoutineByName(ImageBase, ExportName, &Function, &IsForwarder,
                                                  STATUS_PROCEDURE_NOT_FOUND)) ||
        IsForwarder)
    {
        return NULL;
    }

    return Function;
}

PVOID
NTAPI
MiFindExportedRoutineByName(
    _In_ PVOID DllBase,
    _In_ PANSI_STRING ExportName)
{
    return RtlFindExportedRoutineByName(DllBase, ExportName->Buffer);
}

PVOID
NTAPI
MmGetSystemRoutineAddress(
    _In_ PUNICODE_STRING SystemRoutineName)
{
    ANSI_STRING AnsiName;
    PVOID Address = NULL;

    if (!NT_SUCCESS(RtlUnicodeStringToAnsiString(&AnsiName, SystemRoutineName, TRUE))) return NULL;

    KeEnterCriticalRegion();
    ExAcquireResourceSharedLite(&PsLoadedModuleResource, TRUE);

    if (MiKernelLdrEntry) Address = RtlFindExportedRoutineByName(MiKernelLdrEntry->DllBase, AnsiName.Buffer);
    if (!Address && MiHalLdrEntry) Address = RtlFindExportedRoutineByName(MiHalLdrEntry->DllBase, AnsiName.Buffer);

    ExReleaseResourceLite(&PsLoadedModuleResource);
    KeLeaveCriticalRegion();

    RtlFreeAnsiString(&AnsiName);
    return Address;
}

/* IMPORT SNAPPING ***********************************************************/

NTSTATUS
NTAPI
MiSnapThunk(
    _In_ PVOID DllBase,
    _In_ PVOID ImageBase,
    _In_ PIMAGE_THUNK_DATA Name,
    _In_ PIMAGE_THUNK_DATA Address,
    _In_ PIMAGE_EXPORT_DIRECTORY ExportDirectory,
    _In_ ULONG ExportSize,
    _In_ BOOLEAN SnapForwarder,
    _Out_ PCHAR *MissingApi)
{
    PIMAGE_IMPORT_BY_NAME NameImport;
    PULONG NameTable, FunctionTable;
    PUSHORT OrdinalTable;
    ULONG Ordinal, Depth;
    ULONG_PTR Function;
    PCHAR Forwarder, Dot;
    PLDR_DATA_TABLE_ENTRY LdrEntry;
    PIMAGE_EXPORT_DIRECTORY ForwardExports;
    ULONG ForwardExportSize;
    PLIST_ENTRY Entry;
    ANSI_STRING DllName;
    UNICODE_STRING DllNameU;
    NTSTATUS Status;

    NameTable = (PULONG)((ULONG_PTR)DllBase + ExportDirectory->AddressOfNames);
    OrdinalTable = (PUSHORT)((ULONG_PTR)DllBase + ExportDirectory->AddressOfNameOrdinals);
    FunctionTable = (PULONG)((ULONG_PTR)DllBase + ExportDirectory->AddressOfFunctions);

    if (IMAGE_SNAP_BY_ORDINAL(Name->u1.Ordinal))
    {
        Ordinal = (ULONG)(IMAGE_ORDINAL(Name->u1.Ordinal) - ExportDirectory->Base);
        if (*MissingApi) RtlStringCbPrintfA(*MissingApi, MAXIMUM_FILENAME_LENGTH, "#%lu", Ordinal);
    }
    else
    {
        NameImport = (PIMAGE_IMPORT_BY_NAME)((ULONG_PTR)ImageBase + Name->u1.AddressOfData);
        if (*MissingApi) RtlStringCbCopyA(*MissingApi, MAXIMUM_FILENAME_LENGTH, (PCHAR)NameImport->Name);

        Ordinal = MiNameToOrdinal((PCHAR)NameImport->Name, DllBase, ExportDirectory->NumberOfNames,
                                  NameTable, OrdinalTable, NameImport->Hint);
    }

    if (Ordinal >= ExportDirectory->NumberOfFunctions) return STATUS_DRIVER_ENTRYPOINT_NOT_FOUND;

    Function = (ULONG_PTR)DllBase + FunctionTable[Ordinal];

    //
    // A forwarder names "Module.Export"; it may lead to another forwarder
    //
    for (Depth = 0;
         (Function >= (ULONG_PTR)ExportDirectory) && (Function < (ULONG_PTR)ExportDirectory + ExportSize);
         Depth++)
    {
        if (SnapForwarder || (Depth >= 8)) return STATUS_DRIVER_ENTRYPOINT_NOT_FOUND;

        Forwarder = (PCHAR)Function;
        Dot = strchr(Forwarder, '.');
        if (!Dot) return STATUS_DRIVER_ENTRYPOINT_NOT_FOUND;

        DllName.Buffer = Forwarder;
        DllName.Length = DllName.MaximumLength = (USHORT)(Dot - Forwarder);
        Status = RtlAnsiStringToUnicodeString(&DllNameU, &DllName, TRUE);
        if (!NT_SUCCESS(Status)) return Status;

        Status = STATUS_DRIVER_ENTRYPOINT_NOT_FOUND;
        for (Entry = PsLoadedModuleList.Flink; Entry != &PsLoadedModuleList; Entry = Entry->Flink)
        {
            UNICODE_STRING Prefix;

            LdrEntry = CONTAINING_RECORD(Entry, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
            if (LdrEntry->BaseDllName.Length <= DllNameU.Length) continue;
            if (LdrEntry->BaseDllName.Buffer[DllNameU.Length / sizeof(WCHAR)] != L'.') continue;

            Prefix.Buffer = LdrEntry->BaseDllName.Buffer;
            Prefix.Length = Prefix.MaximumLength = DllNameU.Length;
            if (!RtlEqualUnicodeString(&Prefix, &DllNameU, TRUE)) continue;

            ForwardExports = RtlImageDirectoryEntryToData(LdrEntry->DllBase, TRUE,
                                                          IMAGE_DIRECTORY_ENTRY_EXPORT, &ForwardExportSize);
            if (!ForwardExports) break;

            //
            // Resolve the target by name ("Module.Name") or by ordinal
            // ("Module.#123") directly in its export table
            //
            {
                PULONG FwdNames = (PULONG)((ULONG_PTR)LdrEntry->DllBase + ForwardExports->AddressOfNames);
                PUSHORT FwdOrdinals = (PUSHORT)((ULONG_PTR)LdrEntry->DllBase + ForwardExports->AddressOfNameOrdinals);
                PULONG FwdFunctions = (PULONG)((ULONG_PTR)LdrEntry->DllBase + ForwardExports->AddressOfFunctions);
                ULONG FwdOrdinal;
                ULONG_PTR Target;

                if (Dot[1] == '#')
                {
                    FwdOrdinal = (ULONG)strtoul(Dot + 2, NULL, 10) - ForwardExports->Base;
                }
                else
                {
                    FwdOrdinal = MiNameToOrdinal(Dot + 1, LdrEntry->DllBase, ForwardExports->NumberOfNames,
                                                 FwdNames, FwdOrdinals, 0);
                }

                if (FwdOrdinal >= ForwardExports->NumberOfFunctions) break;

                Target = (ULONG_PTR)LdrEntry->DllBase + FwdFunctions[FwdOrdinal];

                //
                // Continue from the target module's export table
                //
                Function = Target;
                ExportDirectory = ForwardExports;
                ExportSize = ForwardExportSize;
                Status = STATUS_SUCCESS;
            }
            break;
        }

        RtlFreeUnicodeString(&DllNameU);
        if (!NT_SUCCESS(Status)) return Status;
    }

    Address->u1.Function = Function;
    return STATUS_SUCCESS;
}

/* IMPORT LISTS **************************************************************/

static
VOID
MiDereferenceImports(
    _In_ PLOAD_IMPORTS ImportList)
{
    PLDR_DATA_TABLE_ENTRY LdrEntry;
    SIZE_T i, Count;
    PLDR_DATA_TABLE_ENTRY Single;

    if ((ImportList == MM_SYSLDR_NO_IMPORTS) || (ImportList == MM_SYSLDR_BOOT_LOADED) || !ImportList) return;

    if ((ULONG_PTR)ImportList & MM_SYSLDR_SINGLE_ENTRY)
    {
        Single = (PLDR_DATA_TABLE_ENTRY)((ULONG_PTR)ImportList & ~MM_SYSLDR_SINGLE_ENTRY);
        if (Single->LoadCount && !--Single->LoadCount) (VOID)MmUnloadSystemImage(Single);
        return;
    }

    Count = ImportList->Count;
    for (i = 0; i < Count; i++)
    {
        LdrEntry = ImportList->Entry[i];
        if (!LdrEntry) continue;
        if (LdrEntry->LoadCount && !--LdrEntry->LoadCount) (VOID)MmUnloadSystemImage(LdrEntry);
    }
}

NTSTATUS
NTAPI
MiResolveImageReferences(
    _In_ PVOID ImageBase,
    _In_ PUNICODE_STRING ImageFileDirectory,
    _In_opt_ PUNICODE_STRING NamePrefix,
    _Out_opt_ PCHAR *MissingApi,
    _Out_opt_ PWCHAR *MissingDriver,
    _Out_ PLOAD_IMPORTS *LoadImports)
{
    static UNICODE_STRING DriversFolder = RTL_CONSTANT_STRING(L"drivers\\");
    PIMAGE_IMPORT_DESCRIPTOR ImportDescriptor, Current;
    PIMAGE_EXPORT_DIRECTORY ExportDirectory;
    PIMAGE_THUNK_DATA OrigThunk, FirstThunk;
    PLDR_DATA_TABLE_ENTRY LdrEntry, DllEntry;
    PLOAD_IMPORTS LoadedImports = NULL;
    ULONG ImportSize, ExportSize, ImportCount = 0, Referenced = 0, i;
    UNICODE_STRING NameString = { 0 }, DllName;
    ANSI_STRING AnsiName;
    PCHAR ImportName, LocalMissingApi = NULL;
    PVOID DllBase;
    BOOLEAN ReferenceNeeded;
    NTSTATUS Status = STATUS_SUCCESS;

    if (!MissingApi) MissingApi = &LocalMissingApi;
    *LoadImports = MM_SYSLDR_NO_IMPORTS;

    ImportDescriptor = RtlImageDirectoryEntryToData(ImageBase, TRUE, IMAGE_DIRECTORY_ENTRY_IMPORT, &ImportSize);
    if (!ImportDescriptor) return STATUS_SUCCESS;

    for (Current = ImportDescriptor; Current->Name && Current->OriginalFirstThunk; Current++) ImportCount++;
    if (!ImportCount) return STATUS_SUCCESS;

    LoadedImports = ExAllocatePoolZero(PagedPool, sizeof(SIZE_T) + ImportCount * sizeof(PVOID), TAG_LDR_IMPORTS);
    if (!LoadedImports) return STATUS_INSUFFICIENT_RESOURCES;
    LoadedImports->Count = ImportCount;

    for (Current = ImportDescriptor; Current->Name && Current->OriginalFirstThunk; Current++)
    {
        ImportName = (PCHAR)ImageBase + Current->Name;

        //
        // User mode DLLs never belong in kernel images
        //
        if (!_strnicmp(ImportName, "ntdll", 5) || !_strnicmp(ImportName, "kernel32", 8) ||
            !_strnicmp(ImportName, "user32", 6) || !_strnicmp(ImportName, "gdi32", 5) ||
            !_strnicmp(ImportName, "advapi32", 8))
        {
            Status = STATUS_PROCEDURE_NOT_FOUND;
            goto Failure;
        }

        //
        // The kernel, HAL and win32k are never reference counted
        //
        ReferenceNeeded = _strnicmp(ImportName, "ntoskrnl", 8) &&
                          _strnicmp(ImportName, "hal", 3) &&
                          _strnicmp(ImportName, "win32k", 6);

        RtlInitAnsiString(&AnsiName, ImportName);
        Status = RtlAnsiStringToUnicodeString(&NameString, &AnsiName, TRUE);
        if (!NT_SUCCESS(Status)) goto Failure;

        LdrEntry = MiFindLoadedImage(&NameString);
        if (!LdrEntry)
        {
            //
            // Load the dependency from the importer's directory, then drivers\
            //
            DllName.MaximumLength = ImageFileDirectory->Length + DriversFolder.Length + NameString.Length + sizeof(WCHAR);
            DllName.Length = 0;
            DllName.Buffer = ExAllocatePoolWithTag(NonPagedPool, DllName.MaximumLength, TAG_LDR_WSTR);
            if (!DllName.Buffer)
            {
                Status = STATUS_INSUFFICIENT_RESOURCES;
                goto Failure;
            }

            RtlCopyUnicodeString(&DllName, ImageFileDirectory);
            RtlAppendUnicodeStringToString(&DllName, &NameString);
            Status = MmLoadSystemImage(&DllName, NamePrefix, NULL, 0, (PVOID *)&DllEntry, &DllBase);

            if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
            {
                RtlCopyUnicodeString(&DllName, ImageFileDirectory);
                RtlAppendUnicodeStringToString(&DllName, &DriversFolder);
                RtlAppendUnicodeStringToString(&DllName, &NameString);
                Status = MmLoadSystemImage(&DllName, NamePrefix, NULL, 0, (PVOID *)&DllEntry, &DllBase);
            }

            if (!NT_SUCCESS(Status) && (Status != STATUS_IMAGE_ALREADY_LOADED))
            {
                DPRINT1("Mm: cannot load dependency %wZ: %lx\n", &DllName, Status);
                if (MissingDriver) *MissingDriver = (PWCHAR)((ULONG_PTR)DllName.Buffer | 1);
                else ExFreePoolWithTag(DllName.Buffer, TAG_LDR_WSTR);
                *MissingApi = NULL;
                goto Failure;
            }

            ExFreePoolWithTag(DllName.Buffer, TAG_LDR_WSTR);

            DllEntry->Flags |= LDRP_DRIVER_DEPENDENT_DLL;
            Status = MmCallDllInitialize(DllEntry, &PsLoadedModuleList);
            if (!NT_SUCCESS(Status))
            {
                (VOID)MmUnloadSystemImage(DllEntry);
                goto Failure;
            }

            //
            // The fresh load already carries the reference we need
            //
            LdrEntry = DllEntry;
            if (ReferenceNeeded) LdrEntry->LoadCount--;
        }

        if (ReferenceNeeded && !(LdrEntry->Flags & LDRP_LOAD_IN_PROGRESS))
        {
            LdrEntry->LoadCount++;
            LoadedImports->Entry[Referenced++] = LdrEntry;
        }

        if (MissingDriver) *MissingDriver = LdrEntry->BaseDllName.Buffer;

        ExportDirectory = RtlImageDirectoryEntryToData(LdrEntry->DllBase, TRUE,
                                                       IMAGE_DIRECTORY_ENTRY_EXPORT, &ExportSize);
        if (!ExportDirectory)
        {
            Status = STATUS_DRIVER_ENTRYPOINT_NOT_FOUND;
            goto Failure;
        }

        OrigThunk = (PIMAGE_THUNK_DATA)((ULONG_PTR)ImageBase + Current->OriginalFirstThunk);
        FirstThunk = (PIMAGE_THUNK_DATA)((ULONG_PTR)ImageBase + Current->FirstThunk);

        while (OrigThunk->u1.AddressOfData)
        {
            Status = MiSnapThunk(LdrEntry->DllBase, ImageBase, OrigThunk++, FirstThunk++,
                                 ExportDirectory, ExportSize, FALSE, MissingApi);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("Mm: unresolved import %s!%s\n", ImportName, *MissingApi ? *MissingApi : "?");
                goto Failure;
            }
        }

        RtlFreeUnicodeString(&NameString);
        NameString.Buffer = NULL;
    }

    //
    // Compact the list: none, a single tagged pointer, or a table
    //
    if (!Referenced)
    {
        ExFreePoolWithTag(LoadedImports, TAG_LDR_IMPORTS);
        *LoadImports = MM_SYSLDR_NO_IMPORTS;
    }
    else if (Referenced == 1)
    {
        LdrEntry = LoadedImports->Entry[0];
        ExFreePoolWithTag(LoadedImports, TAG_LDR_IMPORTS);
        *LoadImports = (PLOAD_IMPORTS)((ULONG_PTR)LdrEntry | MM_SYSLDR_SINGLE_ENTRY);
    }
    else
    {
        LoadedImports->Count = Referenced;
        *LoadImports = LoadedImports;
    }

    return STATUS_SUCCESS;

Failure:
    if (NameString.Buffer) RtlFreeUnicodeString(&NameString);

    for (i = 0; i < Referenced; i++)
    {
        LdrEntry = LoadedImports->Entry[i];
        if (LdrEntry->LoadCount) LdrEntry->LoadCount--;
    }
    ExFreePoolWithTag(LoadedImports, TAG_LDR_IMPORTS);
    return Status;
}

/* IMAGE MEMORY **************************************************************/

static
PVOID
MiAllocateSystemImageMemory(
    _In_ PFN_NUMBER Pages)
{
    PMMPTE PointerPte;

    if (!MiChargeResidentAvailable(Pages, FALSE)) return NULL;
    if (!MiChargeCommitmentCantExpand(Pages, FALSE))
    {
        MiReturnResidentAvailable(Pages);
        return NULL;
    }

    PointerPte = MiReserveSystemPtes((ULONG)Pages, SystemPteSpace);
    if (!PointerPte)
    {
        MiReturnCommitment(Pages);
        MiReturnResidentAvailable(Pages);
        return NULL;
    }

    //
    // Same as a kernel stack: zeroed resident pages behind fresh PTEs
    //
    {
        PFN_NUMBER i, PageFrameIndex;
        MMPTE TempPte;
        KIRQL OldIrql;

        OldIrql = MiAcquirePfnLock();
        for (i = 0; i < Pages; i++)
        {
            while (MiEnsureAvailablePageOrWait(NULL, OldIrql))
            {
                NOTHING;
            }

            MI_WRITE_INVALID_PTE(&PointerPte[i], DemandZeroPte);
            PageFrameIndex = MiRemoveZeroPage(MI_GET_NEXT_COLOR());
            MiInitializePfn(PageFrameIndex, &PointerPte[i], TRUE);
            MI_PFN_ELEMENT(PageFrameIndex)->u4.Usage = MiPfnUsageDriverImage;

            MI_MAKE_VALID_KERNEL_PTE(&TempPte, PageFrameIndex, MM_EXECUTE_READWRITE);
            MI_WRITE_VALID_PTE(&PointerPte[i], TempPte);
        }
        MiReleasePfnLock(OldIrql);
    }

    MiTrackCommit(MmCommitDriverImages, (SSIZE_T)Pages);
    InterlockedExchangeAddSizeT(&MmDriverCommit, Pages);
    return MiGetVirtualAddressMappedByPte(PointerPte);
}

static
VOID
MiFreeSystemImageMemory(
    _In_ PVOID Base,
    _In_ PFN_NUMBER Pages)
{
    PMMPTE PointerPte = MiGetPteAddress(Base);
    PPFN_NUMBER Frames;
    PFN_NUMBER i;
    MMPTE TempPte;
    KIRQL OldIrql;

    Frames = ExAllocatePoolWithTag(NonPagedPool, Pages * sizeof(PFN_NUMBER), TAG_MM);

    if (Frames)
    {
        //
        // Unmap everything, flush once, then release the frames
        //
        for (i = 0; i < Pages; i++)
        {
            TempPte = PointerPte[i];
            Frames[i] = MI_IS_PTE_VALID(TempPte) ? MI_GET_PAGE_FRAME_FROM_PTE(&TempPte) : 0;
            MI_ERASE_PTE(&PointerPte[i]);
        }

        MiFlushTbRange(Base, Pages, FALSE);

        OldIrql = MiAcquirePfnLock();
        for (i = 0; i < Pages; i++)
        {
            if (Frames[i]) MiReleaseFrame(MI_PFN_ELEMENT(Frames[i]), Frames[i]);
        }
        MiReleasePfnLock(OldIrql);

        ExFreePoolWithTag(Frames, TAG_MM);
    }
    else
    {
        for (i = 0; i < Pages; i++)
        {
            TempPte = PointerPte[i];
            MI_ERASE_PTE(&PointerPte[i]);
            if (!MI_IS_PTE_VALID(TempPte)) continue;

            MiFlushTbEntry((PUCHAR)Base + (i << PAGE_SHIFT));
            OldIrql = MiAcquirePfnLock();
            MiReleaseFrame(MI_PFN_ELEMENT(MI_GET_PAGE_FRAME_FROM_PTE(&TempPte)), MI_GET_PAGE_FRAME_FROM_PTE(&TempPte));
            MiReleasePfnLock(OldIrql);
        }
    }

    MiReleaseSystemPtes(PointerPte, (ULONG)Pages, SystemPteSpace);

    MiTrackCommit(MmCommitDriverImages, -(SSIZE_T)Pages);
    InterlockedExchangeAddSizeT(&MmDriverCommit, (SIZE_T)(-(SSIZE_T)Pages));
    MiReturnCommitment(Pages);
    MiReturnResidentAvailable(Pages);
}
/* PROTECTION ****************************************************************/

VOID
NTAPI
MiSetSystemCodeProtection(
    _In_ PMMPTE FirstPte,
    _In_ PMMPTE LastPte,
    _In_ ULONG Protection)
{
    PMMPTE PointerPte;
    MMPTE TempPte;

    for (PointerPte = FirstPte; PointerPte <= LastPte; PointerPte++)
    {
        TempPte = *PointerPte;
        if (!MI_IS_PTE_VALID(TempPte)) continue;
        MI_MAKE_VALID_KERNEL_PTE(&TempPte, MI_GET_PAGE_FRAME_FROM_PTE(&TempPte), Protection);
        MI_UPDATE_VALID_PTE(PointerPte, TempPte);
    }
}

VOID
NTAPI
MiWriteProtectSystemImage(
    _In_ PVOID ImageBase)
{
    PIMAGE_NT_HEADERS NtHeaders;
    PIMAGE_SECTION_HEADER Section;
    ULONG i, Protection, Characteristics;
    ULONG_PTR Start, End;

    NtHeaders = RtlImageNtHeader(ImageBase);
    if (!NtHeaders || (NtHeaders->OptionalHeader.SectionAlignment < PAGE_SIZE)) return;

    //
    // Headers read only
    //
    MiSetSystemCodeProtection(MiGetPteAddress(ImageBase),
                              MiGetPteAddress((PUCHAR)ImageBase + NtHeaders->OptionalHeader.SizeOfHeaders - 1),
                              MM_READONLY);

    Section = IMAGE_FIRST_SECTION(NtHeaders);
    for (i = 0; i < NtHeaders->FileHeader.NumberOfSections; i++, Section++)
    {
        Characteristics = Section->Characteristics;
        if (!Section->Misc.VirtualSize) continue;

        if (Characteristics & IMAGE_SCN_MEM_WRITE)
        {
            Protection = (Characteristics & IMAGE_SCN_MEM_EXECUTE) ? MM_EXECUTE_READWRITE : MM_READWRITE;
        }
        else if (Characteristics & IMAGE_SCN_MEM_EXECUTE)
        {
            Protection = MM_EXECUTE_READ;
        }
        else
        {
            Protection = MM_READONLY;
        }

        Start = (ULONG_PTR)ImageBase + Section->VirtualAddress;
        End = Start + Section->Misc.VirtualSize - 1;
        MiSetSystemCodeProtection(MiGetPteAddress((PVOID)Start), MiGetPteAddress((PVOID)End), Protection);
    }

    MiFlushEntireTb();
}

static
VOID
MiInitializeSecurityCookie(
    _In_ PLDR_DATA_TABLE_ENTRY LdrEntry)
{
    PIMAGE_LOAD_CONFIG_DIRECTORY64 Config;
    PULONG64 Cookie;
    ULONG Size;
    ULONG64 Value;
    LARGE_INTEGER Counter;

    Config = RtlImageDirectoryEntryToData(LdrEntry->DllBase, TRUE, IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG, &Size);
    if (!Config || (Size < RTL_SIZEOF_THROUGH_FIELD(IMAGE_LOAD_CONFIG_DIRECTORY64, SecurityCookie))) return;
    if (!Config->SecurityCookie) return;

    Cookie = (PULONG64)(ULONG_PTR)Config->SecurityCookie;
    if (((ULONG_PTR)Cookie < (ULONG_PTR)LdrEntry->DllBase) ||
        ((ULONG_PTR)Cookie >= (ULONG_PTR)LdrEntry->DllBase + LdrEntry->SizeOfImage))
    {
        return;
    }

    if ((*Cookie != MI_DEFAULT_SECURITY_COOKIE) && *Cookie) return;

    Counter = KeQueryPerformanceCounter(NULL);
    Value = ((ULONG64)Counter.QuadPart ^ __rdtsc() ^ (ULONG_PTR)Cookie) & 0x0000FFFFFFFFFFFFULL;
    if (!Value || (Value == MI_DEFAULT_SECURITY_COOKIE)) Value = MI_DEFAULT_SECURITY_COOKIE + 1;
    *Cookie = Value;
}

/* LOADING *******************************************************************/

//
// Open the file and copy its image into fresh system memory
//
static
NTSTATUS
MiLoadImageIntoSystemSpace(
    _In_ PUNICODE_STRING FileName,
    _Out_ PVOID *ImageBase,
    _Out_ PULONG ImageSize)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    HANDLE FileHandle;
    PFILE_OBJECT FileObject;
    PSECTION Section;
    PVOID ViewBase = NULL, Base;
    SIZE_T ViewSize = 0;
    PFN_NUMBER Pages, i;
    NTSTATUS Status;

    InitializeObjectAttributes(&ObjectAttributes, FileName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

    Status = ZwOpenFile(&FileHandle,
                        FILE_EXECUTE | SYNCHRONIZE,
                        &ObjectAttributes,
                        &IoStatus,
                        FILE_SHARE_READ | FILE_SHARE_DELETE,
                        FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(Status)) return Status;

    Status = ObReferenceObjectByHandle(FileHandle, FILE_EXECUTE, IoFileObjectType, KernelMode,
                                       (PVOID *)&FileObject, NULL);
    ZwClose(FileHandle);
    if (!NT_SUCCESS(Status)) return Status;

    Status = MmCreateSection((PVOID *)&Section, SECTION_ALL_ACCESS, NULL, NULL, PAGE_EXECUTE,
                             SEC_IMAGE, NULL, FileObject);
    ObDereferenceObject(FileObject);
    if (!NT_SUCCESS(Status)) return Status;

    Status = MmMapViewInSystemSpace(Section, &ViewBase, &ViewSize);
    if (!NT_SUCCESS(Status))
    {
        ObDereferenceObject(Section);
        return Status;
    }

    Pages = BYTES_TO_PAGES(Section->Segment->SizeOfSegment);
    Base = MiAllocateSystemImageMemory(Pages);
    if (!Base)
    {
        MmUnmapViewInSystemSpace(ViewBase);
        ObDereferenceObject(Section);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    //
    // Pages between sections fault with an access violation and stay zero
    //
    for (i = 0; i < Pages; i++)
    {
        _SEH2_TRY
        {
            RtlCopyMemory((PUCHAR)Base + (i << PAGE_SHIFT), (PUCHAR)ViewBase + (i << PAGE_SHIFT), PAGE_SIZE);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            RtlZeroMemory((PUCHAR)Base + (i << PAGE_SHIFT), PAGE_SIZE);
        }
        _SEH2_END;
    }

    MmUnmapViewInSystemSpace(ViewBase);
    ObDereferenceObject(Section);

    *ImageBase = Base;
    *ImageSize = (ULONG)(Pages << PAGE_SHIFT);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MmLoadSystemImage(
    _In_ PUNICODE_STRING FileName,
    _In_opt_ PUNICODE_STRING NamePrefix,
    _In_opt_ PUNICODE_STRING LoadedName,
    _In_ ULONG Flags,
    _Out_ PVOID *ModuleObject,
    _Out_ PVOID *ImageBaseAddress)
{
    UNICODE_STRING BaseName, BaseDirectory;
    PLDR_DATA_TABLE_ENTRY LdrEntry = NULL;
    PIMAGE_NT_HEADERS NtHeaders;
    PLOAD_IMPORTS LoadedImports = MM_SYSLDR_NO_IMPORTS;
    PUNICODE_STRING FullName;
    PCHAR MissingApi, Buffer;
    PWCHAR MissingDriver = NULL;
    PVOID ImageBase = NULL;
    ULONG ImageSize = 0;
    IMAGE_INFO ImageInfo;
    NTSTATUS Status;
    USHORT i;

    UNREFERENCED_PARAMETER(NamePrefix);
    UNREFERENCED_PARAMETER(Flags);

    PAGED_CODE();

    if (!FileName->Length) return STATUS_OBJECT_NAME_INVALID;

    //
    // Base name and directory
    //
    for (i = FileName->Length / sizeof(WCHAR); i && (FileName->Buffer[i - 1] != L'\\'); i--);
    BaseName.Buffer = &FileName->Buffer[i];
    BaseName.Length = BaseName.MaximumLength = FileName->Length - i * sizeof(WCHAR);
    BaseDirectory.Buffer = FileName->Buffer;
    BaseDirectory.Length = BaseDirectory.MaximumLength = i * sizeof(WCHAR);

    FullName = LoadedName ? LoadedName : FileName;

    Buffer = ExAllocatePoolWithTag(NonPagedPool, MAXIMUM_FILENAME_LENGTH, TAG_LDR_WSTR);
    if (!Buffer) return STATUS_INSUFFICIENT_RESOURCES;

    KeEnterCriticalRegion();
    KeWaitForSingleObject(&MmSystemLoadLock, WrVirtualMemory, KernelMode, FALSE, NULL);

    LdrEntry = MiFindLoadedImage(&BaseName);
    if (LdrEntry)
    {
        *ModuleObject = LdrEntry;
        *ImageBaseAddress = LdrEntry->DllBase;
        Status = STATUS_IMAGE_ALREADY_LOADED;
        LdrEntry = NULL;
        goto Exit;
    }

    Status = MiLoadImageIntoSystemSpace(FileName, &ImageBase, &ImageSize);
    if (!NT_SUCCESS(Status)) goto Exit;

    Status = LdrRelocateImageWithBias(ImageBase, 0, "SYSLDR", STATUS_SUCCESS,
                                      STATUS_CONFLICTING_ADDRESSES, STATUS_INVALID_IMAGE_FORMAT);
    if (!NT_SUCCESS(Status)) goto Exit;

    NtHeaders = RtlImageNtHeader(ImageBase);

    LdrEntry = ExAllocatePoolWithTag(NonPagedPool,
                                     sizeof(LDR_DATA_TABLE_ENTRY) + BaseName.Length + sizeof(UNICODE_NULL),
                                     TAG_MODULE_OBJECT);
    if (!LdrEntry)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Exit;
    }

    RtlZeroMemory(LdrEntry, sizeof(LDR_DATA_TABLE_ENTRY));
    LdrEntry->Flags = LDRP_LOAD_IN_PROGRESS;
    if ((NtHeaders->OptionalHeader.MajorOperatingSystemVersion >= 5) &&
        (NtHeaders->OptionalHeader.MajorImageVersion >= 5))
    {
        LdrEntry->Flags |= LDRP_ENTRY_NATIVE;
    }
    LdrEntry->LoadCount = 1;
    LdrEntry->LoadedImports = MM_SYSLDR_NO_IMPORTS;
    LdrEntry->DllBase = ImageBase;
    LdrEntry->EntryPoint = (PVOID)((ULONG_PTR)ImageBase + NtHeaders->OptionalHeader.AddressOfEntryPoint);
    LdrEntry->SizeOfImage = ImageSize;
    LdrEntry->CheckSum = NtHeaders->OptionalHeader.CheckSum;

    LdrEntry->BaseDllName.Buffer = (PWSTR)(LdrEntry + 1);
    LdrEntry->BaseDllName.Length = BaseName.Length;
    LdrEntry->BaseDllName.MaximumLength = BaseName.Length;
    RtlCopyMemory(LdrEntry->BaseDllName.Buffer, BaseName.Buffer, BaseName.Length);
    LdrEntry->BaseDllName.Buffer[BaseName.Length / sizeof(WCHAR)] = UNICODE_NULL;

    LdrEntry->FullDllName.Buffer = ExAllocatePoolWithTag(PagedPool, FullName->Length + sizeof(UNICODE_NULL), TAG_LDR_WSTR);
    if (LdrEntry->FullDllName.Buffer)
    {
        LdrEntry->FullDllName.Length = LdrEntry->FullDllName.MaximumLength = FullName->Length;
        RtlCopyMemory(LdrEntry->FullDllName.Buffer, FullName->Buffer, FullName->Length);
        LdrEntry->FullDllName.Buffer[FullName->Length / sizeof(WCHAR)] = UNICODE_NULL;
    }

    MiProcessLoaderEntry(LdrEntry, TRUE);

    MissingApi = Buffer;
    Status = MiResolveImageReferences(ImageBase, &BaseDirectory, NULL, &MissingApi, &MissingDriver, &LoadedImports);
    if (!NT_SUCCESS(Status))
    {
        if ((ULONG_PTR)MissingDriver & 1)
        {
            ExFreePoolWithTag((PVOID)((ULONG_PTR)MissingDriver & ~1), TAG_LDR_WSTR);
        }

        MiProcessLoaderEntry(LdrEntry, FALSE);
        if (LdrEntry->FullDllName.Buffer) ExFreePoolWithTag(LdrEntry->FullDllName.Buffer, TAG_LDR_WSTR);
        ExFreePoolWithTag(LdrEntry, TAG_MODULE_OBJECT);
        LdrEntry = NULL;
        goto Exit;
    }

    LdrEntry->LoadedImports = LoadedImports;
    LdrEntry->Flags |= LDRP_SYSTEM_MAPPED | LDRP_ENTRY_PROCESSED | LDRP_MM_LOADED;
    LdrEntry->Flags &= ~LDRP_LOAD_IN_PROGRESS;

    KseDriverLoadImage(LdrEntry);
    MiInitializeSecurityCookie(LdrEntry);
    MiWriteProtectSystemImage(ImageBase);

    if (PsImageNotifyEnabled)
    {
        RtlZeroMemory(&ImageInfo, sizeof(ImageInfo));
        ImageInfo.SystemModeImage = TRUE;
        ImageInfo.ImageSize = LdrEntry->SizeOfImage;
        ImageInfo.ImageBase = LdrEntry->DllBase;
        PspRunLoadImageNotifyRoutines(FileName, NULL, &ImageInfo);
    }

    {
        ANSI_STRING AnsiName;

        RtlStringCbPrintfA(Buffer, MAXIMUM_FILENAME_LENGTH, "%wZ", &BaseName);
        RtlInitString(&AnsiName, Buffer);
        DbgLoadImageSymbols(&AnsiName, LdrEntry->DllBase, (ULONG_PTR)PsGetCurrentProcessId());
        LdrEntry->Flags |= LDRP_DEBUG_SYMBOLS_LOADED;
    }

    *ModuleObject = LdrEntry;
    *ImageBaseAddress = LdrEntry->DllBase;
    ImageBase = NULL;
    Status = STATUS_SUCCESS;

Exit:
    if (ImageBase) MiFreeSystemImageMemory(ImageBase, ImageSize >> PAGE_SHIFT);

    KeReleaseMutant(&MmSystemLoadLock, MUTANT_INCREMENT, FALSE, FALSE);
    KeLeaveCriticalRegion();

    ExFreePoolWithTag(Buffer, TAG_LDR_WSTR);
    return Status;
}

/* INITIALIZATION ROUTINES ***************************************************/

NTSTATUS
NTAPI
MmCallDllInitialize(
    _In_ PLDR_DATA_TABLE_ENTRY LdrEntry,
    _In_ PLIST_ENTRY ModuleListHead)
{
    PMM_DLL_INITIALIZE DllInit;
    UNICODE_STRING RegistryPath, ImportName;
    NTSTATUS Status;
    USHORT i;

    UNREFERENCED_PARAMETER(ModuleListHead);

    DllInit = (PMM_DLL_INITIALIZE)RtlFindExportedRoutineByName(LdrEntry->DllBase, "DllInitialize");
    if (!DllInit) return STATUS_SUCCESS;

    //
    // Services key name: base name without its extension
    //
    ImportName = LdrEntry->BaseDllName;
    for (i = 0; i < ImportName.Length / sizeof(WCHAR); i++)
    {
        if (ImportName.Buffer[i] == L'.')
        {
            ImportName.Length = i * sizeof(WCHAR);
            break;
        }
    }

    RegistryPath.Length = 0;
    RegistryPath.MaximumLength = MiServicesKeyName.Length + ImportName.Length + sizeof(UNICODE_NULL);
    RegistryPath.Buffer = ExAllocatePoolWithTag(NonPagedPool, RegistryPath.MaximumLength, TAG_LDR_WSTR);
    if (!RegistryPath.Buffer) return STATUS_INSUFFICIENT_RESOURCES;

    RtlCopyUnicodeString(&RegistryPath, &MiServicesKeyName);
    RtlAppendUnicodeStringToString(&RegistryPath, &ImportName);
    RegistryPath.Buffer[RegistryPath.Length / sizeof(WCHAR)] = UNICODE_NULL;

    Status = DllInit(&RegistryPath);

    ExFreePoolWithTag(RegistryPath.Buffer, TAG_LDR_WSTR);
    return Status;
}

VOID
NTAPI
MmFreeDriverInitialization(
    _In_ PLDR_DATA_TABLE_ENTRY LdrEntry)
{
    //
    // INIT sections stay resident
    //
    UNREFERENCED_PARAMETER(LdrEntry);
}

CODE_SEG("INIT")
VOID
NTAPI
MiFreeInitializationCode(VOID)
{
    NOTHING;
}

/* UNLOADING *****************************************************************/

NTSTATUS
NTAPI
MmUnloadSystemImage(
    _In_ PVOID ImageHandle)
{
    PLDR_DATA_TABLE_ENTRY LdrEntry = (PLDR_DATA_TABLE_ENTRY)ImageHandle;
    PMM_DLL_UNLOAD DllUnload;
    ANSI_STRING AnsiName;
    CHAR NameBuffer[MAXIMUM_FILENAME_LENGTH];
    PLOAD_IMPORTS Imports;

    //
    // Boot images are never unloaded
    //
    if (LdrEntry->LoadedImports == MM_SYSLDR_BOOT_LOADED) return STATUS_SUCCESS;

    KeEnterCriticalRegion();
    KeWaitForSingleObject(&MmSystemLoadLock, WrVirtualMemory, KernelMode, FALSE, NULL);

    if (LdrEntry->LoadCount > 1)
    {
        LdrEntry->LoadCount--;
        KeReleaseMutant(&MmSystemLoadLock, MUTANT_INCREMENT, FALSE, FALSE);
        KeLeaveCriticalRegion();
        return STATUS_SUCCESS;
    }
    LdrEntry->LoadCount = 0;

    if (LdrEntry->Flags & LDRP_DRIVER_DEPENDENT_DLL)
    {
        DllUnload = (PMM_DLL_UNLOAD)RtlFindExportedRoutineByName(LdrEntry->DllBase, "DllUnload");
        if (DllUnload) (VOID)DllUnload();
    }

    if (LdrEntry->Flags & LDRP_DEBUG_SYMBOLS_LOADED)
    {
        RtlStringCbPrintfA(NameBuffer, sizeof(NameBuffer), "%wZ", &LdrEntry->BaseDllName);
        RtlInitString(&AnsiName, NameBuffer);
        DbgUnLoadImageSymbols(&AnsiName, LdrEntry->DllBase, (ULONG_PTR)-1);
    }

    MiProcessLoaderEntry(LdrEntry, FALSE);
    MiRememberUnloadedDriver(&LdrEntry->BaseDllName, LdrEntry->DllBase, LdrEntry->SizeOfImage);

    Imports = LdrEntry->LoadedImports;
    LdrEntry->LoadedImports = MM_SYSLDR_NO_IMPORTS;

    if (LdrEntry->Flags & LDRP_MM_LOADED)
    {
        MiFreeSystemImageMemory(LdrEntry->DllBase, LdrEntry->SizeOfImage >> PAGE_SHIFT);
    }

    KeReleaseMutant(&MmSystemLoadLock, MUTANT_INCREMENT, FALSE, FALSE);
    KeLeaveCriticalRegion();

    MiDereferenceImports(Imports);
    if ((Imports != MM_SYSLDR_NO_IMPORTS) && Imports && !((ULONG_PTR)Imports & MM_SYSLDR_SINGLE_ENTRY))
    {
        ExFreePoolWithTag(Imports, TAG_LDR_IMPORTS);
    }

    if (LdrEntry->FullDllName.Buffer) ExFreePoolWithTag(LdrEntry->FullDllName.Buffer, TAG_LDR_WSTR);
    ExFreePoolWithTag(LdrEntry, TAG_MODULE_OBJECT);
    return STATUS_SUCCESS;
}

VOID
NTAPI
MiRememberUnloadedDriver(
    _In_ PUNICODE_STRING DriverName,
    _In_ PVOID Address,
    _In_ ULONG Length)
{
    DPRINT1("Mm: unloaded %wZ at %p (%lx bytes)\n", DriverName, Address, Length);
}

/* CHECKS ********************************************************************/

NTSTATUS
NTAPI
MmCheckSystemImage(
    _In_ HANDLE ImageHandle)
{
    PFILE_OBJECT FileObject;
    PVOID Section;
    NTSTATUS Status;

    Status = ObReferenceObjectByHandle(ImageHandle, FILE_EXECUTE, IoFileObjectType, KernelMode,
                                       (PVOID *)&FileObject, NULL);
    if (!NT_SUCCESS(Status)) return Status;

    //
    // Creating the image section validates the headers
    //
    Status = MmCreateSection(&Section, SECTION_MAP_EXECUTE, NULL, NULL, PAGE_EXECUTE, SEC_IMAGE, NULL, FileObject);
    ObDereferenceObject(FileObject);
    if (NT_SUCCESS(Status)) ObDereferenceObject(Section);

    return Status;
}

BOOLEAN
NTAPI
MmVerifyImageIsOkForMpUse(
    _In_ PVOID BaseAddress)
{
    PIMAGE_NT_HEADERS NtHeaders = RtlImageNtHeader(BaseAddress);

    if (NtHeaders && (KeNumberProcessors > 1) &&
        (NtHeaders->FileHeader.Characteristics & IMAGE_FILE_UP_SYSTEM_ONLY))
    {
        return FALSE;
    }

    return TRUE;
}

VOID
NTAPI
MmMakeKernelResourceSectionWritable(VOID)
{
    PIMAGE_NT_HEADERS NtHeaders;
    PIMAGE_SECTION_HEADER Section;
    PUCHAR Va, End;
    PMMPTE PointerPte;
    ULONG i;

    if (!MiKernelLdrEntry) return;

    NtHeaders = RtlImageNtHeader(MiKernelLdrEntry->DllBase);
    if (!NtHeaders) return;

    Section = IMAGE_FIRST_SECTION(NtHeaders);
    for (i = 0; i < NtHeaders->FileHeader.NumberOfSections; i++, Section++)
    {
        if (strncmp((PCHAR)Section->Name, ".rsrc", IMAGE_SIZEOF_SHORT_NAME)) continue;

        Va = (PUCHAR)MiKernelLdrEntry->DllBase + Section->VirtualAddress;
        End = Va + Section->Misc.VirtualSize;
        for (Va = (PUCHAR)PAGE_ALIGN(Va); Va < End; Va += PAGE_SIZE)
        {
            if (!MiIsPdeForAddressValid(Va)) continue;
            if (MiGetPdeAddress(Va)->u.Long & MM_PTE_LARGE_PAGE_MASK)
            {
                MiGetPdeAddress(Va)->u.Long |= MM_PTE_WRITE_MASK;
                continue;
            }

            PointerPte = MiGetPteAddress(Va);
            if (MI_IS_PTE_VALID(*PointerPte)) PointerPte->u.Long |= MM_PTE_WRITE_MASK | MM_PTE_DIRTY_MASK;
        }

        MiFlushEntireTb();
        break;
    }
}

/* PAGING CONTROL ************************************************************/

PVOID
NTAPI
MmPageEntireDriver(
    _In_ PVOID AddressWithinSection)
{
    PLDR_DATA_TABLE_ENTRY LdrEntry = MiLookupDataTableEntry(AddressWithinSection);

    //
    // Drivers stay resident
    //
    return LdrEntry ? LdrEntry->DllBase : NULL;
}

VOID
NTAPI
MmResetDriverPaging(
    _In_ PVOID AddressWithinSection)
{
    UNREFERENCED_PARAMETER(AddressWithinSection);
}

PVOID
NTAPI
MmLockPageableDataSection(
    _In_ PVOID AddressWithinSection)
{
    return AddressWithinSection;
}

VOID
NTAPI
MmLockPageableSectionByHandle(
    _In_ PVOID ImageSectionHandle)
{
    UNREFERENCED_PARAMETER(ImageSectionHandle);
}

VOID
NTAPI
MmUnlockPageableImageSection(
    _In_ PVOID ImageSectionHandle)
{
    UNREFERENCED_PARAMETER(ImageSectionHandle);
}

/* EOF */
