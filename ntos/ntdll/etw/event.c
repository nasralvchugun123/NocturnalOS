/*
 * PROJECT:     NocturnalOS
 * LICENSE:     LGPL-2.1-or-later
 * PURPOSE:     Manifest-based ETW provider registration (EtwEvent*), Vista+
 *
 * Providers are registered for real (their GUID, enable callback and context
 * are kept), but there is no trace session infrastructure yet, so a provider
 * is never enabled: EventEnabled/EventProviderEnabled report FALSE and writes
 * succeed without logging. That is exactly what Windows does for a provider no
 * session listens to, which is the common case for applications.
 */

#include <ntdll.h>

#define NDEBUG
#include <debug.h>

typedef VOID (NTAPI *PETW_ENABLE_CALLBACK)(LPCGUID SourceId, ULONG IsEnabled, UCHAR Level,
                                           ULONGLONG MatchAnyKeyword, ULONGLONG MatchAllKeyword,
                                           PVOID FilterData, PVOID CallbackContext);

#define ETWP_REGISTRATION_TAG 'tewE'

typedef struct _ETWP_REGISTRATION
{
    ULONG Tag;
    GUID ProviderId;
    PETW_ENABLE_CALLBACK EnableCallback;
    PVOID CallbackContext;
} ETWP_REGISTRATION, *PETWP_REGISTRATION;

#ifndef ERROR_SUCCESS
#define ERROR_SUCCESS 0
#endif
#ifndef ERROR_INVALID_PARAMETER
#define ERROR_INVALID_PARAMETER 87
#endif
#ifndef ERROR_INVALID_HANDLE
#define ERROR_INVALID_HANDLE 6
#endif
#ifndef ERROR_NOT_ENOUGH_MEMORY
#define ERROR_NOT_ENOUGH_MEMORY 8
#endif

static
PETWP_REGISTRATION
EtwpReferenceRegistration(ULONGLONG RegHandle)
{
    PETWP_REGISTRATION Registration = (PETWP_REGISTRATION)(ULONG_PTR)RegHandle;

    if (!Registration)
        return NULL;

    _SEH2_TRY
    {
        if (Registration->Tag != ETWP_REGISTRATION_TAG)
            Registration = NULL;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Registration = NULL;
    }
    _SEH2_END;

    return Registration;
}

