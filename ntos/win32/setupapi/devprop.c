/*
 * PROJECT:     NocturnalOS
 * LICENSE:     LGPL-2.1-or-later
 * PURPOSE:     Vista+ unified device property model (DEVPROPKEY) on top of the
 *              classic device registry properties
 */

#include "setupapi_private.h"
#include <devpropdef.h>

typedef struct _DEVPROP_MAP
{
    GUID fmtid;
    ULONG pid;
    ULONG RegProperty;      /* CM_DRP_xxx, or one of the special ids below */
    DEVPROPTYPE Type;
} DEVPROP_MAP;

#define SPECIAL_INSTANCE_ID 0x10000
#define SPECIAL_PARENT      0x10001
#define SPECIAL_NAME        0x10002

/* {a45c254e-df1c-4efd-8020-67d146a850e0}: DEVPKEY_Device_* */
#define DEVICE_FMTID { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }

static const DEVPROP_MAP DevPropMap[] =
{
    { DEVICE_FMTID,  2, CM_DRP_DEVICEDESC,                  DEVPROP_TYPE_STRING },
    { DEVICE_FMTID,  3, CM_DRP_HARDWAREID,                  DEVPROP_TYPE_STRING_LIST },
    { DEVICE_FMTID,  4, CM_DRP_COMPATIBLEIDS,               DEVPROP_TYPE_STRING_LIST },
    { DEVICE_FMTID,  6, CM_DRP_SERVICE,                     DEVPROP_TYPE_STRING },
    { DEVICE_FMTID,  9, CM_DRP_CLASS,                       DEVPROP_TYPE_STRING },
    { DEVICE_FMTID, 10, CM_DRP_CLASSGUID,                   DEVPROP_TYPE_GUID },
    { DEVICE_FMTID, 11, CM_DRP_DRIVER,                      DEVPROP_TYPE_STRING },
    { DEVICE_FMTID, 12, CM_DRP_CONFIGFLAGS,                 DEVPROP_TYPE_UINT32 },
    { DEVICE_FMTID, 13, CM_DRP_MFG,                         DEVPROP_TYPE_STRING },
    { DEVICE_FMTID, 14, CM_DRP_FRIENDLYNAME,                DEVPROP_TYPE_STRING },
    { DEVICE_FMTID, 15, CM_DRP_LOCATION_INFORMATION,        DEVPROP_TYPE_STRING },
    { DEVICE_FMTID, 16, CM_DRP_PHYSICAL_DEVICE_OBJECT_NAME, DEVPROP_TYPE_STRING },
    { DEVICE_FMTID, 17, CM_DRP_CAPABILITIES,                DEVPROP_TYPE_UINT32 },
    { DEVICE_FMTID, 18, CM_DRP_UI_NUMBER,                   DEVPROP_TYPE_UINT32 },
    { DEVICE_FMTID, 19, CM_DRP_UPPERFILTERS,                DEVPROP_TYPE_STRING_LIST },
    { DEVICE_FMTID, 20, CM_DRP_LOWERFILTERS,                DEVPROP_TYPE_STRING_LIST },
    { DEVICE_FMTID, 21, CM_DRP_BUSTYPEGUID,                 DEVPROP_TYPE_GUID },
    { DEVICE_FMTID, 22, CM_DRP_LEGACYBUSTYPE,               DEVPROP_TYPE_UINT32 },
    { DEVICE_FMTID, 23, CM_DRP_BUSNUMBER,                   DEVPROP_TYPE_UINT32 },
    { DEVICE_FMTID, 24, CM_DRP_ENUMERATOR_NAME,             DEVPROP_TYPE_STRING },
    { DEVICE_FMTID, 30, CM_DRP_ADDRESS,                     DEVPROP_TYPE_UINT32 },
    /* DEVPKEY_Device_InstanceId */
    { { 0x78c34fc8, 0x104a, 0x4aca, { 0x9e, 0xa4, 0x52, 0x4d, 0x52, 0x99, 0x6e, 0x57 } }, 256,
      SPECIAL_INSTANCE_ID, DEVPROP_TYPE_STRING },
    /* DEVPKEY_Device_Parent */
    { { 0x4340a6c5, 0x93fa, 0x4706, { 0x97, 0x2c, 0x7b, 0x64, 0x80, 0x08, 0xa5, 0xa7 } }, 8,
      SPECIAL_PARENT, DEVPROP_TYPE_STRING },
    /* DEVPKEY_NAME: friendly name, falling back to the description */
    { { 0xb725f130, 0x47ef, 0x101a, { 0xa5, 0xf1, 0x02, 0x60, 0x8c, 0x9e, 0xeb, 0xac } }, 10,
      SPECIAL_NAME, DEVPROP_TYPE_STRING },
};

