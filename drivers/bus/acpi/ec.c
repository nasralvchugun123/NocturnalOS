/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ACPI embedded controller. space handler and query events
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 * REFERENCES:  ACPI 6.5, 12 ACPI Embedded Controller Interface Specification
 */

#include "precomp.h"

#define NDEBUG
#include <debug.h>

#define EC_STATUS_OBF       0x01
#define EC_STATUS_IBF       0x02
#define EC_STATUS_SCI_EVT   0x20

#define EC_CMD_READ         0x80
#define EC_CMD_WRITE        0x81
#define EC_CMD_QUERY        0x84

/* Per wait: a busy controller can take long, a missing one should not hold us */
#define EC_TIMEOUT_US       500000
#define EC_DEAD_TIMEOUT_US  1000
#define EC_STALL_US         2000
#define EC_DEAD_AFTER       4
#define EC_MAX_QUERIES      32

typedef struct _ACPI_EC
{
    ACPI_HANDLE Handle;
    PUCHAR DataPort;
    PUCHAR CommandPort;
    UINT32 Gpe;
    BOOLEAN HasGpe;
    BOOLEAN GlobalLock;
    BOOLEAN Installed;
    ULONG Timeouts;
    FAST_MUTEX Lock;
    volatile LONG QueryQueued;
} ACPI_EC, *PACPI_EC;

static ACPI_EC AcpiEc;

static
BOOLEAN
EcWait(
    _In_ PACPI_EC Ec,
    _In_ UCHAR Mask,
    _In_ UCHAR Value)
{
    LARGE_INTEGER Start, Now, Frequency, Zero;
    LONGLONG Limit;
    ULONG Waited;

    /* Most answers come within microseconds */
    for (Waited = 0; Waited < EC_STALL_US; Waited += 5)
    {
        if ((READ_PORT_UCHAR(Ec->CommandPort) & Mask) == Value)
            return TRUE;
        KeStallExecutionProcessor(5);
    }

    Start = KeQueryPerformanceCounter(&Frequency);
    Limit = Frequency.QuadPart * ((Ec->Timeouts >= EC_DEAD_AFTER) ? EC_DEAD_TIMEOUT_US : EC_TIMEOUT_US) / 1000000;
    Zero.QuadPart = 0;

    for (;;)
    {
        if ((READ_PORT_UCHAR(Ec->CommandPort) & Mask) == Value)
            return TRUE;

        Now = KeQueryPerformanceCounter(NULL);
        if (Now.QuadPart - Start.QuadPart >= Limit)
            return FALSE;

        /* Let other threads run while the controller is slow */
        if (KeGetCurrentIrql() <= APC_LEVEL)
            KeDelayExecutionThread(KernelMode, FALSE, &Zero);
        else
            KeStallExecutionProcessor(10);
    }
}

static
ACPI_STATUS
EcTimeout(
    _In_ PACPI_EC Ec,
    _In_ PCSTR What)
{
    if (++Ec->Timeouts <= EC_DEAD_AFTER)
    {
        DPRINT1("EC: no answer to %s%s\n", What,
                (Ec->Timeouts == EC_DEAD_AFTER) ? ", assuming the controller is gone" : "");
    }

    return AE_TIME;
}

/* One byte transaction. The caller holds the lock */
static
ACPI_STATUS
EcTransaction(
    _In_ PACPI_EC Ec,
    _In_ UCHAR Command,
    _In_ UCHAR Address,
    _Inout_ PUCHAR Value)
{
    ACPI_STATUS Status = AE_OK;
    UINT32 GlobalLockHandle = 0;
    ULONG Drain;

    if (Ec->GlobalLock && ACPI_FAILURE(AcpiAcquireGlobalLock(ACPI_UINT16_MAX, &GlobalLockHandle)))
        return AE_NOT_ACQUIRED;

    /* A stale byte would be taken for our answer */
    for (Drain = 0; Drain < 4 && (READ_PORT_UCHAR(Ec->CommandPort) & EC_STATUS_OBF); Drain++)
        (VOID)READ_PORT_UCHAR(Ec->DataPort);

    if (!EcWait(Ec, EC_STATUS_IBF, 0))
    {
        Status = EcTimeout(Ec, "a command");
        goto Done;
    }
    WRITE_PORT_UCHAR(Ec->CommandPort, Command);

    if (Command != EC_CMD_QUERY)
    {
        if (!EcWait(Ec, EC_STATUS_IBF, 0))
        {
            Status = EcTimeout(Ec, "an address");
            goto Done;
        }
        WRITE_PORT_UCHAR(Ec->DataPort, Address);
    }

    if (Command == EC_CMD_WRITE)
    {
        if (!EcWait(Ec, EC_STATUS_IBF, 0))
        {
            Status = EcTimeout(Ec, "a write");
            goto Done;
        }
        WRITE_PORT_UCHAR(Ec->DataPort, *Value);

        if (!EcWait(Ec, EC_STATUS_IBF, 0))
        {
            Status = EcTimeout(Ec, "written data");
            goto Done;
        }
    }
    else
    {
        if (!EcWait(Ec, EC_STATUS_OBF, EC_STATUS_OBF))
        {
            Status = EcTimeout(Ec, "a read");
            goto Done;
        }
        *Value = READ_PORT_UCHAR(Ec->DataPort);
    }

    Ec->Timeouts = 0;

Done:
    if (Ec->GlobalLock)
        AcpiReleaseGlobalLock(GlobalLockHandle);

    return Status;
}

