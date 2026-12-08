/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ACPI thermal zones active cooling and critical trip point shutdown
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 * REFERENCES:  ACPI 6.5, 11 Thermal Management
 */

#include "precomp.h"

#define NDEBUG
#include <debug.h>

/* Temperatures are in tenths of a Kelvin */
#define DK_ZERO_C           2732
#define DK(c)               (DK_ZERO_C + (c) * 10)
#define DK_TO_C(t)          (((t) - DK_ZERO_C) / 10)

#define THERMAL_MAX_ZONES   8
#define THERMAL_MAX_ACTIVE  10
#define THERMAL_MAX_DEVS    8
#define THERMAL_POLL_S      30
#define THERMAL_ACTIVE_S    5
#define THERMAL_RECHECK_S   5
#define THERMAL_HYST        30

typedef struct _THERMAL_DEV
{
    ACPI_HANDLE Handle;
    BOOLEAN On;
    BOOLEAN Known;
} THERMAL_DEV;

typedef struct _THERMAL_ZONE
{
    ACPI_HANDLE Handle;
    ULONG Critical;
    ULONG Hits;
    ULONG Active[THERMAL_MAX_ACTIVE];
    ULONG ActiveDevs[THERMAL_MAX_ACTIVE];   /* bit mask into Devs */
    ULONG ActiveCount;
    BOOLEAN ActiveOn[THERMAL_MAX_ACTIVE];
    THERMAL_DEV Devs[THERMAL_MAX_DEVS];
    ULONG DevCount;
    CHAR Name[8];
} THERMAL_ZONE, *PTHERMAL_ZONE;

static THERMAL_ZONE ThermalZones[THERMAL_MAX_ZONES];
static ULONG ThermalZoneCount;
static ULONG ThermalPollSeconds = THERMAL_POLL_S;
static KEVENT AcpiThermalEvent;
static volatile LONG ThermalTripsChanged;

NTSYSAPI NTSTATUS NTAPI NtShutdownSystem(ULONG Action);
#define THERMAL_SHUTDOWN_POWER_OFF 2

static
VOID
ThermalNotify(
    ACPI_HANDLE Device,
    UINT32 Value,
    void *Context)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Context);

    /* 0x80: temperature changed, 0x81: trip points changed */
    if (Value == 0x81)
        InterlockedExchange(&ThermalTripsChanged, 1);
    if (Value == 0x80 || Value == 0x81)
        KeSetEvent(&AcpiThermalEvent, IO_NO_INCREMENT, FALSE);
}

static
BOOLEAN
ThermalRead(
    _In_ ACPI_HANDLE Handle,
    _In_ ACPI_STRING Method,
    _Out_ PULONG Value)
{
    unsigned long long Data;

    if (ACPI_FAILURE(acpi_evaluate_integer(Handle, Method, NULL, &Data)))
        return FALSE;

    /* Below absolute zero or above 200 C is a broken reading */
    if (Data <= DK_ZERO_C || Data > DK(200))
        return FALSE;

    *Value = (ULONG)Data;
    return TRUE;
}

static
VOID
ThermalCall(
    _In_ ACPI_HANDLE Handle,
    _In_ ACPI_STRING Method,
    _In_ ULONG Arg,
    _In_ BOOLEAN HasArg)
{
    ACPI_OBJECT Param;
    ACPI_OBJECT_LIST Params = { 1, &Param };

    Param.Type = ACPI_TYPE_INTEGER;
    Param.Integer.Value = Arg;
    AcpiEvaluateObject(Handle, Method, HasArg ? &Params : NULL, NULL);
}

static
BOOLEAN
ThermalHas(
    _In_ ACPI_HANDLE Handle,
    _In_ ACPI_STRING Method)
{
    ACPI_HANDLE Child;

    return ACPI_SUCCESS(AcpiGetHandle(Handle, Method, &Child));
}

