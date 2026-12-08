/*
 * PROJECT:     NocturnalOS win32k
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     win32k.sys: the system call table, the rest is win32kfull and win32kbase
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntifs.h>
#include <ndk/kefuncs.h>

#define NDEBUG
#include <debug.h>

/* The services are imports from win32kfull.sys: the table holds their thunks */
#define SVC_(name, argcount) extern VOID Nt##name(VOID);
#ifdef _WIN64
#include "w32ksvc64.h"
#else
#include "w32ksvc32.h"
#endif
#undef SVC_

#include "napi.h"

NTSTATUS
NTAPI
Win32kFullInitialize(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath);

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    /* System service table index 1 */
    if (!KeAddSystemServiceTable(Win32kSSDT, NULL, Win32kNumberOfSysCalls, Win32kSSPT, 1))
    {
        DPRINT1("win32k: adding system services failed\n");
        return STATUS_UNSUCCESSFUL;
    }

    return Win32kFullInitialize(DriverObject, RegistryPath);
}
