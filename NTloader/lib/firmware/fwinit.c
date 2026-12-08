/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     UEFI firmware services and library initialization
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

DBG_DEFAULT_CHANNEL(FIRMWARE);

/* GLOBALS ********************************************************************/

EFI_HANDLE BlpImageHandle;
EFI_SYSTEM_TABLE *BlpSystemTable;
EFI_BOOT_SERVICES *BlpBootServices;
EFI_RUNTIME_SERVICES *BlpRuntimeServices;
EFI_LOADED_IMAGE_PROTOCOL *BlpLoadedImage;
BOOLEAN BlpBootServicesExited;

const EFI_GUID BlpBlockIoProtocolGuid = EFI_BLOCK_IO_PROTOCOL_GUID;
const EFI_GUID BlpDevicePathProtocolGuid = EFI_DEVICE_PATH_PROTOCOL_GUID;
const EFI_GUID BlpLoadedImageProtocolGuid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
const EFI_GUID BlpSimpleFileSystemProtocolGuid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
const EFI_GUID BlpFileInfoGuid = EFI_FILE_INFO_ID;
const EFI_GUID BlpGraphicsOutputProtocolGuid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
const EFI_GUID BlpSimpleTextInputExProtocolGuid = EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_GUID;
const EFI_GUID BlpEdidActiveProtocolGuid = EFI_EDID_ACTIVE_PROTOCOL_GUID;
const EFI_GUID BlpEdidDiscoveredProtocolGuid = EFI_EDID_DISCOVERED_PROTOCOL_GUID;
const EFI_GUID BlpGlobalVariableGuid = EFI_GLOBAL_VARIABLE;

/* {4E6F6374-7572-6E61-6C4F-53566964656F} "NocturnalOSVideo", kept from the old loader */
const EFI_GUID BlpNocturnalVariableGuid =
    { 0x4e6f6374, 0x7572, 0x6e61, { 0x6c, 0x4f, 0x53, 0x56, 0x69, 0x64, 0x65, 0x6f } };

/* FUNCTIONS ******************************************************************/

NTSTATUS
EfiStatusToNtStatus(
    _In_ EFI_STATUS EfiStatus)
{
    switch (EfiStatus)
    {
        case EFI_SUCCESS:               return STATUS_SUCCESS;
        case EFI_NOT_FOUND:             return STATUS_NOT_FOUND;
        case EFI_INVALID_PARAMETER:     return STATUS_INVALID_PARAMETER;
        case EFI_UNSUPPORTED:           return STATUS_NOT_SUPPORTED;
        case EFI_BAD_BUFFER_SIZE:       return STATUS_INVALID_BUFFER_SIZE;
        case EFI_BUFFER_TOO_SMALL:      return STATUS_BUFFER_TOO_SMALL;
        case EFI_NOT_READY:             return STATUS_DEVICE_NOT_READY;
        case EFI_DEVICE_ERROR:          return STATUS_IO_DEVICE_ERROR;
        case EFI_WRITE_PROTECTED:       return STATUS_MEDIA_WRITE_PROTECTED;
        case EFI_OUT_OF_RESOURCES:      return STATUS_INSUFFICIENT_RESOURCES;
        case EFI_VOLUME_CORRUPTED:      return STATUS_DISK_CORRUPT_ERROR;
        case EFI_VOLUME_FULL:           return STATUS_DISK_FULL;
        case EFI_NO_MEDIA:              return STATUS_NO_MEDIA_IN_DEVICE;
        case EFI_MEDIA_CHANGED:         return STATUS_MEDIA_CHANGED;
        case EFI_ACCESS_DENIED:         return STATUS_ACCESS_DENIED;
        case EFI_SECURITY_VIOLATION:    return STATUS_INVALID_IMAGE_HASH;
        case EFI_TIMEOUT:               return STATUS_TIMEOUT;
        case EFI_ABORTED:               return STATUS_REQUEST_ABORTED;
        case EFI_LOAD_ERROR:            return STATUS_INVALID_IMAGE_FORMAT;
        default:                        return STATUS_UNSUCCESSFUL;
    }
}

PVOID
BlFwAllocatePool(
    _In_ SIZE_T Size)
{
    PVOID Buffer = NULL;

    if (BlpBootServicesExited)
        return NULL;

    if (EFI_ERROR(BlpBootServices->AllocatePool(EfiLoaderData, Size, &Buffer)))
        return NULL;

    return Buffer;
}

VOID
BlFwFreePool(
    _In_opt_ PVOID Buffer)
{
    if (Buffer && !BlpBootServicesExited)
        BlpBootServices->FreePool(Buffer);
}

NTSTATUS
BlFwLocateHandles(
    _In_ const EFI_GUID *Protocol,
    _Out_ EFI_HANDLE **Handles,
    _Out_ PULONG Count)
{
    EFI_STATUS Status;
    UINTN HandleCount = 0;
    EFI_HANDLE *Buffer = NULL;

    *Handles = NULL;
    *Count = 0;

    Status = BlpBootServices->LocateHandleBuffer(Protocol ? ByProtocol : AllHandles,
                                                 (EFI_GUID *)Protocol,
                                                 NULL,
                                                 &HandleCount,
                                                 &Buffer);
    if (EFI_ERROR(Status))
        return EfiStatusToNtStatus(Status);

    *Handles = Buffer;
    *Count = (ULONG)HandleCount;
    return STATUS_SUCCESS;
}

