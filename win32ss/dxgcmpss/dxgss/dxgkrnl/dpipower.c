/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Display port interface: adapter power management
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "dpi.h"

#define NDEBUG
#include <debug.h>

/*
 * The port is the power policy owner of the adapter. A system power IRP goes
 * down the stack first; once the bus has taken it, the port requests the
 * device power IRP the capabilities of the bus map the system state to, and
 * completes the system IRP after that one. The miniport hears of a device
 * state through DxgkDdiSetPowerState: before the bus when power goes away,
 * after the bus when it comes back.
 */

VOID
DpiPowerInitialize(
    _In_ PDPI_ADAPTER Adapter)
{
    ULONG i;

    /* PnP hands a device over in D0 */
    Adapter->DevicePowerState = PowerDeviceD0;
    Adapter->SystemPowerState = PowerSystemWorking;
    Adapter->PowerAction = PowerActionNone;

    Adapter->DeviceStateMap[PowerSystemUnspecified] = PowerDeviceUnspecified;
    Adapter->DeviceStateMap[PowerSystemWorking] = PowerDeviceD0;
    for (i = PowerSystemSleeping1; i < PowerSystemMaximum; i++)
        Adapter->DeviceStateMap[i] = PowerDeviceD3;
}

/* What IRP_MN_QUERY_CAPABILITIES brought up from the bus */
VOID
DpiPowerCaptureCapabilities(
    _In_ PDPI_ADAPTER Adapter,
    _In_ PDEVICE_CAPABILITIES Capabilities)
{
    ULONG i;

    for (i = PowerSystemSleeping1; i < PowerSystemMaximum; i++)
    {
        if (Capabilities->DeviceState[i] != PowerDeviceUnspecified)
            Adapter->DeviceStateMap[i] = Capabilities->DeviceState[i];
    }
}

VOID
DpiPowerAdapterStarted(
    _In_ PDPI_ADAPTER Adapter)
{
    POWER_STATE State;

    Adapter->DevicePowerState = PowerDeviceD0;
    State.DeviceState = PowerDeviceD0;
    PoSetPowerState(Adapter->Fdo, DevicePowerState, State);
}

/* The adapter itself; its children have no device objects of their own yet */
static
NTSTATUS
DpiSetMiniportPower(
    _In_ PDPI_ADAPTER Adapter,
    _In_ DEVICE_POWER_STATE NewState,
    _In_ POWER_ACTION Action)
{
    PDXGKDDI_SET_POWER_STATE SetPowerState = Adapter->Driver->Ddi.DxgkDdiSetPowerState;
    NTSTATUS Status;

    if (Adapter->State != DpiAdapterStarted || !SetPowerState)
        return STATUS_SUCCESS;

    Status = SetPowerState(Adapter->MiniportContext, DISPLAY_ADAPTER_HW_ID, NewState, Action);
    DPRINT1("DXGK: adapter %p to D%d, action %d: 0x%lx\n",
            Adapter, NewState - PowerDeviceD0, Action, Status);
    return Status;
}

static
VOID
DpiCommitDevicePower(
    _In_ PDPI_ADAPTER Adapter,
    _In_ DEVICE_POWER_STATE NewState)
{
    POWER_STATE State;

    Adapter->DevicePowerState = NewState;
    State.DeviceState = NewState;
    PoSetPowerState(Adapter->Fdo, DevicePowerState, State);
}

/* DEVICE POWER ***************************************************************/

static
NTSTATUS
DpiSetDevicePower(
    _In_ PDPI_ADAPTER Adapter,
    _Inout_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IoStack)
{
    DEVICE_POWER_STATE NewState = IoStack->Parameters.Power.State.DeviceState;
    POWER_ACTION Action = IoStack->Parameters.Power.ShutdownType;
    NTSTATUS Status;

    /* A device IRP the port requested carries no action: it is the system one's */
    if (Action == PowerActionNone)
        Action = Adapter->PowerAction;

    if (NewState < Adapter->DevicePowerState)
    {
        /* Power comes back: the bus restores the device before the miniport runs */
        Status = DpiForwardIrpSynchronous(Adapter->LowerDevice, Irp);
        if (NT_SUCCESS(Status))
        {
            DpiCommitDevicePower(Adapter, NewState);
            Status = DpiSetMiniportPower(Adapter, NewState, Action);
            if (!NT_SUCCESS(Status))
                DPRINT1("DXGK: adapter %p did not come back to D%d\n", Adapter, NewState - PowerDeviceD0);
        }

        PoStartNextPowerIrp(Irp);
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        IoReleaseRemoveLock(&Adapter->RemoveLock, Irp);
        return Status;
    }

    if (NewState > Adapter->DevicePowerState)
    {
        /* Power goes away: the miniport saves its state while it still can */
        Status = DpiSetMiniportPower(Adapter, NewState, Action);
        if (!NT_SUCCESS(Status))
            DPRINT1("DXGK: adapter %p refused D%d\n", Adapter, NewState - PowerDeviceD0);
        DpiCommitDevicePower(Adapter, NewState);
    }

    Irp->IoStatus.Status = STATUS_SUCCESS;
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    Status = PoCallDriver(Adapter->LowerDevice, Irp);
    IoReleaseRemoveLock(&Adapter->RemoveLock, Irp);
    return Status;
}

