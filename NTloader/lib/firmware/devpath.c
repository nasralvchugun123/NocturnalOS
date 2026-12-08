/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     UEFI device path helpers
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

/* FUNCTIONS ******************************************************************/

ULONG
BlDevicePathNodeLength(
    _In_ EFI_DEVICE_PATH_PROTOCOL *Node)
{
    return (ULONG)Node->Length[0] | ((ULONG)Node->Length[1] << 8);
}

BOOLEAN
BlDevicePathIsEnd(
    _In_ EFI_DEVICE_PATH_PROTOCOL *Node)
{
    /* A malformed node length would loop forever, treat it as the end */
    return (Node->Type == END_DEVICE_PATH_TYPE &&
            Node->SubType == END_ENTIRE_DEVICE_PATH_SUBTYPE) ||
           BlDevicePathNodeLength(Node) < sizeof(EFI_DEVICE_PATH_PROTOCOL);
}

EFI_DEVICE_PATH_PROTOCOL *
BlDevicePathNextNode(
    _In_ EFI_DEVICE_PATH_PROTOCOL *Node)
{
    return (EFI_DEVICE_PATH_PROTOCOL *)((PUCHAR)Node + BlDevicePathNodeLength(Node));
}

/* Size without the end node */
ULONG
BlDevicePathSize(
    _In_ EFI_DEVICE_PATH_PROTOCOL *DevicePath)
{
    EFI_DEVICE_PATH_PROTOCOL *Node = DevicePath;

    while (!BlDevicePathIsEnd(Node))
        Node = BlDevicePathNextNode(Node);

    return (ULONG)((PUCHAR)Node - (PUCHAR)DevicePath);
}

EFI_DEVICE_PATH_PROTOCOL *
BlDevicePathLastNode(
    _In_ EFI_DEVICE_PATH_PROTOCOL *DevicePath)
{
    EFI_DEVICE_PATH_PROTOCOL *Node = DevicePath, *Last = NULL;

    while (!BlDevicePathIsEnd(Node))
    {
        Last = Node;
        Node = BlDevicePathNextNode(Node);
    }

    return Last;
}

/* TRUE when every node of Prefix starts DevicePath and DevicePath is longer */
BOOLEAN
BlDevicePathIsPrefix(
    _In_ EFI_DEVICE_PATH_PROTOCOL *Prefix,
    _In_ EFI_DEVICE_PATH_PROTOCOL *DevicePath)
{
    ULONG PrefixSize = BlDevicePathSize(Prefix);
    ULONG Size = BlDevicePathSize(DevicePath);

    if (PrefixSize == 0 || PrefixSize >= Size)
        return FALSE;

    return RtlEqualMemory(Prefix, DevicePath, PrefixSize);
}

/* Device path of the volume plus a file path node, from the heap */
EFI_DEVICE_PATH_PROTOCOL *
BlDevicePathAppendFile(
    _In_ EFI_DEVICE_PATH_PROTOCOL *DevicePath,
    _In_ PCSTR FilePath)
{
    ULONG BaseSize = BlDevicePathSize(DevicePath);
    ULONG NameLength = (ULONG)strlen(FilePath) + 1;
    ULONG NodeSize = SIZE_OF_FILEPATH_DEVICE_PATH + NameLength * sizeof(CHAR16);
    EFI_DEVICE_PATH_PROTOCOL *Result, *End;
    FILEPATH_DEVICE_PATH *File;

    if (NodeSize > 0xFFFF)
        return NULL;

    Result = BlMmAllocateHeap(BaseSize + NodeSize + sizeof(EFI_DEVICE_PATH_PROTOCOL));
    if (!Result)
        return NULL;

    RtlCopyMemory(Result, DevicePath, BaseSize);

    File = (FILEPATH_DEVICE_PATH *)((PUCHAR)Result + BaseSize);
    File->Header.Type = MEDIA_DEVICE_PATH;
    File->Header.SubType = MEDIA_FILEPATH_DP;
    File->Header.Length[0] = (UINT8)(NodeSize & 0xFF);
    File->Header.Length[1] = (UINT8)(NodeSize >> 8);
    BlStringToWide(File->PathName, NameLength, FilePath);

    End = (EFI_DEVICE_PATH_PROTOCOL *)((PUCHAR)File + NodeSize);
    End->Type = END_DEVICE_PATH_TYPE;
    End->SubType = END_ENTIRE_DEVICE_PATH_SUBTYPE;
    End->Length[0] = sizeof(EFI_DEVICE_PATH_PROTOCOL);
    End->Length[1] = 0;

    return Result;
}

/* EOF */