NTSTATUS
BlFwGetProtocol(
    _In_ EFI_HANDLE Handle,
    _In_ const EFI_GUID *Protocol,
    _Out_ PVOID *Interface)
{
    EFI_STATUS Status;

    *Interface = NULL;

    /* GET_PROTOCOL does not take part in driver ownership, so it never conflicts */
    Status = BlpBootServices->OpenProtocol(Handle,
                                           (EFI_GUID *)Protocol,
                                           Interface,
                                           BlpImageHandle,
                                           NULL,
                                           EFI_OPEN_PROTOCOL_GET_PROTOCOL);
    if (EFI_ERROR(Status))
    {
        /* Some old firmware only implements HandleProtocol correctly */
        Status = BlpBootServices->HandleProtocol(Handle, (EFI_GUID *)Protocol, Interface);
    }

    if (EFI_ERROR(Status) || *Interface == NULL)
    {
        *Interface = NULL;
        return EFI_ERROR(Status) ? EfiStatusToNtStatus(Status) : STATUS_NOT_FOUND;
    }

    return STATUS_SUCCESS;
}

EFI_DEVICE_PATH_PROTOCOL *
BlFwGetDevicePath(
    _In_ EFI_HANDLE Handle)
{
    PVOID DevicePath;

    if (!NT_SUCCESS(BlFwGetProtocol(Handle, &BlpDevicePathProtocolGuid, &DevicePath)))
        return NULL;

    return DevicePath;
}

/*
 * Firmware with fast boot only connects the boot device and the console.
 * Connecting everything recursively makes the other disks show up, it
 * costs time, so callers only do it when what they look for is missing.
 */
VOID
BlFwConnectAllControllers(VOID)
{
    EFI_HANDLE *Handles;
    ULONG Count, Index;

    if (!NT_SUCCESS(BlFwLocateHandles(NULL, &Handles, &Count)))
        return;

    TRACE("Connecting %lu handles\n", Count);
    for (Index = 0; Index < Count; Index++)
        BlpBootServices->ConnectController(Handles[Index], NULL, NULL, TRUE);

    BlFwFreePool(Handles);
}

PVOID
BlFwFindConfigurationTable(
    _In_ const EFI_GUID *Guid)
{
    UINTN Index;

    for (Index = 0; Index < BlpSystemTable->NumberOfTableEntries; Index++)
    {
        EFI_CONFIGURATION_TABLE *Entry = &BlpSystemTable->ConfigurationTable[Index];

        if (RtlEqualMemory(&Entry->VendorGuid, Guid, sizeof(EFI_GUID)))
            return Entry->VendorTable;
    }

    return NULL;
}

VOID
BlFwStall(
    _In_ ULONG Microseconds)
{
    if (!BlpBootServicesExited)
        BlpBootServices->Stall(Microseconds);
}

DECLSPEC_NORETURN
VOID
BlFwResetSystem(
    _In_ EFI_RESET_TYPE ResetType)
{
    BlpRuntimeServices->ResetSystem(ResetType, EFI_SUCCESS, 0, NULL);

    /* Should not get here */
    for (;;)
    {
        _disable();
        __halt();
    }
}

NTSTATUS
BlInitializeLibrary(
    _In_ EFI_HANDLE ImageHandle,
    _In_ EFI_SYSTEM_TABLE *SystemTable)
{
    NTSTATUS Status;
    PVOID LoadedImage;

    BlpImageHandle = ImageHandle;
    BlpSystemTable = SystemTable;
    BlpBootServices = SystemTable->BootServices;
    BlpRuntimeServices = SystemTable->RuntimeServices;
    BlpBootServicesExited = FALSE;

    /* The firmware reboots after 5 minutes otherwise, menus can wait longer */
    BlpBootServices->SetWatchdogTimer(0, 0, 0, NULL);

    BlDbgInitialize();

    Status = BlFwGetProtocol(ImageHandle, &BlpLoadedImageProtocolGuid, &LoadedImage);
    if (!NT_SUCCESS(Status))
    {
        ERR("No loaded image protocol on our own handle (0x%lx)\n", Status);
        return Status;
    }
    BlpLoadedImage = LoadedImage;

    TRACE("Image at %p, %I64u bytes, firmware '%S' rev 0x%x, UEFI %u.%u\n",
          BlpLoadedImage->ImageBase,
          BlpLoadedImage->ImageSize,
          SystemTable->FirmwareVendor ? SystemTable->FirmwareVendor : L"?",
          SystemTable->FirmwareRevision,
          SystemTable->Hdr.Revision >> 16,
          (SystemTable->Hdr.Revision & 0xFFFF) / 10);

    BlpTimeInitialize();

    Status = BlpMmInitialize();
    if (!NT_SUCCESS(Status))
        return Status;

    BlpInputInitialize();
    return STATUS_SUCCESS;
}

/* EOF */