static
VOID
EcLock(
    _In_ PACPI_EC Ec)
{
    /* AML runs at PASSIVE_LEVEL, anything higher is left unserialized */
    if (KeGetCurrentIrql() <= APC_LEVEL)
        ExAcquireFastMutex(&Ec->Lock);
}

static
VOID
EcUnlock(
    _In_ PACPI_EC Ec)
{
    if (KeGetCurrentIrql() <= APC_LEVEL)
        ExReleaseFastMutex(&Ec->Lock);
}

static
ACPI_STATUS
AcpiEcSpaceHandler(
    UINT32 Function,
    ACPI_PHYSICAL_ADDRESS Address,
    UINT32 BitWidth,
    UINT64 *Value,
    void *HandlerContext,
    void *RegionContext)
{
    PACPI_EC Ec = HandlerContext;
    ACPI_STATUS Status = AE_OK;
    PUCHAR Bytes = (PUCHAR)Value;
    ULONG Count, i;
    BOOLEAN Write;

    UNREFERENCED_PARAMETER(RegionContext);

    if ((BitWidth % 8) || BitWidth == 0 || BitWidth > 64)
        return AE_BAD_PARAMETER;

    Count = BitWidth / 8;
    if (Address + Count > 0x100)
        return AE_BAD_PARAMETER;

    Write = ((Function & ACPI_IO_MASK) == ACPI_WRITE);
    if (!Write)
        *Value = 0;

    EcLock(Ec);
    for (i = 0; i < Count && ACPI_SUCCESS(Status); i++)
    {
        Status = EcTransaction(Ec, Write ? EC_CMD_WRITE : EC_CMD_READ,
                               (UCHAR)(Address + i), &Bytes[i]);
    }
    EcUnlock(Ec);

    return Status;
}

/* Runs the _Qxx methods for the events the controller has queued */
static
VOID
EcQueryWorker(
    _In_ PVOID Context)
{
    PACPI_EC Ec = Context;
    ACPI_STATUS Status;
    CHAR Method[5];
    UCHAR Query;
    ULONG Round;

    for (Round = 0; Round < EC_MAX_QUERIES; Round++)
    {
        EcLock(Ec);
        if (!(READ_PORT_UCHAR(Ec->CommandPort) & EC_STATUS_SCI_EVT))
        {
            EcUnlock(Ec);
            break;
        }
        Query = 0;
        Status = EcTransaction(Ec, EC_CMD_QUERY, 0, &Query);
        EcUnlock(Ec);

        if (ACPI_FAILURE(Status) || Query == 0)
            break;

        sprintf(Method, "_Q%02X", Query);
        Status = AcpiEvaluateObject(Ec->Handle, Method, NULL, NULL);
        if (ACPI_FAILURE(Status) && Status != AE_NOT_FOUND)
            DPRINT1("EC: %s failed (0x%x)\n", Method, Status);
    }

    InterlockedExchange(&Ec->QueryQueued, 0);
}

/* At DIRQL from the SCI */
static
UINT32
AcpiEcGpeHandler(
    ACPI_HANDLE GpeDevice,
    UINT32 GpeNumber,
    void *Context)
{
    PACPI_EC Ec = Context;

    UNREFERENCED_PARAMETER(GpeDevice);
    UNREFERENCED_PARAMETER(GpeNumber);

    if ((READ_PORT_UCHAR(Ec->CommandPort) & EC_STATUS_SCI_EVT) &&
        InterlockedExchange(&Ec->QueryQueued, 1) == 0)
    {
        if (ACPI_FAILURE(AcpiOsExecute(OSL_GPE_HANDLER, EcQueryWorker, Ec)))
            InterlockedExchange(&Ec->QueryQueued, 0);
    }

    return ACPI_REENABLE_GPE;
}

static
ACPI_STATUS
EcParseResource(
    ACPI_RESOURCE *Resource,
    void *Context)
{
    PACPI_EC Ec = Context;
    ULONG Port;

    if (Resource->Type == ACPI_RESOURCE_TYPE_IO)
        Port = Resource->Data.Io.Minimum;
    else if (Resource->Type == ACPI_RESOURCE_TYPE_FIXED_IO)
        Port = Resource->Data.FixedIo.Address;
    else
        return AE_OK;

    /* Data port first, then command/status */
    if (!Ec->DataPort)
        Ec->DataPort = (PUCHAR)(ULONG_PTR)Port;
    else if (!Ec->CommandPort)
        Ec->CommandPort = (PUCHAR)(ULONG_PTR)Port;

    return AE_OK;
}

