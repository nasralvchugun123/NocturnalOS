/*
 * PROJECT:     NocturnalOS Boot Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Firmware boot entry (Boot####) for an installed system
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <bm.h>

DBG_DEFAULT_CHANNEL(BOOTMGR);

/* GLOBALS ********************************************************************/

#define BM_BOOT_MANAGER_PATH    "\\EFI\\NocturnalOS\\bootmgfw.efi"
#define BM_FALLBACK_PATH        "\\EFI\\BOOT\\BOOTX64.EFI"
#define BM_ENTRY_DESCRIPTION    L"NocturnalOS"

#define LOAD_OPTION_ACTIVE      0x00000001

#define BM_VARIABLE_ATTRIBUTES  (EFI_VARIABLE_NON_VOLATILE | \
                                 EFI_VARIABLE_BOOTSERVICE_ACCESS | \
                                 EFI_VARIABLE_RUNTIME_ACCESS)

/* FUNCTIONS ******************************************************************/

/* The file path node of a device path as ASCII, or FALSE */
static
BOOLEAN
BmpGetFilePath(
    _In_ EFI_DEVICE_PATH_PROTOCOL *DevicePath,
    _In_ ULONG MaxSize,
    _Out_writes_(Size) PSTR Path,
    _In_ ULONG Size)
{
    EFI_DEVICE_PATH_PROTOCOL *Node = DevicePath;
    PUCHAR End = (PUCHAR)DevicePath + MaxSize;

    while ((PUCHAR)Node + sizeof(*Node) <= End && !BlDevicePathIsEnd(Node))
    {
        if (Node->Type == MEDIA_DEVICE_PATH && Node->SubType == MEDIA_FILEPATH_DP)
        {
            FILEPATH_DEVICE_PATH *File = (FILEPATH_DEVICE_PATH *)Node;
            ULONG Characters = (BlDevicePathNodeLength(Node) - SIZE_OF_FILEPATH_DEVICE_PATH) / sizeof(CHAR16);
            WCHAR Buffer[BL_MAX_PATH];

            Characters = min(Characters, RTL_NUMBER_OF(Buffer) - 1);
            RtlCopyMemory(Buffer, File->PathName, Characters * sizeof(CHAR16));
            Buffer[Characters] = UNICODE_NULL;
            BlWideToString(Path, Size, Buffer);
            return TRUE;
        }
        Node = BlDevicePathNextNode(Node);
    }

    return FALSE;
}

static
HARDDRIVE_DEVICE_PATH *
BmpGetHardDriveNode(
    _In_ EFI_DEVICE_PATH_PROTOCOL *DevicePath,
    _In_ ULONG MaxSize)
{
    EFI_DEVICE_PATH_PROTOCOL *Node = DevicePath;
    PUCHAR End = (PUCHAR)DevicePath + MaxSize;

    while ((PUCHAR)Node + sizeof(*Node) <= End && !BlDevicePathIsEnd(Node))
    {
        if (Node->Type == MEDIA_DEVICE_PATH && Node->SubType == MEDIA_HARDDRIVE_DP &&
            BlDevicePathNodeLength(Node) >= sizeof(HARDDRIVE_DEVICE_PATH))
        {
            return (HARDDRIVE_DEVICE_PATH *)Node;
        }
        Node = BlDevicePathNextNode(Node);
    }

    return NULL;
}

