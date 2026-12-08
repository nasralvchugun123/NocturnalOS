/*
 * PROJECT:     NocturnalOS
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Vista/Win7 kernel32 functions Chromium needs (attribute list from Wine kernelbase)
 * COPYRIGHT:   Copyright 2026 Nasral vchugun
 */

#undef _WIN32_WINNT
#define _WIN32_WINNT 0x601
#include "k32_vista.h"

#include <ndk/cmfuncs.h>
#include <ndk/exfuncs.h>
#include <ndk/iofuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>

#define NDEBUG
#include <debug.h>

NTSYSAPI NTSTATUS NTAPI TpCallbackMayRunLong(PTP_CALLBACK_INSTANCE);

#ifndef ProcThreadAttributeValue
#define ProcThreadAttributeValue(Number, Thread, Input, Additive) \
    (((Number) & 0xFFFF) | ((Thread) ? 0x10000 : 0) | ((Input) ? 0x20000 : 0) | ((Additive) ? 0x40000 : 0))
#endif
#define ATTR_NUMBER 0x0000FFFF

#ifndef ES_AWAYMODE_REQUIRED
#define ES_AWAYMODE_REQUIRED 0x00000040
#endif
#ifndef REG_SZ
#define REG_SZ 1
#define REG_DWORD 4
#endif

EXECUTION_STATE WINAPI SetThreadExecutionState(EXECUTION_STATE esFlags);

#ifndef LOCALE_ALLOW_NEUTRAL_NAMES
#define LOCALE_ALLOW_NEUTRAL_NAMES 0x08000000
#endif

/* Attribute numbers, the newer ones are missing from our headers */
#define ATTR_PARENT_PROCESS       ProcThreadAttributeValue(0, FALSE, TRUE, FALSE)
#define ATTR_EXTENDED_FLAGS       ProcThreadAttributeValue(1, FALSE, TRUE, TRUE)
#define ATTR_HANDLE_LIST          ProcThreadAttributeValue(2, FALSE, TRUE, FALSE)
#define ATTR_GROUP_AFFINITY       ProcThreadAttributeValue(3, TRUE, TRUE, FALSE)
#define ATTR_PREFERRED_NODE       ProcThreadAttributeValue(4, FALSE, TRUE, FALSE)
#define ATTR_IDEAL_PROCESSOR      ProcThreadAttributeValue(5, TRUE, TRUE, FALSE)
#define ATTR_MITIGATION_POLICY    ProcThreadAttributeValue(7, FALSE, TRUE, FALSE)
#define ATTR_JOB_LIST             ProcThreadAttributeValue(13, FALSE, TRUE, FALSE)
#define ATTR_CHILD_PROCESS_POLICY ProcThreadAttributeValue(14, FALSE, TRUE, FALSE)
#define ATTR_DESKTOP_APP_POLICY   ProcThreadAttributeValue(18, FALSE, TRUE, FALSE)
#define ATTR_PSEUDOCONSOLE        ProcThreadAttributeValue(22, FALSE, TRUE, FALSE)
#define ATTR_MACHINE_TYPE         ProcThreadAttributeValue(25, FALSE, TRUE, FALSE)

typedef struct _PROC_THREAD_ATTR
{
    DWORD_PTR Attribute;
    SIZE_T Size;
    PVOID Value;
} PROC_THREAD_ATTR;

/* Same layout as Wine and Windows */
typedef struct _NOCT_PROC_THREAD_ATTRIBUTE_LIST
{
    DWORD Mask;
    DWORD Size;
    DWORD Count;
    DWORD Pad;
    DWORD_PTR Unknown;
    PROC_THREAD_ATTR Attrs[1];
} NOCT_PROC_THREAD_ATTRIBUTE_LIST, *PNOCT_PROC_THREAD_ATTRIBUTE_LIST;

