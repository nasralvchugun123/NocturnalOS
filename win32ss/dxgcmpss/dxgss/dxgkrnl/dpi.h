/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Display port interface: the host of WDDM kernel mode display drivers
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#ifndef _DXGKRNL_DPI_H_
#define _DXGKRNL_DPI_H_

/*
 * The tree is built for the Vista DDI. The port speaks the DDI of WDDM 2.3
 * to its miniports, so its sources see the headers at that revision; they
 * include this header first and share no DDI structure with the rest of
 * dxgkrnl.
 */
#ifdef _DXGKRNL_H_
#error dpi.h has to come before any other header of dxgkrnl
#endif
#undef DXGKDDI_INTERFACE_VERSION
#define DXGKDDI_INTERFACE_VERSION 0x8001    /* DXGKDDI_INTERFACE_VERSION_WDDM2_3 */

#include <ntifs.h>
#include <windef.h>
#include <winerror.h>
#include <wdmguid.h>
#include <d3dkmddi.h>
#include <dispmprt.h>

#include "dpiport.h"

#define DXGK_TAG_DPI        'pgxD'
#define DXGK_TAG_DPI_MAP    'mgxD'

/* What the port gives back through IOCTL_VIDEO_DDI_FUNC_REGISTER(_EX) */
typedef
NTSTATUS
(NTAPI *PDPI_INITIALIZE)(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath,
    _In_ PDRIVER_INITIALIZATION_DATA DriverInitializationData);

/* The DXGKRNL_INTERFACE revision the port implements, see dpicb.c */
#define DPI_KERNEL_INTERFACE_VERSION    DXGKDDI_INTERFACE_VERSION_WDDM2_3

/* One per miniport driver object, as its driver object extension */
typedef struct _DPI_DRIVER
{
    PDRIVER_OBJECT DriverObject;
    UNICODE_STRING RegistryPath;
    /* The DDI revision the miniport was built for, as it said */
    ULONG MiniportVersion;
    /* The part of its DRIVER_INITIALIZATION_DATA this port knows, the rest zero */
    DRIVER_INITIALIZATION_DATA Ddi;
} DPI_DRIVER, *PDPI_DRIVER;

typedef enum _DPI_ADAPTER_STATE
{
    DpiAdapterAdded = 0,
    DpiAdapterStarted,
    DpiAdapterStopped,
    DpiAdapterSurpriseRemoved,
    DpiAdapterRemoved
} DPI_ADAPTER_STATE;

typedef enum _DPI_INTERRUPT_MODE
{
    DpiInterruptNone = 0,
    DpiInterruptLine,
    DpiInterruptMessage
} DPI_INTERRUPT_MODE;

/* A mapping DxgkCbMapMemory made, for DxgkCbUnmapMemory to undo */
typedef struct _DPI_MAPPING
{
    LIST_ENTRY Link;
    PVOID VirtualAddress;
    SIZE_T Length;
} DPI_MAPPING, *PDPI_MAPPING;

/* Per node bookkeeping of what the interrupt routine of the miniport reported */
#define DPI_MAX_NODES   32

typedef struct _DPI_NODE_STATE
{
    volatile LONG LastCompletedFence;
    volatile LONG LastPreemptedFence;
    volatile LONG LastFaultedFence;
    volatile LONG FaultStatus;
} DPI_NODE_STATE, *PDPI_NODE_STATE;

/*
 * The device extension of the functional device object the port puts on the
 * physical device object of a display adapter. Its address is the
 * DeviceHandle the miniport gets in DXGKRNL_INTERFACE.
 */
typedef struct _DPI_ADAPTER
{
    ULONG Signature;
    LIST_ENTRY Link;                    /* DpiAdapterList */
    PDEVICE_OBJECT Fdo;
    PDEVICE_OBJECT Pdo;
    PDEVICE_OBJECT LowerDevice;
    PDPI_DRIVER Driver;
    PVOID MiniportContext;              /* from DxgkDdiAddDevice */
    DPI_ADAPTER_STATE State;
    IO_REMOVE_LOCK RemoveLock;

    /* Identity */
    GUID AdapterGuid;
    LUID AdapterLuid;
    USHORT VendorId;
    USHORT DeviceId;
    UNICODE_STRING DeviceRegistryPath;  /* the software key of the device */

    /* What START_DEVICE gave */
    PCM_RESOURCE_LIST RawResources;
    PCM_RESOURCE_LIST TranslatedResources;
    BUS_INTERFACE_STANDARD Bus;
    BOOLEAN HasBusInterface;

    /* The interrupt */
    DPI_INTERRUPT_MODE InterruptMode;
    PKINTERRUPT Interrupt;
    ULONG MessageVector;
    KSPIN_LOCK InterruptLock;           /* stands in when nothing is connected */
    KDPC Dpc;

    /* I/O space mappings made for the miniport */
    LIST_ENTRY MappingList;
    KSPIN_LOCK MappingLock;

    /* The interface handed to DxgkDdiStartDevice, it stays valid while started */
    DXGKRNL_INTERFACE Interface;
    DXGK_START_INFO StartInfo;
    ULONG NumberOfVideoPresentSources;
    ULONG NumberOfChildren;

    /* What the interrupt routine of the miniport reported */
    DPI_NODE_STATE Node[DPI_MAX_NODES];
    volatile LONG VSyncCount;
    volatile LONG InterruptCount;
    volatile LONG DpcCount;

    /* Power: the port owns the power policy of the adapter */
    DEVICE_POWER_STATE DevicePowerState;
    SYSTEM_POWER_STATE SystemPowerState;
    POWER_ACTION PowerAction;           /* of the system power IRP being served */
    DEVICE_POWER_STATE DeviceStateMap[PowerSystemMaximum];
} DPI_ADAPTER, *PDPI_ADAPTER;

#define DPI_ADAPTER_SIGNATURE   0x41495044  /* 'DPIA' */

extern LIST_ENTRY DpiAdapterList;
extern FAST_MUTEX DpiAdapterListLock;

/* dpi.c */
PDPI_ADAPTER DpiAdapterFromHandle(_In_ HANDLE DeviceHandle);
NTSTATUS DpiForwardIrpSynchronous(_In_ PDEVICE_OBJECT DeviceObject, _In_ PIRP Irp);
NTSTATUS DpiQueryLowerInterface(_In_ PDPI_ADAPTER Adapter, _In_ const GUID *InterfaceType,
                                _Out_ PINTERFACE Interface, _In_ USHORT Size, _In_ USHORT Version);

/* dpipnp.c */
DRIVER_DISPATCH DpiDispatchPnp;
KDEFERRED_ROUTINE DpiDpcRoutine;

/* dpipower.c */
DRIVER_DISPATCH DpiDispatchPower;
VOID DpiPowerInitialize(_In_ PDPI_ADAPTER Adapter);
VOID DpiPowerCaptureCapabilities(_In_ PDPI_ADAPTER Adapter, _In_ PDEVICE_CAPABILITIES Capabilities);
VOID DpiPowerAdapterStarted(_In_ PDPI_ADAPTER Adapter);

/* dpicb.c */
VOID DpiBuildKernelInterface(_In_ PDPI_ADAPTER Adapter, _Out_ PDXGKRNL_INTERFACE Interface);
VOID DpiUnmapAllMemory(_In_ PDPI_ADAPTER Adapter);

#endif /* _DXGKRNL_DPI_H_ */