/* Does Boot#### start our boot manager on our partition? */
static
BOOLEAN
BmpEntryIsOurs(
    _In_reads_bytes_(Size) PUCHAR Option,
    _In_ ULONG Size,
    _In_ HARDDRIVE_DEVICE_PATH *Partition)
{
    ULONG Offset = sizeof(UINT32) + sizeof(UINT16);
    UINT16 PathLength;
    HARDDRIVE_DEVICE_PATH *HardDrive;
    CHAR Path[BL_MAX_PATH];

    if (Size < Offset)
        return FALSE;

    PathLength = *(UINT16 *)(Option + sizeof(UINT32));

    /* Skip the description */
    while (Offset + sizeof(CHAR16) <= Size && *(CHAR16 *)(Option + Offset))
        Offset += sizeof(CHAR16);
    Offset += sizeof(CHAR16);

    if (Offset + PathLength > Size || PathLength < sizeof(EFI_DEVICE_PATH_PROTOCOL))
        return FALSE;

    HardDrive = BmpGetHardDriveNode((EFI_DEVICE_PATH_PROTOCOL *)(Option + Offset), PathLength);
    if (!HardDrive || HardDrive->PartitionNumber != Partition->PartitionNumber ||
        !RtlEqualMemory(HardDrive->Signature, Partition->Signature, sizeof(Partition->Signature)))
    {
        return FALSE;
    }

    if (!BmpGetFilePath((EFI_DEVICE_PATH_PROTOCOL *)(Option + Offset), PathLength, Path, sizeof(Path)))
        return FALSE;

    return _stricmp(Path, BM_BOOT_MANAGER_PATH) == 0;
}

/*
 * An installed system gets a "NocturnalOS" entry in the firmware boot menu
 * pointing at \EFI\NocturnalOS\bootmgfw.efi. Created once, when missing
 * (fresh install, NVRAM reset), never reordered afterwards: the user's
 * firmware settings win.
 */