static const DEVPROP_MAP *
DevPropLookup(const DEVPROPKEY *Key)
{
    ULONG i;
    for (i = 0; i < ARRAYSIZE(DevPropMap); i++)
    {
        if (IsEqualGUID(&DevPropMap[i].fmtid, &Key->fmtid) && DevPropMap[i].pid == Key->pid)
            return &DevPropMap[i];
    }
    return NULL;
}

/* Reads the raw value behind a mapped key into Raw (string data or DWORD) */
static CONFIGRET
DevPropReadRaw(DEVINST dnDevInst, const DEVPROP_MAP *Map, PBYTE Raw, PULONG RawSize, HMACHINE hMachine)
{
    ULONG RegType;
    CONFIGRET cr;

    switch (Map->RegProperty)
    {
        case SPECIAL_INSTANCE_ID:
            cr = CM_Get_Device_ID_ExW(dnDevInst, (PWSTR)Raw, *RawSize / sizeof(WCHAR), 0, hMachine);
            if (cr == CR_SUCCESS)
                *RawSize = (ULONG)(wcslen((PWSTR)Raw) + 1) * sizeof(WCHAR);
            return cr;

        case SPECIAL_PARENT:
        {
            DEVINST Parent;
            cr = CM_Get_Parent_Ex(&Parent, dnDevInst, 0, hMachine);
            if (cr != CR_SUCCESS)
                return CR_NO_SUCH_VALUE;
            cr = CM_Get_Device_ID_ExW(Parent, (PWSTR)Raw, *RawSize / sizeof(WCHAR), 0, hMachine);
            if (cr == CR_SUCCESS)
                *RawSize = (ULONG)(wcslen((PWSTR)Raw) + 1) * sizeof(WCHAR);
            return cr;
        }

        case SPECIAL_NAME:
        {
            ULONG Size = *RawSize;
            cr = CM_Get_DevNode_Registry_Property_ExW(dnDevInst, CM_DRP_FRIENDLYNAME, &RegType,
                                                     Raw, &Size, 0, hMachine);
            if (cr != CR_SUCCESS)
            {
                Size = *RawSize;
                cr = CM_Get_DevNode_Registry_Property_ExW(dnDevInst, CM_DRP_DEVICEDESC, &RegType,
                                                         Raw, &Size, 0, hMachine);
            }
            *RawSize = Size;
            return cr;
        }

        default:
            return CM_Get_DevNode_Registry_Property_ExW(dnDevInst, Map->RegProperty, &RegType,
                                                       Raw, RawSize, 0, hMachine);
    }
}

