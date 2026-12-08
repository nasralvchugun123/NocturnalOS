/*
 * PROJECT:     NocturnalOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Event Tracing for Windows, the kernel provider API
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntoskrnl.h>

#define NDEBUG
#include <debug.h>

/*
 * There is no tracing session to write to yet: providers register and get a
 * handle, are never enabled, and every event is dropped. REGHANDLE is a
 * ULONGLONG, the descriptors are not looked at.
 */

static LONG64 EtwpNextRegHandle;

NTSTATUS
NTAPI
EtwRegister(
    _In_ LPCGUID ProviderId,
    _In_opt_ PVOID EnableCallback,
    _In_opt_ PVOID CallbackContext,
    _Out_ PULONGLONG RegHandle)
{
    UNREFERENCED_PARAMETER(EnableCallback);
    UNREFERENCED_PARAMETER(CallbackContext);

    if (!ProviderId || !RegHandle)
        return STATUS_INVALID_PARAMETER;

    *RegHandle = (ULONGLONG)InterlockedIncrement64(&EtwpNextRegHandle);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
EtwUnregister(
    _In_ ULONGLONG RegHandle)
{
    UNREFERENCED_PARAMETER(RegHandle);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
EtwSetInformation(
    _In_ ULONGLONG RegHandle,
    _In_ ULONG InformationClass,
    _In_reads_bytes_opt_(InformationLength) PVOID EventInformation,
    _In_ ULONG InformationLength)
{
    UNREFERENCED_PARAMETER(RegHandle);
    UNREFERENCED_PARAMETER(InformationClass);
    UNREFERENCED_PARAMETER(EventInformation);
    UNREFERENCED_PARAMETER(InformationLength);
    return STATUS_SUCCESS;
}

BOOLEAN
NTAPI
EtwEventEnabled(
    _In_ ULONGLONG RegHandle,
    _In_ PVOID EventDescriptor)
{
    UNREFERENCED_PARAMETER(RegHandle);
    UNREFERENCED_PARAMETER(EventDescriptor);
    return FALSE;
}

BOOLEAN
NTAPI
EtwProviderEnabled(
    _In_ ULONGLONG RegHandle,
    _In_ UCHAR Level,
    _In_ ULONGLONG Keyword)
{
    UNREFERENCED_PARAMETER(RegHandle);
    UNREFERENCED_PARAMETER(Level);
    UNREFERENCED_PARAMETER(Keyword);
    return FALSE;
}

NTSTATUS
NTAPI
EtwWrite(
    _In_ ULONGLONG RegHandle,
    _In_ PVOID EventDescriptor,
    _In_opt_ LPCGUID ActivityId,
    _In_ ULONG UserDataCount,
    _In_reads_opt_(UserDataCount) PVOID UserData)
{
    UNREFERENCED_PARAMETER(RegHandle);
    UNREFERENCED_PARAMETER(EventDescriptor);
    UNREFERENCED_PARAMETER(ActivityId);
    UNREFERENCED_PARAMETER(UserDataCount);
    UNREFERENCED_PARAMETER(UserData);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
EtwWriteTransfer(
    _In_ ULONGLONG RegHandle,
    _In_ PVOID EventDescriptor,
    _In_opt_ LPCGUID ActivityId,
    _In_opt_ LPCGUID RelatedActivityId,
    _In_ ULONG UserDataCount,
    _In_reads_opt_(UserDataCount) PVOID UserData)
{
    UNREFERENCED_PARAMETER(RegHandle);
    UNREFERENCED_PARAMETER(EventDescriptor);
    UNREFERENCED_PARAMETER(ActivityId);
    UNREFERENCED_PARAMETER(RelatedActivityId);
    UNREFERENCED_PARAMETER(UserDataCount);
    UNREFERENCED_PARAMETER(UserData);
    return STATUS_SUCCESS;
}
