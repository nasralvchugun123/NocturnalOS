/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Driver verifier interfaces
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* VERIFIER ******************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeDriverVerifier(VOID)
{
    RtlZeroMemory(&MmVerifierData, sizeof(MmVerifierData));
}

BOOLEAN
NTAPI
MiIsDriverVerified(
    _In_ PLDR_DATA_TABLE_ENTRY LdrEntry)
{
    UNREFERENCED_PARAMETER(LdrEntry);
    return FALSE;
}

NTSTATUS
NTAPI
MmIsVerifierEnabled(
    _Out_ PULONG VerifierFlags)
{
    *VerifierFlags = 0;
    return STATUS_NOT_SUPPORTED;
}

LOGICAL
NTAPI
MmIsDriverVerifying(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
    return FALSE;
}

NTSTATUS
NTAPI
MmAddVerifierThunks(
    _In_ PVOID ThunkBuffer,
    _In_ ULONG ThunkBufferSize)
{
    UNREFERENCED_PARAMETER(ThunkBuffer);
    UNREFERENCED_PARAMETER(ThunkBufferSize);
    return STATUS_NOT_SUPPORTED;
}

/* EOF */
