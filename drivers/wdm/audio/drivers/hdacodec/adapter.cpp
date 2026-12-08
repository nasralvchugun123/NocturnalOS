/*
 * PROJECT:     NocturnalOS HD Audio codec driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Driver entry and adapter start
 * FILE:        drivers/wdm/audio/drivers/hdacodec/adapter.cpp
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "hdacodec.h"

#include <debug.h>

#define HDA_PDO_SLOT(Fdo) ((PDEVICE_OBJECT *)((PUCHAR)(Fdo)->DeviceExtension + PORT_CLASS_DEVICE_EXTENSION_SIZE))

static NTSTATUS
InstallSubdevice(PDEVICE_OBJECT Fdo, PIRP Irp, PCWSTR Name, REFGUID PortClass,
                 PFNCREATEINSTANCE Create, PUNKNOWN Adapter, PUNKNOWN *OutPort)
{
    PPORT Port = NULL;
    PUNKNOWN Miniport = NULL;
    NTSTATUS Status;

    Status = PcNewPort(&Port, PortClass);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = Create(&Miniport, GUID_NULL, NULL, NonPagedPool);
    if (NT_SUCCESS(Status))
        Status = Port->Init(Fdo, Irp, Miniport, Adapter, NULL);
    if (NT_SUCCESS(Status))
        Status = PcRegisterSubdevice(Fdo, (PWCHAR)Name, Port);
    if (NT_SUCCESS(Status))
        Status = Port->QueryInterface(IID_IUnknown, (PVOID *)OutPort);

    if (!NT_SUCCESS(Status))
        DPRINT1("hdacodec: subdevice %S failed (%lx)\n", Name, Status);
    if (Miniport)
        Miniport->Release();
    Port->Release();
    return Status;
}

static NTSTATUS NTAPI
StartDevice(PDEVICE_OBJECT Fdo, PIRP Irp, PRESOURCELIST ResourceList)
{
    PUNKNOWN WavePort = NULL, TopoPort = NULL;
    CHdaCodec *Codec;
    NTSTATUS Status;

    Codec = new(NonPagedPool, HDA_TAG) CHdaCodec(NULL);
    if (!Codec)
        return STATUS_INSUFFICIENT_RESOURCES;
    Codec->AddRef();

    Status = Codec->Init(Fdo, *HDA_PDO_SLOT(Fdo));
    if (!NT_SUCCESS(Status))
    {
        Codec->Release();
        return Status;
    }

    PcRegisterAdapterPowerManagement(PUNKNOWN(PADAPTERPOWERMANAGEMENT(Codec)), Fdo);

    Status = InstallSubdevice(Fdo, Irp, L"Topology", CLSID_PortTopology, CreateMiniportTopology,
                              PUNKNOWN(PADAPTERPOWERMANAGEMENT(Codec)), &TopoPort);
    if (NT_SUCCESS(Status))
        Status = InstallSubdevice(Fdo, Irp, L"Wave", CLSID_PortWaveCyclic, CreateMiniportWave,
                                  PUNKNOWN(PADAPTERPOWERMANAGEMENT(Codec)), &WavePort);
    if (NT_SUCCESS(Status))
        Status = PcRegisterPhysicalConnection(Fdo, WavePort, WAVE_PIN_BRIDGE, TopoPort, TOPO_PIN_WAVE);

    if (WavePort)
        WavePort->Release();
    if (TopoPort)
        TopoPort->Release();
    Codec->Release();
    return Status;
}

static NTSTATUS NTAPI
AddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo)
{
    NTSTATUS Status;

    Status = PcAddAdapterDevice(DriverObject, Pdo, StartDevice, 4,
                                PORT_CLASS_DEVICE_EXTENSION_SIZE + sizeof(PDEVICE_OBJECT));
    if (!NT_SUCCESS(Status))
        return Status;

    /* the device portcls just created heads the driver's list */
    *HDA_PDO_SLOT(DriverObject->DeviceObject) = Pdo;
    return STATUS_SUCCESS;
}

extern "C" NTSTATUS NTAPI
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    return PcInitializeAdapterDriver(DriverObject, RegistryPath, AddDevice);
}

int __cdecl
_purecall()
{
    return 0;
}