CONFIGRET
WINAPI
CM_Get_DevNode_Property_ExW(
    _In_ DEVINST dnDevInst,
    _In_ const DEVPROPKEY *PropertyKey,
    _Out_ DEVPROPTYPE *PropertyType,
    _Out_writes_bytes_opt_(*PropertyBufferSize) PBYTE PropertyBuffer,
    _Inout_ PULONG PropertyBufferSize,
    _In_ ULONG ulFlags,
    _In_opt_ HMACHINE hMachine)
{
    const DEVPROP_MAP *Map;
    BYTE Raw[2048];
    ULONG RawSize = sizeof(Raw), Needed;
    PBYTE Data = Raw;
    GUID Guid;
    CONFIGRET cr;

    if (!PropertyKey || !PropertyType || !PropertyBufferSize)
        return CR_INVALID_POINTER;
    if (!PropertyBuffer && *PropertyBufferSize)
        return CR_INVALID_POINTER;
    if (ulFlags)
        return CR_INVALID_FLAG;
    if (!dnDevInst)
        return CR_INVALID_DEVNODE;

    Map = DevPropLookup(PropertyKey);
    if (!Map)
        return CR_NO_SUCH_VALUE;

    cr = DevPropReadRaw(dnDevInst, Map, Raw, &RawSize, hMachine);
    if (cr == CR_BUFFER_SMALL)
        return CR_FAILURE;  /* registry value larger than any sane property */
    if (cr != CR_SUCCESS)
        return (cr == CR_INVALID_DEVNODE) ? cr : CR_NO_SUCH_VALUE;

    Needed = RawSize;
    if (Map->Type == DEVPROP_TYPE_GUID)
    {
        if (Map->RegProperty == CM_DRP_BUSTYPEGUID && RawSize == sizeof(GUID))
        {
            Guid = *(GUID *)Raw;    /* stored binary */
        }
        else
        {
            UNICODE_STRING String;
            RtlInitUnicodeString(&String, (PWSTR)Raw);
            if (!NT_SUCCESS(RtlGUIDFromString(&String, &Guid)))
                return CR_NO_SUCH_VALUE;
        }
        Data = (PBYTE)&Guid;
        Needed = sizeof(GUID);
    }

    *PropertyType = Map->Type;
    if (*PropertyBufferSize < Needed)
    {
        *PropertyBufferSize = Needed;
        return CR_BUFFER_SMALL;
    }

    RtlCopyMemory(PropertyBuffer, Data, Needed);
    *PropertyBufferSize = Needed;
    return CR_SUCCESS;
}

CONFIGRET
WINAPI
CM_Get_DevNode_PropertyW(
    _In_ DEVINST dnDevInst,
    _In_ const DEVPROPKEY *PropertyKey,
    _Out_ DEVPROPTYPE *PropertyType,
    _Out_writes_bytes_opt_(*PropertyBufferSize) PBYTE PropertyBuffer,
    _Inout_ PULONG PropertyBufferSize,
    _In_ ULONG ulFlags)
{
    return CM_Get_DevNode_Property_ExW(dnDevInst, PropertyKey, PropertyType, PropertyBuffer,
                                       PropertyBufferSize, ulFlags, NULL);
}

BOOL
WINAPI
SetupDiGetDevicePropertyW(
    _In_ HDEVINFO DeviceInfoSet,
    _In_ PSP_DEVINFO_DATA DeviceInfoData,
    _In_ const DEVPROPKEY *PropertyKey,
    _Out_ DEVPROPTYPE *PropertyType,
    _Out_writes_bytes_opt_(PropertyBufferSize) PBYTE PropertyBuffer,
    _In_ DWORD PropertyBufferSize,
    _Out_opt_ PDWORD RequiredSize,
    _In_ DWORD Flags)
{
    ULONG Size = PropertyBufferSize;
    CONFIGRET cr;

    if (!DeviceInfoSet || DeviceInfoSet == INVALID_HANDLE_VALUE)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (!DeviceInfoData || DeviceInfoData->cbSize != sizeof(SP_DEVINFO_DATA) ||
        !PropertyKey || !PropertyType)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (Flags)
    {
        SetLastError(ERROR_INVALID_FLAGS);
        return FALSE;
    }

    cr = CM_Get_DevNode_Property_ExW(DeviceInfoData->DevInst, PropertyKey, PropertyType,
                                     PropertyBuffer, &Size, 0, NULL);
    if (RequiredSize && (cr == CR_SUCCESS || cr == CR_BUFFER_SMALL))
        *RequiredSize = Size;

    switch (cr)
    {
        case CR_SUCCESS:
            return TRUE;
        case CR_BUFFER_SMALL:
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        case CR_NO_SUCH_VALUE:
            SetLastError(ERROR_NOT_FOUND);
            return FALSE;
        default:
            SetLastError(ERROR_INVALID_DATA);
            return FALSE;
    }
}