static
ACPI_STATUS
EcFindDevice(
    ACPI_HANDLE Handle,
    UINT32 Level,
    void *Context,
    void **ReturnValue)
{
    PACPI_EC Ec = Context;

    UNREFERENCED_PARAMETER(Level);
    UNREFERENCED_PARAMETER(ReturnValue);

    Ec->Handle = Handle;
    Ec->DataPort = Ec->CommandPort = NULL;
    AcpiWalkResources(Handle, METHOD_NAME__CRS, EcParseResource, Ec);

    /* The first usable one, systems with two are very rare */
    return (Ec->DataPort && Ec->CommandPort) ? AE_CTRL_TERMINATE : AE_OK;
}

static
VOID
EcInstall(
    _In_ PACPI_EC Ec,
    _In_ ACPI_HANDLE Scope)
{
    ACPI_STATUS Status;

    Status = AcpiInstallAddressSpaceHandler(Scope, ACPI_ADR_SPACE_EC, AcpiEcSpaceHandler, NULL, Ec);
    if (ACPI_FAILURE(Status))
    {
        DPRINT1("EC: cannot install the space handler (0x%x)\n", Status);
        return;
    }
    Ec->Installed = TRUE;

    if (Ec->HasGpe)
    {
        Status = AcpiInstallGpeHandler(NULL, Ec->Gpe, ACPI_GPE_EDGE_TRIGGERED, AcpiEcGpeHandler, Ec);
        if (ACPI_SUCCESS(Status))
            Status = AcpiEnableGpe(NULL, Ec->Gpe);
        if (ACPI_FAILURE(Status))
        {
            DPRINT1("EC: GPE 0x%x not usable (0x%x), no events\n", Ec->Gpe, Status);
            Ec->HasGpe = FALSE;
        }
    }

    DPRINT1("EC: data 0x%x command 0x%x gpe %s%x%s\n",
            (ULONG)(ULONG_PTR)Ec->DataPort, (ULONG)(ULONG_PTR)Ec->CommandPort,
            Ec->HasGpe ? "0x" : "none ", Ec->HasGpe ? Ec->Gpe : 0,
            Ec->GlobalLock ? ", global lock" : "");

    /* Events may already be waiting */
    if (Ec->HasGpe && (READ_PORT_UCHAR(Ec->CommandPort) & EC_STATUS_SCI_EVT) &&
        InterlockedExchange(&Ec->QueryQueued, 1) == 0)
    {
        AcpiOsExecute(OSL_GPE_HANDLER, EcQueryWorker, Ec);
    }
}

/*
 * Early is before the namespace objects are initialized: only the ECDT can name
 * the controller then, and AML that runs in _INI may already need it.
 * Later the namespace device is looked up, unless the ECDT one is in place.
 */
VOID
AcpiEcInitialize(
    _In_ BOOLEAN Early)
{
    PACPI_EC Ec = &AcpiEc;
    ACPI_TABLE_ECDT *Ecdt;
    ACPI_HANDLE Handle;
    UINT64 Value;

    if (Ec->Installed)
        return;

    ExInitializeFastMutex(&Ec->Lock);

    if (Early)
    {
        if (ACPI_FAILURE(AcpiGetTable(ACPI_SIG_ECDT, 1, (ACPI_TABLE_HEADER **)&Ecdt)) ||
            Ecdt->Control.SpaceId != ACPI_ADR_SPACE_SYSTEM_IO ||
            Ecdt->Data.SpaceId != ACPI_ADR_SPACE_SYSTEM_IO ||
            !Ecdt->Control.Address || !Ecdt->Data.Address)
        {
            return;
        }

        Ec->CommandPort = (PUCHAR)(ULONG_PTR)Ecdt->Control.Address;
        Ec->DataPort = (PUCHAR)(ULONG_PTR)Ecdt->Data.Address;
        Ec->Gpe = Ecdt->Gpe;
        Ec->HasGpe = TRUE;

        /* Events need the device for their _Qxx methods */
        if (ACPI_FAILURE(AcpiGetHandle(NULL, (ACPI_STRING)Ecdt->Id, &Handle)))
        {
            Handle = ACPI_ROOT_OBJECT;
            Ec->HasGpe = FALSE;
        }
        Ec->Handle = Handle;

        EcInstall(Ec, ACPI_ROOT_OBJECT);
        return;
    }

    Ec->Handle = NULL;
    AcpiGetDevices("PNP0C09", EcFindDevice, Ec, NULL);
    if (!Ec->Handle || !Ec->DataPort || !Ec->CommandPort)
        return;

    if (ACPI_SUCCESS(acpi_evaluate_integer(Ec->Handle, "_GPE", NULL, &Value)))
    {
        Ec->Gpe = (UINT32)Value;
        Ec->HasGpe = TRUE;
    }

    if (ACPI_SUCCESS(acpi_evaluate_integer(Ec->Handle, "_GLK", NULL, &Value)))
        Ec->GlobalLock = (Value != 0);

    EcInstall(Ec, Ec->Handle);
}