/* Power resources get _ON/_OFF, fans _FSL or _PSx with their _PR0 resources */
static
VOID
ThermalSetDevice(
    _In_ ACPI_HANDLE Handle,
    _In_ BOOLEAN On)
{
    ACPI_OBJECT_TYPE Type;
    ACPI_BUFFER Buffer = { ACPI_ALLOCATE_BUFFER, NULL };
    ACPI_OBJECT *Pkg;
    UINT32 i;

    if (ACPI_FAILURE(AcpiGetType(Handle, &Type)))
        return;

    if (Type == ACPI_TYPE_POWER)
    {
        ThermalCall(Handle, On ? "_ON" : "_OFF", 0, FALSE);
        return;
    }

    if (ThermalHas(Handle, "_FSL"))
    {
        ThermalCall(Handle, "_FSL", On ? 100 : 0, TRUE);
        return;
    }

    if (On && ACPI_SUCCESS(AcpiEvaluateObject(Handle, "_PR0", NULL, &Buffer)))
    {
        Pkg = Buffer.Pointer;
        if (Pkg->Type == ACPI_TYPE_PACKAGE)
        {
            for (i = 0; i < Pkg->Package.Count; i++)
            {
                if (Pkg->Package.Elements[i].Type == ACPI_TYPE_LOCAL_REFERENCE)
                    ThermalCall(Pkg->Package.Elements[i].Reference.Handle, "_ON", 0, FALSE);
            }
        }
        AcpiOsFree(Buffer.Pointer);
        Buffer.Pointer = NULL;
        Buffer.Length = ACPI_ALLOCATE_BUFFER;
    }

    if (ThermalHas(Handle, On ? "_PS0" : "_PS3"))
        ThermalCall(Handle, On ? "_PS0" : "_PS3", 0, FALSE);

    if (!On && ACPI_SUCCESS(AcpiEvaluateObject(Handle, "_PR0", NULL, &Buffer)))
    {
        Pkg = Buffer.Pointer;
        if (Pkg->Type == ACPI_TYPE_PACKAGE)
        {
            for (i = 0; i < Pkg->Package.Count; i++)
            {
                if (Pkg->Package.Elements[i].Type == ACPI_TYPE_LOCAL_REFERENCE)
                    ThermalCall(Pkg->Package.Elements[i].Reference.Handle, "_OFF", 0, FALSE);
            }
        }
        AcpiOsFree(Buffer.Pointer);
    }
}

static
ULONG
ThermalDevIndex(
    _Inout_ PTHERMAL_ZONE Zone,
    _In_ ACPI_HANDLE Handle)
{
    ULONG i;

    for (i = 0; i < Zone->DevCount; i++)
    {
        if (Zone->Devs[i].Handle == Handle)
            return i;
    }
    if (Zone->DevCount == THERMAL_MAX_DEVS)
        return MAXULONG;
    Zone->Devs[Zone->DevCount].Handle = Handle;
    return Zone->DevCount++;
}

static
VOID
ThermalReadTrips(
    _Inout_ PTHERMAL_ZONE Zone)
{
    CHAR Method[5];
    ULONG i;

    if (!ThermalRead(Zone->Handle, "_CRT", &Zone->Critical) ||
        Zone->Critical < DK(40) || Zone->Critical > DK(150))
    {
        /* A trip point below 40 C or above 150 C would rather be a firmware mistake */
        Zone->Critical = 0;
    }

    for (i = 0; i < Zone->ActiveCount; i++)
    {
        sprintf(Method, "_AC%lu", i);
        if (!ThermalRead(Zone->Handle, Method, &Zone->Active[i]))
            Zone->Active[i] = MAXULONG;
    }
}

static
VOID
ThermalReadActive(
    _Inout_ PTHERMAL_ZONE Zone)
{
    CHAR Method[5];
    ULONG i, j, Index;
    ACPI_BUFFER Buffer;
    ACPI_OBJECT *Pkg;

    for (i = 0; i < THERMAL_MAX_ACTIVE; i++)
    {
        sprintf(Method, "_AC%lu", i);
        if (!ThermalRead(Zone->Handle, Method, &Zone->Active[i]))
            break;

        sprintf(Method, "_AL%lu", i);
        Buffer.Length = ACPI_ALLOCATE_BUFFER;
        Buffer.Pointer = NULL;
        if (ACPI_SUCCESS(AcpiEvaluateObject(Zone->Handle, Method, NULL, &Buffer)))
        {
            Pkg = Buffer.Pointer;
            if (Pkg->Type == ACPI_TYPE_PACKAGE)
            {
                for (j = 0; j < Pkg->Package.Count; j++)
                {
                    if (Pkg->Package.Elements[j].Type != ACPI_TYPE_LOCAL_REFERENCE)
                        continue;
                    Index = ThermalDevIndex(Zone, Pkg->Package.Elements[j].Reference.Handle);
                    if (Index != MAXULONG)
                        Zone->ActiveDevs[i] |= 1UL << Index;
                }
            }
            AcpiOsFree(Buffer.Pointer);
        }
    }
    Zone->ActiveCount = i;
}

static
ACPI_STATUS
ThermalAddZone(
    ACPI_HANDLE Handle,
    UINT32 Level,
    void *Context,
    void **ReturnValue)
{
    PTHERMAL_ZONE Zone;
    ACPI_BUFFER Name = { sizeof(Zone->Name), NULL };
    unsigned long long Tzp;

    UNREFERENCED_PARAMETER(Level);
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(ReturnValue);

    if (ThermalZoneCount == THERMAL_MAX_ZONES)
        return AE_CTRL_TERMINATE;

    Zone = &ThermalZones[ThermalZoneCount];
    RtlZeroMemory(Zone, sizeof(*Zone));
    Zone->Handle = Handle;
    Name.Pointer = Zone->Name;
    AcpiGetName(Handle, ACPI_SINGLE_NAME, &Name);

    /* Prefer fans over throttling */
    if (ThermalHas(Handle, "_SCP"))
        ThermalCall(Handle, "_SCP", 0, TRUE);

    ThermalReadActive(Zone);
    ThermalReadTrips(Zone);

    /* Polling interval in tenths of seconds, 0 means the zone sends notifications */
    if (ACPI_SUCCESS(acpi_evaluate_integer(Handle, "_TZP", NULL, &Tzp)) && Tzp >= 50)
        ThermalPollSeconds = min(ThermalPollSeconds, max((ULONG)(Tzp / 10), 5));
    if (Zone->ActiveCount)
        ThermalPollSeconds = min(ThermalPollSeconds, THERMAL_ACTIVE_S);

    AcpiInstallNotifyHandler(Handle, ACPI_DEVICE_NOTIFY, ThermalNotify, NULL);
    ThermalZoneCount++;
    return AE_OK;
}

