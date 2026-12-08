/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Boot library interface: firmware, memory, devices, files, input
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/* CONSTANTS ******************************************************************/

#define BL_MAX_PATH                 260

/*
 * Everything the kernel reads from the loader is reached through the KSEG0
 * mapping the OS loader builds, keep it in the first gigabyte so that the
 * static mapping stays small and the PFN database covers it on any machine.
 */
#define BL_KERNEL_VISIBLE_LIMIT     0x40000000ULL

/* Pool tags */
#define BL_TAG_HEAP                 'paeH'

/* FIRMWARE *******************************************************************/

extern EFI_HANDLE BlpImageHandle;
extern EFI_SYSTEM_TABLE *BlpSystemTable;
extern EFI_BOOT_SERVICES *BlpBootServices;
extern EFI_RUNTIME_SERVICES *BlpRuntimeServices;
extern EFI_LOADED_IMAGE_PROTOCOL *BlpLoadedImage;
extern BOOLEAN BlpBootServicesExited;

extern const EFI_GUID BlpBlockIoProtocolGuid;
extern const EFI_GUID BlpDevicePathProtocolGuid;
extern const EFI_GUID BlpLoadedImageProtocolGuid;
extern const EFI_GUID BlpSimpleFileSystemProtocolGuid;
extern const EFI_GUID BlpFileInfoGuid;
extern const EFI_GUID BlpGraphicsOutputProtocolGuid;
extern const EFI_GUID BlpSimpleTextInputExProtocolGuid;
extern const EFI_GUID BlpEdidActiveProtocolGuid;
extern const EFI_GUID BlpEdidDiscoveredProtocolGuid;
extern const EFI_GUID BlpGlobalVariableGuid;
extern const EFI_GUID BlpNocturnalVariableGuid;

NTSTATUS
BlInitializeLibrary(
    _In_ EFI_HANDLE ImageHandle,
    _In_ EFI_SYSTEM_TABLE *SystemTable);

NTSTATUS
EfiStatusToNtStatus(
    _In_ EFI_STATUS EfiStatus);

PVOID
BlFwAllocatePool(
    _In_ SIZE_T Size);

VOID
BlFwFreePool(
    _In_opt_ PVOID Buffer);

NTSTATUS
BlFwLocateHandles(
    _In_ const EFI_GUID *Protocol,
    _Out_ EFI_HANDLE **Handles,
    _Out_ PULONG Count);

NTSTATUS
BlFwGetProtocol(
    _In_ EFI_HANDLE Handle,
    _In_ const EFI_GUID *Protocol,
    _Out_ PVOID *Interface);

EFI_DEVICE_PATH_PROTOCOL *
BlFwGetDevicePath(
    _In_ EFI_HANDLE Handle);

VOID
BlFwConnectAllControllers(VOID);

PVOID
BlFwFindConfigurationTable(
    _In_ const EFI_GUID *Guid);

VOID
BlFwStall(
    _In_ ULONG Microseconds);

DECLSPEC_NORETURN
VOID
BlFwResetSystem(
    _In_ EFI_RESET_TYPE ResetType);

NTSTATUS
BlFwGetVariable(
    _In_ PCWSTR Name,
    _In_ const EFI_GUID *VendorGuid,
    _Out_writes_bytes_opt_(*DataSize) PVOID Data,
    _Inout_ PULONG DataSize,
    _Out_opt_ PULONG Attributes);

NTSTATUS
BlFwGetVariableAllocate(
    _In_ PCWSTR Name,
    _In_ const EFI_GUID *VendorGuid,
    _Out_ PVOID *Data,
    _Out_ PULONG DataSize,
    _Out_opt_ PULONG Attributes);

NTSTATUS
BlFwSetVariable(
    _In_ PCWSTR Name,
    _In_ const EFI_GUID *VendorGuid,
    _In_ ULONG Attributes,
    _In_reads_bytes_opt_(DataSize) PVOID Data,
    _In_ ULONG DataSize);

BOOLEAN
BlFwIsSecureBootEnabled(VOID);

BOOLEAN
BlFwCanBootToFirmwareUi(VOID);

NTSTATUS
BlFwRequestBootToFirmwareUi(VOID);

/* Device paths */
ULONG
BlDevicePathSize(
    _In_ EFI_DEVICE_PATH_PROTOCOL *DevicePath);

EFI_DEVICE_PATH_PROTOCOL *
BlDevicePathNextNode(
    _In_ EFI_DEVICE_PATH_PROTOCOL *Node);

BOOLEAN
BlDevicePathIsEnd(
    _In_ EFI_DEVICE_PATH_PROTOCOL *Node);

ULONG
BlDevicePathNodeLength(
    _In_ EFI_DEVICE_PATH_PROTOCOL *Node);

BOOLEAN
BlDevicePathIsPrefix(
    _In_ EFI_DEVICE_PATH_PROTOCOL *Prefix,
    _In_ EFI_DEVICE_PATH_PROTOCOL *DevicePath);