BOOL
WINAPI
InitializeProcThreadAttributeList(LPPROC_THREAD_ATTRIBUTE_LIST List, DWORD AttributeCount, DWORD Flags, PSIZE_T Size)
{
    PNOCT_PROC_THREAD_ATTRIBUTE_LIST AttrList = (PNOCT_PROC_THREAD_ATTRIBUTE_LIST)List;
    SIZE_T Needed = FIELD_OFFSET(NOCT_PROC_THREAD_ATTRIBUTE_LIST, Attrs[AttributeCount]);
    BOOL Ret = FALSE;

    if (Flags)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (AttrList && *Size >= Needed)
    {
        AttrList->Mask = 0;
        AttrList->Size = AttributeCount;
        AttrList->Count = 0;
        AttrList->Unknown = 0;
        Ret = TRUE;
    }
    else
    {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
    }
    *Size = Needed;
    return Ret;
}

static
DWORD
ValidateProcThreadAttribute(DWORD_PTR Attribute, SIZE_T Size)
{
    switch (Attribute)
    {
        case ATTR_PARENT_PROCESS:
        case ATTR_PSEUDOCONSOLE:
            return Size == sizeof(HANDLE) ? 0 : ERROR_BAD_LENGTH;
        case ATTR_EXTENDED_FLAGS:
        case ATTR_DESKTOP_APP_POLICY:
            return Size == sizeof(DWORD) ? 0 : ERROR_BAD_LENGTH;
        case ATTR_HANDLE_LIST:
        case ATTR_JOB_LIST:
            return (Size % sizeof(HANDLE)) == 0 ? 0 : ERROR_BAD_LENGTH;
        case ATTR_GROUP_AFFINITY:
            return Size == sizeof(GROUP_AFFINITY) ? 0 : ERROR_BAD_LENGTH;
        case ATTR_PREFERRED_NODE:
            return Size == sizeof(USHORT) ? 0 : ERROR_BAD_LENGTH;
        case ATTR_IDEAL_PROCESSOR:
            return Size == sizeof(PROCESSOR_NUMBER) ? 0 : ERROR_BAD_LENGTH;
        case ATTR_CHILD_PROCESS_POLICY:
            return (Size == sizeof(DWORD) || Size == sizeof(DWORD64)) ? 0 : ERROR_BAD_LENGTH;
        case ATTR_MITIGATION_POLICY:
            return (Size == sizeof(DWORD) || Size == sizeof(DWORD64) || Size == 2 * sizeof(DWORD64)) ? 0 : ERROR_BAD_LENGTH;
        case ATTR_MACHINE_TYPE:
            return Size == sizeof(USHORT) ? 0 : ERROR_BAD_LENGTH;
        default:
            DPRINT1("UpdateProcThreadAttribute: unsupported attribute %Ix\n", Attribute);
            return ERROR_NOT_SUPPORTED;
    }
}

BOOL
WINAPI
UpdateProcThreadAttribute(LPPROC_THREAD_ATTRIBUTE_LIST List, DWORD Flags, DWORD_PTR Attribute, PVOID Value,
                          SIZE_T Size, PVOID PreviousValue, PSIZE_T ReturnSize)
{
    PNOCT_PROC_THREAD_ATTRIBUTE_LIST AttrList = (PNOCT_PROC_THREAD_ATTRIBUTE_LIST)List;
    PROC_THREAD_ATTR *Entry;
    DWORD Mask, Error;

    if (AttrList->Count >= AttrList->Size)
    {
        SetLastError(ERROR_GEN_FAILURE);
        return FALSE;
    }
    if ((Error = ValidateProcThreadAttribute(Attribute, Size)))
    {
        SetLastError(Error);
        return FALSE;
    }

    Mask = 1u << (Attribute & ATTR_NUMBER);
    if (AttrList->Mask & Mask)
    {
        SetLastError(ERROR_OBJECT_NAME_EXISTS);
        return FALSE;
    }
    AttrList->Mask |= Mask;

    Entry = &AttrList->Attrs[AttrList->Count++];
    Entry->Attribute = Attribute;
    Entry->Size = Size;
    Entry->Value = Value;
    return TRUE;
}

VOID
WINAPI
DeleteProcThreadAttributeList(LPPROC_THREAD_ATTRIBUTE_LIST List)
{
    UNREFERENCED_PARAMETER(List);
}