static
VOID
ThermalUpdateActive(
    _Inout_ PTHERMAL_ZONE Zone,
    _In_ ULONG Temperature)
{
    ULONG i, Wanted = 0;

    for (i = 0; i < Zone->ActiveCount; i++)
    {
        if (Zone->Active[i] == MAXULONG)
            continue;
        if (Temperature >= Zone->Active[i])
            Zone->ActiveOn[i] = TRUE;
        else if (Temperature + THERMAL_HYST < Zone->Active[i])
            Zone->ActiveOn[i] = FALSE;
        if (Zone->ActiveOn[i])
            Wanted |= Zone->ActiveDevs[i];
    }

    for (i = 0; i < Zone->DevCount; i++)
    {
        BOOLEAN On = (Wanted >> i) & 1;

        if (Zone->Devs[i].Known && Zone->Devs[i].On == On)
            continue;
        DPRINT1("Thermal zone %s at %lu C: cooling device %lu %s\n",
                Zone->Name, DK_TO_C(Temperature), i, On ? "on" : "off");
        ThermalSetDevice(Zone->Devs[i].Handle, On);
        Zone->Devs[i].On = On;
        Zone->Devs[i].Known = TRUE;
    }
}

static
VOID
NTAPI
ThermalThread(
    _In_ PVOID Context)
{
    LARGE_INTEGER Timeout;
    BOOLEAN Recheck, First = TRUE;
    ULONG i, j, Temperature;

    UNREFERENCED_PARAMETER(Context);

    for (;;)
    {
        Recheck = FALSE;

        if (InterlockedExchange(&ThermalTripsChanged, 0))
        {
            for (i = 0; i < ThermalZoneCount; i++)
                ThermalReadTrips(&ThermalZones[i]);
        }

        for (i = 0; i < ThermalZoneCount; i++)
        {
            PTHERMAL_ZONE Zone = &ThermalZones[i];

            if (!ThermalRead(Zone->Handle, "_TMP", &Temperature))
                continue;

            if (First)
            {
                DPRINT1("Thermal zone %s: %lu C, critical %lu C, %lu active trips, %lu devices\n",
                        Zone->Name, DK_TO_C(Temperature),
                        Zone->Critical ? DK_TO_C(Zone->Critical) : 0,
                        Zone->ActiveCount, Zone->DevCount);
                for (j = 0; j < Zone->ActiveCount; j++)
                {
                    if (Zone->Active[j] != MAXULONG)
                        DPRINT1("  _AC%lu %lu C devices %lx\n", j, DK_TO_C(Zone->Active[j]), Zone->ActiveDevs[j]);
                }
            }

            ThermalUpdateActive(Zone, Temperature);

            if (!Zone->Critical || Temperature < Zone->Critical)
            {
                Zone->Hits = 0;
                continue;
            }

            /* Two readings in a row, one can be a glitch of the sensor */
            if (++Zone->Hits < 2)
            {
                DPRINT1("Thermal zone %s at %lu C reached its critical point, checking again\n",
                        Zone->Name, DK_TO_C(Temperature));
                Recheck = TRUE;
                continue;
            }

            DPRINT1("Thermal zone %s at %lu C, critical %lu C: shutting down\n", Zone->Name,
                    DK_TO_C(Temperature), DK_TO_C(Zone->Critical));
            NtShutdownSystem(THERMAL_SHUTDOWN_POWER_OFF);
        }

        First = FALSE;
        Timeout.QuadPart = -10000000LL * (Recheck ? THERMAL_RECHECK_S : ThermalPollSeconds);
        KeWaitForSingleObject(&AcpiThermalEvent, Executive, KernelMode, FALSE, &Timeout);
    }
}

VOID
AcpiThermalInitialize(VOID)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE Thread;

    KeInitializeEvent(&AcpiThermalEvent, SynchronizationEvent, FALSE);

    AcpiWalkNamespace(ACPI_TYPE_THERMAL, ACPI_ROOT_OBJECT, ACPI_UINT32_MAX,
                      ThermalAddZone, NULL, NULL, NULL);
    DPRINT1("Thermal: %lu zones, poll %lu s\n", ThermalZoneCount, ThermalPollSeconds);
    if (!ThermalZoneCount)
        return;

    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, &ObjectAttributes,
                                        NULL, NULL, ThermalThread, NULL)))
    {
        ZwClose(Thread);
    }
}