EFI_DEVICE_PATH_PROTOCOL *
BlDevicePathLastNode(
    _In_ EFI_DEVICE_PATH_PROTOCOL *DevicePath);

EFI_DEVICE_PATH_PROTOCOL *
BlDevicePathAppendFile(
    _In_ EFI_DEVICE_PATH_PROTOCOL *DevicePath,
    _In_ PCSTR FilePath);

/* TIME ***********************************************************************/

VOID
BlpTimeInitialize(VOID);

ULONGLONG
BlTimeQueryMicroseconds(VOID);

ULONG
BlTimeQueryMilliseconds(VOID);

ULONGLONG
BlTimeGetTscFrequency(VOID);

ULONGLONG
BlTimeGetEntropy(VOID);

/* MEMORY *********************************************************************/

typedef struct _BL_MEMORY_ALLOCATION
{
    PFN_NUMBER BasePage;
    PFN_NUMBER PageCount;
    TYPE_OF_MEMORY MemoryType;
} BL_MEMORY_ALLOCATION, *PBL_MEMORY_ALLOCATION;

NTSTATUS
BlpMmInitialize(VOID);

NTSTATUS
BlMmAllocatePages(
    _In_ TYPE_OF_MEMORY MemoryType,
    _In_ PFN_NUMBER PageCount,
    _Out_ PULONGLONG PhysicalAddress);

NTSTATUS
BlMmAllocatePagesAt(
    _In_ TYPE_OF_MEMORY MemoryType,
    _In_ PFN_NUMBER PageCount,
    _In_ ULONGLONG PhysicalAddress);

NTSTATUS
BlMmFreePages(
    _In_ ULONGLONG PhysicalAddress);

PVOID
BlMmAllocateMemory(
    _In_ SIZE_T Size,
    _In_ TYPE_OF_MEMORY MemoryType);

VOID
BlMmFreeMemory(
    _In_opt_ PVOID Buffer);

BOOLEAN
BlMmIsKernelVisibleType(
    _In_ TYPE_OF_MEMORY MemoryType);

const BL_MEMORY_ALLOCATION *
BlMmGetAllocations(
    _Out_ PULONG Count);

VOID
BlMmFreezeAllocations(VOID);

PVOID
BlMmAllocateHeap(
    _In_ SIZE_T Size);

VOID
BlMmFreeHeap(
    _In_opt_ PVOID Buffer);

PSTR
BlMmDuplicateString(
    _In_z_ PCSTR String);

/* BLOCK DEVICES **************************************************************/

typedef enum _BL_DEVICE_KIND
{
    BlDeviceDisk,
    BlDevicePartition,
    BlDeviceCdRom,
    BlDeviceCdRomPartition
} BL_DEVICE_KIND;

typedef struct _BL_BLOCK_DEVICE
{
    LIST_ENTRY ListEntry;
    BL_DEVICE_KIND Kind;
    EFI_HANDLE Handle;
    EFI_BLOCK_IO_PROTOCOL *BlockIo;
    EFI_DEVICE_PATH_PROTOCOL *DevicePath;
    ULONG MediaId;
    ULONG BlockSize;
    ULONG IoAlign;
    ULONGLONG BlockCount;
    BOOLEAN Removable;
    BOOLEAN Usb;

    /* Partitions: the disk they live on and their 1-based number */
    struct _BL_BLOCK_DEVICE *Parent;
    ULONG PartitionNumber;
    BOOLEAN IsEsp;
    GUID PartitionGuid;

    /* Disks and CDs: what the kernel needs to find them again */
    ULONG ArcNumber;
    ULONG Signature;
    ULONG CheckSum;
    BOOLEAN ValidPartitionTable;
    BOOLEAN IsGpt;
    GUID GptDiskId;

    CHAR ArcName[64];
} BL_BLOCK_DEVICE, *PBL_BLOCK_DEVICE;

NTSTATUS
BlDeviceEnumerate(VOID);

PLIST_ENTRY
BlDeviceGetList(VOID);

PBL_BLOCK_DEVICE
BlDeviceFromHandle(
    _In_ EFI_HANDLE Handle);

PBL_BLOCK_DEVICE
BlDeviceFromDevicePath(
    _In_ EFI_DEVICE_PATH_PROTOCOL *DevicePath);

NTSTATUS
BlDeviceRead(
    _In_ PBL_BLOCK_DEVICE Device,
    _In_ ULONGLONG Offset,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length);

/* FILE SYSTEMS ***************************************************************/

typedef struct _BL_VOLUME BL_VOLUME, *PBL_VOLUME;
typedef struct _BL_FILE BL_FILE, *PBL_FILE;

