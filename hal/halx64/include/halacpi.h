/*
 * PROJECT:     NocturnalOS HAL
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ACPI HAL definitions
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/* ACPI table manager (acpi/acpitbl.c): LoaderBlock in phase 0, NULL afterwards */

NTSTATUS
NTAPI
HalpAcpiTableCacheInit(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock);

/* Without locking, for callers that already hold HalpAcpiTableCacheLock or run in phase 0 */
PVOID
NTAPI
HalpAcpiGetTable(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ ULONG Signature);

/* The Nth table with a signature, for those that can appear several times (SSDT) */
PVOID
NTAPI
HalpAcpiGetTableInstance(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ ULONG Signature,
    _In_ ULONG Instance);

ULONG
NTAPI
HalpAcpiGetTableCount(
    _In_ ULONG Signature);

VOID
NTAPI
HalpAcpiDumpTables(VOID);

PVOID
NTAPI
HalAcpiGetTable(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ ULONG Signature);

/* ACPI HAL setup (acpi/halacpi.c) */

CODE_SEG("INIT")
NTSTATUS
NTAPI
HalpSetupAcpiPhase0(
    IN PLOADER_PARAMETER_BLOCK LoaderBlock
);

/* Local APIC NMI wiring from the MADT (acpi/madt.c) */
BOOLEAN
HalpMadtGetLocalNmi(
    _In_ ULONG ProcessorIndex,
    _Out_ PUCHAR Lint,
    _Out_ PUSHORT IntiFlags);

/* EOF */