/* SYSTEM POWER ***************************************************************/

static
VOID
NTAPI
DpiDevicePowerDone(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ UCHAR MinorFunction,
    _In_ POWER_STATE PowerState,
    _In_opt_ PVOID Context,
    _In_ PIO_STATUS_BLOCK IoStatus)
{
    PIRP SystemIrp = Context;
    PDPI_ADAPTER Adapter = IoGetCurrentIrpStackLocation(SystemIrp)->DeviceObject->DeviceExtension;

    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(MinorFunction);

    /* A system transition is not failed for the display */
    if (!NT_SUCCESS(IoStatus->Status))
    {
        DPRINT1("DXGK: adapter %p: D%d for S%d failed, status 0x%lx\n",
                Adapter, PowerState.DeviceState - PowerDeviceD0,
                Adapter->SystemPowerState - PowerSystemWorking, IoStatus->Status);
    }

    PoStartNextPowerIrp(SystemIrp);
    IoCompleteRequest(SystemIrp, IO_NO_INCREMENT);
    IoReleaseRemoveLock(&Adapter->RemoveLock, SystemIrp);
}

static
NTSTATUS
NTAPI
DpiSystemPowerTaken(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PVOID Context)
{
    PDPI_ADAPTER Adapter = Context;
    SYSTEM_POWER_STATE SystemState;
    POWER_STATE DeviceState;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(DeviceObject);

    SystemState = IoGetCurrentIrpStackLocation(Irp)->Parameters.Power.State.SystemState;
    if (NT_SUCCESS(Irp->IoStatus.Status) && SystemState < PowerSystemMaximum)
    {
        DeviceState.DeviceState = Adapter->DeviceStateMap[SystemState];
        if (DeviceState.DeviceState != PowerDeviceUnspecified &&
            DeviceState.DeviceState != Adapter->DevicePowerState)
        {
            Status = PoRequestPowerIrp(Adapter->Pdo, IRP_MN_SET_POWER, DeviceState,
                                       DpiDevicePowerDone, Irp, NULL);
            if (NT_SUCCESS(Status))
                return STATUS_MORE_PROCESSING_REQUIRED;

            DPRINT1("DXGK: no device power IRP for S%d, status 0x%lx\n",
                    SystemState - PowerSystemWorking, Status);
        }
    }

    PoStartNextPowerIrp(Irp);
    IoReleaseRemoveLock(&Adapter->RemoveLock, Irp);
    return STATUS_CONTINUE_COMPLETION;
}

static
NTSTATUS
DpiSetSystemPower(
    _In_ PDPI_ADAPTER Adapter,
    _Inout_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IoStack)
{
    Adapter->SystemPowerState = IoStack->Parameters.Power.State.SystemState;
    Adapter->PowerAction = IoStack->Parameters.Power.ShutdownType;

    IoMarkIrpPending(Irp);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, DpiSystemPowerTaken, Adapter, TRUE, TRUE, TRUE);
    PoCallDriver(Adapter->LowerDevice, Irp);
    return STATUS_PENDING;
}

/* DISPATCH *******************************************************************/

NTSTATUS
NTAPI
DpiDispatchPower(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PDPI_ADAPTER Adapter = DeviceObject->DeviceExtension;
    NTSTATUS Status;

    if (!Adapter || Adapter->Signature != DPI_ADAPTER_SIGNATURE || Adapter->Fdo != DeviceObject)
    {
        PoStartNextPowerIrp(Irp);
        Status = Irp->IoStatus.Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    Status = IoAcquireRemoveLock(&Adapter->RemoveLock, Irp);
    if (!NT_SUCCESS(Status))
    {
        PoStartNextPowerIrp(Irp);
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    switch (IoStack->MinorFunction)
    {
        case IRP_MN_SET_POWER:
            if (IoStack->Parameters.Power.Type == SystemPowerState)
                return DpiSetSystemPower(Adapter, Irp, IoStack);
            if (IoStack->Parameters.Power.Type == DevicePowerState)
                return DpiSetDevicePower(Adapter, Irp, IoStack);
            break;

        case IRP_MN_QUERY_POWER:
            /* A display never holds the system awake */
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        default:
            break;
    }

    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    Status = PoCallDriver(Adapter->LowerDevice, Irp);
    IoReleaseRemoveLock(&Adapter->RemoveLock, Irp);
    return Status;
}
