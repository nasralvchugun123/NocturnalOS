/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Ventoy boot hand-off, shared by the loader and the kernel
 *
 * Ventoy boots an ISO file straight off its USB stick: firmware only sees a
 * virtual block device, which is gone once the OS takes over. Ventoy leaves
 * a description of where the image lives on the stick, so the OS can map it
 * again. Layouts follow Ventoy's ventoy_os_param / ventoy_image_location
 * (packed, little endian). The loader copies both and hands them over in
 * LOADER_PARAMETER_EXTENSION::VentoyParam as a VENTOY_HANDOFF.
 */

#pragma once

/* {77772020-2E77-6576-6E74-6F792E6E6574}, "  www.ventoy.net" */
#define VENTOY_GUID_INIT \
    { 0x77772020, 0x2E77, 0x6576, { 0x6E, 0x74, 0x6F, 0x79, 0x2E, 0x6E, 0x65, 0x74 } }

/* UEFI: volatile variable holding VENTOY_OS_PARAM, vendor GUID VENTOY_GUID */
#define VENTOY_OS_PARAM_VARIABLE    L"VentoyOsParam"

/* Offsets in sector 0 of the Ventoy stick that identify it */
#define VENTOY_MBR_DISK_GUID_OFFSET 0x180
#define VENTOY_MBR_SIGNATURE_OFFSET 0x1B8

#define VENTOY_ISO_SECTOR_SIZE      2048

#include <pshpack1.h>

typedef struct _VENTOY_OS_PARAM
{
    GUID Guid;                          /* VENTOY_GUID */
    UCHAR Checksum;                     /* all 512 bytes sum up to 0 */
    UCHAR DiskGuid[16];                 /* copy of stick sector 0 at 0x180 */
    ULONGLONG DiskSize;                 /* stick size in bytes */
    USHORT DiskPartitionId;             /* 1-based partition holding the image */
    USHORT DiskPartitionType;           /* 0 exFAT, 1 NTFS */
    CHAR ImagePath[384];                /* UTF-8, relative to that partition */
    ULONGLONG ImageSize;                /* in bytes */
    ULONGLONG ImageLocationAddress;     /* physical, VENTOY_IMAGE_LOCATION */
    ULONG ImageLocationLength;
    UCHAR Reserved1[32];
    UCHAR DiskSignature[4];             /* copy of stick sector 0 at 0x1B8 */
    UCHAR Reserved2[27];
} VENTOY_OS_PARAM, *PVENTOY_OS_PARAM;

typedef struct _VENTOY_IMAGE_REGION
{
    ULONG ImageSectorCount;             /* in ImageSectorSize units */
    ULONG ImageStartSector;             /* in ImageSectorSize units */
    ULONGLONG DiskStartSector;          /* in DiskSectorSize units, whole disk */
} VENTOY_IMAGE_REGION, *PVENTOY_IMAGE_REGION;

typedef struct _VENTOY_IMAGE_LOCATION
{
    GUID Guid;
    ULONG ImageSectorSize;
    ULONG DiskSectorSize;
    ULONG RegionCount;
    VENTOY_IMAGE_REGION Regions[ANYSIZE_ARRAY];
} VENTOY_IMAGE_LOCATION, *PVENTOY_IMAGE_LOCATION;

#include <poppack.h>

C_ASSERT(sizeof(VENTOY_OS_PARAM) == 512);
C_ASSERT(sizeof(VENTOY_IMAGE_REGION) == 16);
C_ASSERT(FIELD_OFFSET(VENTOY_IMAGE_LOCATION, Regions) == 28);

/* Way too many fragments means the table is garbage */
#define VENTOY_MAX_REGIONS          65536

#define VENTOY_LOCATION_SIZE(Count) \
    (FIELD_OFFSET(VENTOY_IMAGE_LOCATION, Regions) + (Count) * sizeof(VENTOY_IMAGE_REGION))

/* What the loader passes on: the parameter block, then the location table */
typedef struct _VENTOY_HANDOFF
{
    ULONG Size;                         /* whole block, header included */
    VENTOY_OS_PARAM OsParam;
    VENTOY_IMAGE_LOCATION Location;     /* variable length */
} VENTOY_HANDOFF, *PVENTOY_HANDOFF;

static __inline BOOLEAN
VentoyIsValidOsParam(
    _In_ const VENTOY_OS_PARAM* Param)
{
    static const GUID VentoyGuid = VENTOY_GUID_INIT;
    const UCHAR* Byte = (const UCHAR*)Param;
    UCHAR Sum = 0;
    ULONG i;

    if (RtlCompareMemory(&Param->Guid, &VentoyGuid, sizeof(GUID)) != sizeof(GUID))
        return FALSE;

    for (i = 0; i < sizeof(*Param); i++)
        Sum += Byte[i];

    return (Sum == 0) &&
           (Param->DiskSize != 0) &&
           (Param->ImageLocationAddress != 0);
}

/* Length is what the caller can vouch for, the table claims the rest */
static __inline BOOLEAN
VentoyIsValidLocation(
    _In_ const VENTOY_IMAGE_LOCATION* Location,
    _In_ ULONG Length)
{
    if (Length < VENTOY_LOCATION_SIZE(1))
        return FALSE;

    if (Location->RegionCount == 0 ||
        Location->RegionCount > VENTOY_MAX_REGIONS ||
        VENTOY_LOCATION_SIZE(Location->RegionCount) > Length)
    {
        return FALSE;
    }

    /* 512 or 4096 byte stick sectors, sectors that divide the image ones */
    if ((Location->DiskSectorSize != 512 && Location->DiskSectorSize != 4096) ||
        Location->ImageSectorSize < Location->DiskSectorSize ||
        Location->ImageSectorSize % Location->DiskSectorSize != 0)
    {
        return FALSE;
    }

    return TRUE;
}