BOOL
WINAPI
CancelIoEx(HANDLE hFile, LPOVERLAPPED lpOverlapped)
{
    IO_STATUS_BLOCK IoStatus;
    NTSTATUS Status;

    Status = NtCancelIoFileEx(hFile, (PIO_STATUS_BLOCK)lpOverlapped, &IoStatus);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return FALSE;
    }
    return TRUE;
}

BOOL
WINAPI
QueryThreadCycleTime(HANDLE ThreadHandle, PULONG64 CycleTime)
{
    THREAD_CYCLE_TIME_INFORMATION Info;
    NTSTATUS Status;

    Status = NtQueryInformationThread(ThreadHandle, ThreadCycleTime, &Info, sizeof(Info), NULL);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return FALSE;
    }
    *CycleTime = Info.AccumulatedCycles;
    return TRUE;
}

/* Sum of the live threads; the kernel keeps no per-process total yet */
BOOL
WINAPI
QueryProcessCycleTime(HANDLE ProcessHandle, PULONG64 CycleTime)
{
    PROCESS_BASIC_INFORMATION Basic;
    PSYSTEM_PROCESS_INFORMATION ProcessInfo, Current;
    PSYSTEM_THREAD_INFORMATION Threads;
    OBJECT_ATTRIBUTES ObjectAttributes;
    ULONG BufferSize = 0x20000, i;
    ULONG64 Total = 0, Cycles;
    HANDLE Thread;
    NTSTATUS Status;

    Status = NtQueryInformationProcess(ProcessHandle, ProcessBasicInformation, &Basic, sizeof(Basic), NULL);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return FALSE;
    }

    for (;;)
    {
        ProcessInfo = RtlAllocateHeap(RtlGetProcessHeap(), 0, BufferSize);
        if (!ProcessInfo)
        {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return FALSE;
        }
        Status = NtQuerySystemInformation(SystemProcessInformation, ProcessInfo, BufferSize, NULL);
        if (Status != STATUS_INFO_LENGTH_MISMATCH)
            break;
        RtlFreeHeap(RtlGetProcessHeap(), 0, ProcessInfo);
        BufferSize *= 2;
    }
    if (!NT_SUCCESS(Status))
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, ProcessInfo);
        BaseSetLastNTError(Status);
        return FALSE;
    }

    for (Current = ProcessInfo; ; Current = (PSYSTEM_PROCESS_INFORMATION)((PUCHAR)Current + Current->NextEntryOffset))
    {
        if ((ULONG_PTR)Current->UniqueProcessId == Basic.UniqueProcessId)
        {
            Threads = (PSYSTEM_THREAD_INFORMATION)(Current + 1);
            for (i = 0; i < Current->NumberOfThreads; i++)
            {
                InitializeObjectAttributes(&ObjectAttributes, NULL, 0, NULL, NULL);
                if (!NT_SUCCESS(NtOpenThread(&Thread, THREAD_QUERY_LIMITED_INFORMATION, &ObjectAttributes, &Threads[i].ClientId)))
                    continue;
                if (QueryThreadCycleTime(Thread, &Cycles))
                    Total += Cycles;
                NtClose(Thread);
            }
            break;
        }
        if (!Current->NextEntryOffset)
            break;
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, ProcessInfo);

    *CycleTime = Total;
    return TRUE;
}

/* No sleep bias is tracked yet, so interrupt time is already unbiased */
BOOL
WINAPI
QueryUnbiasedInterruptTime(PULONGLONG UnbiasedTime)
{
    LARGE_INTEGER Time;

    if (!UnbiasedTime)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    do
    {
        Time.HighPart = SharedUserData->InterruptTime.High1Time;
        Time.LowPart = SharedUserData->InterruptTime.LowPart;
    } while (Time.HighPart != SharedUserData->InterruptTime.High2Time);

    *UnbiasedTime = Time.QuadPart;
    return TRUE;
}