VOID
BmEnsureFirmwareBootEntry(VOID)
{
    PBL_BLOCK_DEVICE Device = BmGetBootDevice();
    HARDDRIVE_DEVICE_PATH *Partition;
    CHAR OwnPath[BL_MAX_PATH];
    PUINT16 BootOrder = NULL, NewOrder;
    ULONG BootOrderSize = 0, Index, Count;
    WCHAR Name[16];
    PUCHAR Option;
    ULONG OptionSize, Number;
    PBL_VOLUME Volume;
    ULONG NodeSize, PathChars;
    FILEPATH_DEVICE_PATH *FileNode;
    EFI_DEVICE_PATH_PROTOCOL *End;

    if (!Device || Device->Kind != BlDevicePartition || !Device->Parent ||
        Device->Parent->Removable || Device->Parent->Usb || !Device->DevicePath)
    {
        return;
    }

    if (!BlpLoadedImage->FilePath ||
        !BmpGetFilePath(BlpLoadedImage->FilePath, 0x10000, OwnPath, sizeof(OwnPath)))
    {
        return;
    }

    /* From the fallback path only when the real boot manager is next to it */
    if (_stricmp(OwnPath, BM_BOOT_MANAGER_PATH) != 0)
    {
        if (_stricmp(OwnPath, BM_FALLBACK_PATH) != 0 ||
            !NT_SUCCESS(BlVolumeOpen(BlpLoadedImage->DeviceHandle, &Volume)) ||
            !BlFileExists(Volume, BM_BOOT_MANAGER_PATH))
        {
            return;
        }
    }

    Partition = BmpGetHardDriveNode(Device->DevicePath, 0x10000);
    if (!Partition)
        return;

    /* Already there? */
    if (NT_SUCCESS(BlFwGetVariableAllocate(EFI_BOOT_ORDER_VARIABLE_NAME, &BlpGlobalVariableGuid,
                                           (PVOID *)&BootOrder, &BootOrderSize, NULL)))
    {
        for (Index = 0; Index < BootOrderSize / sizeof(UINT16); Index++)
        {
            RtlStringCbPrintfW(Name, sizeof(Name), L"Boot%04X", BootOrder[Index]);
            if (NT_SUCCESS(BlFwGetVariableAllocate(Name, &BlpGlobalVariableGuid,
                                                   (PVOID *)&Option, &OptionSize, NULL)))
            {
                BOOLEAN Ours = BmpEntryIsOurs(Option, OptionSize, Partition);

                BlMmFreeHeap(Option);
                if (Ours)
                {
                    BlMmFreeHeap(BootOrder);
                    return;
                }
            }
        }
    }

    /* First free number */
    for (Number = 0; Number < 0x1000; Number++)
    {
        ULONG Size = 0;

        RtlStringCbPrintfW(Name, sizeof(Name), L"Boot%04X", Number);
        if (BlFwGetVariable(Name, &BlpGlobalVariableGuid, NULL, &Size, NULL) == STATUS_NOT_FOUND)
            break;
    }

    /* EFI_LOAD_OPTION: attributes, path length, description, HD node + file node + end */
    PathChars = (ULONG)strlen(BM_BOOT_MANAGER_PATH) + 1;
    NodeSize = SIZE_OF_FILEPATH_DEVICE_PATH + PathChars * sizeof(CHAR16);
    OptionSize = sizeof(UINT32) + sizeof(UINT16) + sizeof(BM_ENTRY_DESCRIPTION) +
                 sizeof(HARDDRIVE_DEVICE_PATH) + NodeSize + sizeof(EFI_DEVICE_PATH_PROTOCOL);

    Option = BlMmAllocateHeap(OptionSize);
    if (!Option)
        goto Cleanup;

    *(UINT32 *)Option = LOAD_OPTION_ACTIVE;
    *(UINT16 *)(Option + sizeof(UINT32)) =
        (UINT16)(sizeof(HARDDRIVE_DEVICE_PATH) + NodeSize + sizeof(EFI_DEVICE_PATH_PROTOCOL));
    RtlCopyMemory(Option + sizeof(UINT32) + sizeof(UINT16), BM_ENTRY_DESCRIPTION, sizeof(BM_ENTRY_DESCRIPTION));

    Index = sizeof(UINT32) + sizeof(UINT16) + sizeof(BM_ENTRY_DESCRIPTION);
    RtlCopyMemory(Option + Index, Partition, sizeof(HARDDRIVE_DEVICE_PATH));
    Index += sizeof(HARDDRIVE_DEVICE_PATH);

    FileNode = (FILEPATH_DEVICE_PATH *)(Option + Index);
    FileNode->Header.Type = MEDIA_DEVICE_PATH;
    FileNode->Header.SubType = MEDIA_FILEPATH_DP;
    FileNode->Header.Length[0] = (UINT8)(NodeSize & 0xFF);
    FileNode->Header.Length[1] = (UINT8)(NodeSize >> 8);
    BlStringToWide(FileNode->PathName, PathChars, BM_BOOT_MANAGER_PATH);
    Index += NodeSize;

    End = (EFI_DEVICE_PATH_PROTOCOL *)(Option + Index);
    End->Type = END_DEVICE_PATH_TYPE;
    End->SubType = END_ENTIRE_DEVICE_PATH_SUBTYPE;
    End->Length[0] = sizeof(EFI_DEVICE_PATH_PROTOCOL);
    End->Length[1] = 0;

    if (!NT_SUCCESS(BlFwSetVariable(Name, &BlpGlobalVariableGuid, BM_VARIABLE_ATTRIBUTES, Option, OptionSize)))
        goto Cleanup;

    /* A new entry goes first, that is why it was installed */
    Count = BootOrder ? BootOrderSize / sizeof(UINT16) : 0;
    NewOrder = BlMmAllocateHeap((Count + 1) * sizeof(UINT16));
    if (NewOrder)
    {
        NewOrder[0] = (UINT16)Number;
        if (Count)
            RtlCopyMemory(&NewOrder[1], BootOrder, Count * sizeof(UINT16));

        BlFwSetVariable(EFI_BOOT_ORDER_VARIABLE_NAME, &BlpGlobalVariableGuid, BM_VARIABLE_ATTRIBUTES,
                        NewOrder, (Count + 1) * sizeof(UINT16));
        BlMmFreeHeap(NewOrder);
    }

    TRACE("Created firmware boot entry Boot%04lX\n", Number);

Cleanup:
    BlMmFreeHeap(Option);
    BlMmFreeHeap(BootOrder);
}

/* EOF */
