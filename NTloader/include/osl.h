/*
 * PROJECT:     NocturnalOS OS Loader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     OS loader internal interface
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/* ADDRESS SPACE **************************************************************/

/*
 * Everything the kernel reads is below BL_KERNEL_VISIBLE_LIMIT and mapped
 * at KSEG0_BASE + physical address. The loader itself still runs on the
 * firmware's identity map, so a pointer is converted when it is stored in
 * a structure the kernel will read.
 */
#define OSL_KSEG0_BASE          0xFFFFF80000000000ULL

static __inline PVOID
OslPaToVa(
    _In_opt_ PVOID Physical)
{
    return Physical ? (PVOID)((ULONG_PTR)Physical | OSL_KSEG0_BASE) : NULL;
}

static __inline PVOID
OslVaToPa(
    _In_opt_ PVOID Virtual)
{
    return ((ULONG_PTR)Virtual >= OSL_KSEG0_BASE) ?
           (PVOID)((ULONG_PTR)Virtual - OSL_KSEG0_BASE) : Virtual;
}

VOID
OslListPaToVa(
    _Inout_ PLIST_ENTRY ListHead);

/* LOADER BLOCK ***************************************************************/

#define OSL_ARC_NAME_LENGTH     128

typedef struct _OSL_LOADER_BLOCK
{
    LOADER_PARAMETER_BLOCK LoaderBlock;
    LOADER_PARAMETER_EXTENSION Extension;
    NLS_DATA_BLOCK NlsData;
    ARC_DISK_INFORMATION ArcDiskInformation;
    LOADER_PERFORMANCE_DATA PerformanceData;
    CHAR LoadOptions[BL_OSL_OPTIONS_LENGTH];
    CHAR ArcBootDeviceName[OSL_ARC_NAME_LENGTH];
    CHAR ArcHalDeviceName[OSL_ARC_NAME_LENGTH];
    CHAR NtBootPathName[BL_MAX_PATH];
    CHAR NtHalPathName[8];
} OSL_LOADER_BLOCK, *POSL_LOADER_BLOCK;

/* Loader state */
extern POSL_LOADER_BLOCK OslLoaderBlock;
extern BL_OSL_PARAMETERS OslParameters;
extern PBL_VOLUME OslSystemVolume;
extern CHAR OslSystemRoot[BL_MAX_PATH];     /* "\ReactOS\" */
extern CHAR OslSystem32[BL_MAX_PATH];       /* "\ReactOS\System32\" */
extern ULONG OslSafeBootMode;
extern BOOLEAN OslTextMode;

/* Options passed by the boot manager, upper case */
BOOLEAN
OslHasOption(
    _In_z_ PCSTR Name);

BOOLEAN
OslGetOptionValue(
    _In_z_ PCSTR Name,
    _Out_writes_(Size) PSTR Value,
    _In_ ULONG Size);

/* ERRORS AND PROGRESS ********************************************************/

DECLSPEC_NORETURN
VOID
__cdecl
OslFatalError(
    _In_z_ _Printf_format_string_ PCSTR Format,
    ...);

VOID
OslProgressInitialize(VOID);

VOID
OslProgressAddWork(
    _In_ ULONGLONG Bytes);

VOID
OslProgressFile(
    _In_z_ PCSTR Path,
    _In_ ULONG Bytes);

VOID
OslProgressFinish(VOID);

/* Reads a file of the system, counting it on the progress bar */
NTSTATUS
OslLoadFile(
    _In_z_ PCSTR Path,
    _In_ TYPE_OF_MEMORY MemoryType,
    _Out_ PVOID *Buffer,
    _Out_ PULONG Size);

/* IMAGES *********************************************************************/

NTSTATUS
OslLoadImage(
    _In_z_ PCSTR Directory,
    _In_z_ PCSTR FileName,
    _In_opt_z_ PCSTR BaseName,
    _In_ TYPE_OF_MEMORY MemoryType,
    _In_ ULONG Flags,
    _Out_ PLDR_DATA_TABLE_ENTRY *DataTableEntry);

NTSTATUS
OslResolveImports(
    _In_z_ PCSTR Directory,
    _In_ PLDR_DATA_TABLE_ENTRY DataTableEntry);

PLDR_DATA_TABLE_ENTRY
OslFindLoadedImage(
    _In_z_ PCSTR BaseName);

/* PHASES *********************************************************************/

VOID
OslInitializeLoaderBlock(VOID);

VOID
OslLoadSystemHive(VOID);

VOID
OslLoadNlsData(VOID);

VOID
OslBuildBootDriverList(
    _In_opt_z_ PCWSTR BootFileSystem);

VOID
OslLoadKernel(VOID);

VOID
OslLoadBootDrivers(VOID);

VOID
OslLoadOptionalData(VOID);

VOID
OslBuildConfigurationTree(VOID);

VOID
OslBuildArcDiskInformation(VOID);

VOID
OslCollectFirmwareData(VOID);

VOID
OslFinalizeLoaderBlock(VOID);

/* Memory map and the switch to the kernel */
typedef struct _OSL_TRANSFER_BLOCK OSL_TRANSFER_BLOCK, *POSL_TRANSFER_BLOCK;

VOID
OslPrepareArchitecture(VOID);

VOID
OslPrepareMemoryDescriptors(VOID);

VOID
OslBuildAddressSpace(VOID);

VOID
OslExitBootServices(VOID);

VOID
OslBuildMemoryDescriptors(VOID);

DECLSPEC_NORETURN
VOID
OslTransferToKernel(VOID);

/* EOF */