/* Skips every handler, there is no WER to call */
VOID
WINAPI
RaiseFailFastException(PEXCEPTION_RECORD ExceptionRecord, PCONTEXT ContextRecord, DWORD Flags)
{
    NTSTATUS Code = ExceptionRecord ? ExceptionRecord->ExceptionCode : 0xC0000602; /* STATUS_FAIL_FAST_EXCEPTION */

    UNREFERENCED_PARAMETER(ContextRecord);
    UNREFERENCED_PARAMETER(Flags);
    DPRINT1("RaiseFailFastException: code %08lx\n", Code);
    NtTerminateProcess(NtCurrentProcess(), Code);
}

HRESULT
WINAPI
WerRegisterRuntimeExceptionModule(PCWSTR OutOfProcessCallbackDll, PVOID Context)
{
    UNREFERENCED_PARAMETER(OutOfProcessCallbackDll);
    UNREFERENCED_PARAMETER(Context);
    return S_OK;
}

HRESULT
WINAPI
WerUnregisterRuntimeExceptionModule(PCWSTR OutOfProcessCallbackDll, PVOID Context)
{
    UNREFERENCED_PARAMETER(OutOfProcessCallbackDll);
    UNREFERENCED_PARAMETER(Context);
    return S_OK;
}

INT
WINAPI
ResolveLocaleName(LPCWSTR lpNameToResolve, LPWSTR lpLocaleName, INT cchLocaleName)
{
    LCID Lcid;

    if (lpNameToResolve)
    {
        Lcid = LocaleNameToLCID(lpNameToResolve, LOCALE_ALLOW_NEUTRAL_NAMES);
        if (!Lcid)
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return 0;
        }
    }
    else
    {
        Lcid = GetUserDefaultLCID();
    }

    /* A neutral name like "en" resolves to its default specific locale */
    return LCIDToLocaleName(ConvertDefaultLocale(Lcid), lpLocaleName, cchLocaleName, 0);
}

HANDLE
WINAPI
CreateRemoteThreadEx(HANDLE hProcess, LPSECURITY_ATTRIBUTES lpThreadAttributes, SIZE_T dwStackSize,
                     LPTHREAD_START_ROUTINE lpStartAddress, LPVOID lpParameter, DWORD dwCreationFlags,
                     LPPROC_THREAD_ATTRIBUTE_LIST lpAttributeList, LPDWORD lpThreadId)
{
    /* One processor group: affinity and ideal processor attributes change nothing */
    UNREFERENCED_PARAMETER(lpAttributeList);
    return CreateRemoteThread(hProcess, lpThreadAttributes, dwStackSize, lpStartAddress,
                              lpParameter, dwCreationFlags, lpThreadId);
}

/* Power requests map onto the execution state; counts are process wide */
static volatile LONG PowerRequestCounts[4];

static
VOID
UpdateExecutionState(VOID)
{
    EXECUTION_STATE State = ES_CONTINUOUS;

    if (PowerRequestCounts[0]) State |= ES_DISPLAY_REQUIRED;
    if (PowerRequestCounts[1] || PowerRequestCounts[3]) State |= ES_SYSTEM_REQUIRED;
    if (PowerRequestCounts[2]) State |= ES_AWAYMODE_REQUIRED;
    SetThreadExecutionState(State);
}

HANDLE
WINAPI
PowerCreateRequest(PREASON_CONTEXT Context)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE Handle;
    NTSTATUS Status;

    if (!Context)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }

    /* The request object only has to be a closable handle */
    InitializeObjectAttributes(&ObjectAttributes, NULL, 0, NULL, NULL);
    Status = NtCreateEvent(&Handle, EVENT_ALL_ACCESS, &ObjectAttributes, NotificationEvent, FALSE);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return INVALID_HANDLE_VALUE;
    }
    return Handle;
}

BOOL
WINAPI
PowerSetRequest(HANDLE PowerRequest, ULONG RequestType)
{
    if (!PowerRequest || PowerRequest == INVALID_HANDLE_VALUE || RequestType > 3)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    InterlockedIncrement(&PowerRequestCounts[RequestType]);
    UpdateExecutionState();
    return TRUE;
}