typedef struct _BL_FS_DRIVER
{
    PCSTR Name;
    NTSTATUS (*Mount)(_Inout_ PBL_VOLUME Volume);
    NTSTATUS (*Open)(_In_ PBL_VOLUME Volume, _In_z_ PCSTR Path, _Inout_ PBL_FILE File);
    NTSTATUS (*Read)(_In_ PBL_FILE File, _In_ ULONGLONG Offset,
                     _Out_writes_bytes_(Length) PVOID Buffer, _In_ ULONG Length,
                     _Out_ PULONG BytesRead);
    VOID (*Close)(_In_ PBL_FILE File);
} BL_FS_DRIVER, *PBL_FS_DRIVER;

struct _BL_VOLUME
{
    LIST_ENTRY ListEntry;
    EFI_HANDLE Handle;
    PBL_BLOCK_DEVICE Device;
    const BL_FS_DRIVER *Driver;
    PVOID FsContext;
    /* Kernel file system driver that can mount it (L"fastfat", L"cdfs"...) */
    PCWSTR BootFileSystem;
};

struct _BL_FILE
{
    PBL_VOLUME Volume;
    ULONGLONG Size;
    BOOLEAN Directory;
    PVOID FsContext;
    ULONGLONG FsData[2];
};

extern const BL_FS_DRIVER BlpEfiFsDriver;
extern const BL_FS_DRIVER BlpIsoFsDriver;

NTSTATUS
BlVolumeOpen(
    _In_ EFI_HANDLE Handle,
    _Out_ PBL_VOLUME *Volume);

NTSTATUS
BlVolumeEnumerate(VOID);

PLIST_ENTRY
BlVolumeGetList(VOID);

NTSTATUS
BlFileOpen(
    _In_ PBL_VOLUME Volume,
    _In_z_ PCSTR Path,
    _Out_ PBL_FILE *File);

NTSTATUS
BlFileRead(
    _In_ PBL_FILE File,
    _In_ ULONGLONG Offset,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _Out_opt_ PULONG BytesRead);

VOID
BlFileClose(
    _In_ PBL_FILE File);

BOOLEAN
BlFileExists(
    _In_ PBL_VOLUME Volume,
    _In_z_ PCSTR Path);

typedef VOID (*PBL_READ_PROGRESS)(_In_opt_ PVOID Context, _In_ ULONGLONG Done, _In_ ULONGLONG Total);

NTSTATUS
BlFileReadAll(
    _In_ PBL_VOLUME Volume,
    _In_z_ PCSTR Path,
    _In_ TYPE_OF_MEMORY MemoryType,
    _Out_ PVOID *Buffer,
    _Out_ PULONG Size);

/* INPUT **********************************************************************/

/* Scan codes of the keys the UI uses (UEFI numbering) */
#define BL_KEY_NONE         0x00
#define BL_KEY_UP           0x01
#define BL_KEY_DOWN         0x02
#define BL_KEY_RIGHT        0x03
#define BL_KEY_LEFT         0x04
#define BL_KEY_HOME         0x05
#define BL_KEY_END          0x06
#define BL_KEY_PAGE_UP      0x09
#define BL_KEY_PAGE_DOWN    0x0A
#define BL_KEY_F1           0x0B
#define BL_KEY_F2           0x0C
#define BL_KEY_F3           0x0D
#define BL_KEY_F4           0x0E
#define BL_KEY_F5           0x0F
#define BL_KEY_F6           0x10
#define BL_KEY_F7           0x11
#define BL_KEY_F8           0x12
#define BL_KEY_F9           0x13
#define BL_KEY_F10          0x14
#define BL_KEY_ESCAPE       0x17

typedef struct _BL_KEY
{
    USHORT ScanCode;
    WCHAR Char;
} BL_KEY, *PBL_KEY;

VOID
BlpInputInitialize(VOID);

BOOLEAN
BlInputPollKey(
    _Out_ PBL_KEY Key);

BOOLEAN
BlInputWaitKey(
    _Out_ PBL_KEY Key,
    _In_ ULONG TimeoutMs);

VOID
BlInputFlush(VOID);

VOID
BlIdle(
    _In_ ULONG Milliseconds);

/* FIRMWARE TABLES ************************************************************/

PRSDP
BlAcpiGetRsdp(VOID);

ULONGLONG
BlAcpiGetRootTable(VOID);

PDESCRIPTION_HEADER
BlAcpiFindTable(
    _In_ ULONG Signature);

/* STRINGS ********************************************************************/

VOID
BlStringToWide(
    _Out_writes_(Count) PWCHAR Destination,
    _In_ ULONG Count,
    _In_z_ PCSTR Source);

VOID
BlWideToString(
    _Out_writes_(Count) PCHAR Destination,
    _In_ ULONG Count,
    _In_z_ PCWSTR Source);

VOID
BlPathCombine(
    _Out_writes_(Count) PCHAR Destination,
    _In_ ULONG Count,
    _In_z_ PCSTR Directory,
    _In_z_ PCSTR Name);

/* EOF */