ULONG
NTAPI
EtwEventRegister(
    _In_ LPCGUID ProviderId,
    _In_opt_ PETW_ENABLE_CALLBACK EnableCallback,
    _In_opt_ PVOID CallbackContext,
    _Out_ PULONGLONG RegHandle)
{
    PETWP_REGISTRATION Registration;

    if (!ProviderId || !RegHandle)
        return ERROR_INVALID_PARAMETER;

    Registration = RtlAllocateHeap(RtlGetProcessHeap(), 0, sizeof(*Registration));
    if (!Registration)
    {
        *RegHandle = 0;
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    Registration->Tag = ETWP_REGISTRATION_TAG;
    Registration->ProviderId = *ProviderId;
    Registration->EnableCallback = EnableCallback;
    Registration->CallbackContext = CallbackContext;

    *RegHandle = (ULONGLONG)(ULONG_PTR)Registration;
    return ERROR_SUCCESS;
}

ULONG
NTAPI
EtwEventUnregister(
    _In_ ULONGLONG RegHandle)
{
    PETWP_REGISTRATION Registration = EtwpReferenceRegistration(RegHandle);

    if (!Registration)
        return ERROR_INVALID_HANDLE;

    Registration->Tag = 0;
    RtlFreeHeap(RtlGetProcessHeap(), 0, Registration);
    return ERROR_SUCCESS;
}

BOOLEAN
NTAPI
EtwEventEnabled(
    _In_ ULONGLONG RegHandle,
    _In_ const VOID *EventDescriptor)
{
    UNREFERENCED_PARAMETER(RegHandle);
    UNREFERENCED_PARAMETER(EventDescriptor);
    return FALSE;
}

BOOLEAN
NTAPI
EtwEventProviderEnabled(
    _In_ ULONGLONG RegHandle,
    _In_ UCHAR Level,
    _In_ ULONGLONG Keyword)
{
    UNREFERENCED_PARAMETER(RegHandle);
    UNREFERENCED_PARAMETER(Level);
    UNREFERENCED_PARAMETER(Keyword);
    return FALSE;
}

ULONG
NTAPI
EtwEventSetInformation(
    _In_ ULONGLONG RegHandle,
    _In_ ULONG InformationClass,
    _In_reads_bytes_opt_(InformationLength) PVOID EventInformation,
    _In_ ULONG InformationLength)
{
    UNREFERENCED_PARAMETER(InformationClass);
    UNREFERENCED_PARAMETER(EventInformation);
    UNREFERENCED_PARAMETER(InformationLength);

    /* Provider traits / group binding only matter to a listening session */
    return EtwpReferenceRegistration(RegHandle) ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
}

ULONG
NTAPI
EtwEventWrite(
    _In_ ULONGLONG RegHandle,
    _In_ const VOID *EventDescriptor,
    _In_ ULONG UserDataCount,
    _In_reads_opt_(UserDataCount) PVOID UserData)
{
    UNREFERENCED_PARAMETER(UserDataCount);
    UNREFERENCED_PARAMETER(UserData);

    if (!EventDescriptor)
        return ERROR_INVALID_PARAMETER;
    return EtwpReferenceRegistration(RegHandle) ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
}

ULONG
NTAPI
EtwEventWriteTransfer(
    _In_ ULONGLONG RegHandle,
    _In_ const VOID *EventDescriptor,
    _In_opt_ LPCGUID ActivityId,
    _In_opt_ LPCGUID RelatedActivityId,
    _In_ ULONG UserDataCount,
    _In_reads_opt_(UserDataCount) PVOID UserData)
{
    UNREFERENCED_PARAMETER(ActivityId);
    UNREFERENCED_PARAMETER(RelatedActivityId);
    return EtwEventWrite(RegHandle, EventDescriptor, UserDataCount, UserData);
}

ULONG
NTAPI
EtwEventWriteFull(
    _In_ ULONGLONG RegHandle,
    _In_ const VOID *EventDescriptor,
    _In_ USHORT EventProperty,
    _In_opt_ LPCGUID ActivityId,
    _In_opt_ LPCGUID RelatedActivityId,
    _In_ ULONG UserDataCount,
    _In_reads_opt_(UserDataCount) PVOID UserData)
{
    UNREFERENCED_PARAMETER(EventProperty);
    UNREFERENCED_PARAMETER(ActivityId);
    UNREFERENCED_PARAMETER(RelatedActivityId);
    return EtwEventWrite(RegHandle, EventDescriptor, UserDataCount, UserData);
}

ULONG
NTAPI
EtwEventWriteString(
    _In_ ULONGLONG RegHandle,
    _In_ UCHAR Level,
    _In_ ULONGLONG Keyword,
    _In_ PCWSTR String)
{
    UNREFERENCED_PARAMETER(Level);
    UNREFERENCED_PARAMETER(Keyword);

    if (!String)
        return ERROR_INVALID_PARAMETER;
    return EtwpReferenceRegistration(RegHandle) ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
}

ULONG
NTAPI
EtwEventActivityIdControl(
    _In_ ULONG ControlCode,
    _Inout_ LPGUID ActivityId)
{
    /* Thread activity ids live in the TEB on Windows; without sessions only the
       "get" side matters to callers, and a zero id is what an idle thread has */
    if (!ActivityId)
        return ERROR_INVALID_PARAMETER;
    if (ControlCode == 1 /* EVENT_ACTIVITY_CTRL_GET_ID */)
        RtlZeroMemory(ActivityId, sizeof(*ActivityId));
    return ERROR_SUCCESS;
}