BOOL
WINAPI
PowerClearRequest(HANDLE PowerRequest, ULONG RequestType)
{
    LONG Old;

    if (!PowerRequest || PowerRequest == INVALID_HANDLE_VALUE || RequestType > 3)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    do
    {
        Old = PowerRequestCounts[RequestType];
        if (!Old)
            break;
    } while (InterlockedCompareExchange(&PowerRequestCounts[RequestType], Old - 1, Old) != Old);
    UpdateExecutionState();
    return TRUE;
}

BOOL
WINAPI
CallbackMayRunLong(PTP_CALLBACK_INSTANCE Instance)
{
    NTSTATUS Status = TpCallbackMayRunLong(Instance);

    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return FALSE;
    }
    return TRUE;
}

/* Reads one value of the time zone key, kernel32 cannot use advapi32 */
static
BOOLEAN
QueryTimeZoneValue(HANDLE Key, PCWSTR Name, ULONG Type, PVOID Buffer, ULONG Size)
{
    UCHAR Raw[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + 256];
    PKEY_VALUE_PARTIAL_INFORMATION Info = (PKEY_VALUE_PARTIAL_INFORMATION)Raw;
    UNICODE_STRING ValueName;
    ULONG Length;

    RtlInitUnicodeString(&ValueName, Name);
    if (!NT_SUCCESS(NtQueryValueKey(Key, &ValueName, KeyValuePartialInformation, Info, sizeof(Raw), &Length)) ||
        Info->Type != Type || Info->DataLength > Size)
    {
        return FALSE;
    }
    RtlCopyMemory(Buffer, Info->Data, Info->DataLength);
    return TRUE;
}

DWORD
WINAPI
GetDynamicTimeZoneInformation(PDYNAMIC_TIME_ZONE_INFORMATION Info)
{
    UNICODE_STRING KeyName = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\TimeZoneInformation");
    OBJECT_ATTRIBUTES ObjectAttributes;
    TIME_ZONE_INFORMATION Tzi;
    DWORD Ret, Disabled;
    HANDLE Key;

    Ret = GetTimeZoneInformation(&Tzi);
    if (Ret == TIME_ZONE_ID_INVALID)
        return Ret;

    RtlZeroMemory(Info, sizeof(*Info));
    Info->Bias = Tzi.Bias;
    RtlCopyMemory(Info->StandardName, Tzi.StandardName, sizeof(Tzi.StandardName));
    Info->StandardDate = Tzi.StandardDate;
    Info->StandardBias = Tzi.StandardBias;
    RtlCopyMemory(Info->DaylightName, Tzi.DaylightName, sizeof(Tzi.DaylightName));
    Info->DaylightDate = Tzi.DaylightDate;
    Info->DaylightBias = Tzi.DaylightBias;

    InitializeObjectAttributes(&ObjectAttributes, &KeyName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(NtOpenKey(&Key, KEY_QUERY_VALUE, &ObjectAttributes)))
    {
        /* Older hives only have the standard name, which is the key name on Windows */
        if (!QueryTimeZoneValue(Key, L"TimeZoneKeyName", REG_SZ, Info->TimeZoneKeyName,
                                sizeof(Info->TimeZoneKeyName) - sizeof(WCHAR)))
        {
            RtlCopyMemory(Info->TimeZoneKeyName, Tzi.StandardName, sizeof(Tzi.StandardName));
        }
        if (QueryTimeZoneValue(Key, L"DynamicDaylightTimeDisabled", REG_DWORD, &Disabled, sizeof(Disabled)))
            Info->DynamicDaylightTimeDisabled = Disabled != 0;
        NtClose(Key);
    }
    else
    {
        RtlCopyMemory(Info->TimeZoneKeyName, Tzi.StandardName, sizeof(Tzi.StandardName));
    }
    return Ret;
}

#ifdef _WIN64
/* Without WOW64 there are no 32-bit threads to read */
BOOL
WINAPI
Wow64GetThreadContext(HANDLE hThread, PWOW64_CONTEXT lpContext)
{
    UNREFERENCED_PARAMETER(hThread);
    UNREFERENCED_PARAMETER(lpContext);
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}
#endif
