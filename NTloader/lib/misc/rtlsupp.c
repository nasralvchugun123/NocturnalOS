/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Services the shared RTL and cmlib expect from their host
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

/* GLOBALS ********************************************************************/

PVOID MmHighestUserAddress = (PVOID)MI_HIGHEST_USER_ADDRESS;

/* FUNCTIONS ******************************************************************/

#if DBG
VOID
FASTCALL
CHECK_PAGED_CODE_RTL(
    char *File,
    int Line)
{
    /* Boot code is never paged */
    UNREFERENCED_PARAMETER(File);
    UNREFERENCED_PARAMETER(Line);
}
#endif

PVOID
NTAPI
RtlpAllocateMemory(
    _In_ ULONG Bytes,
    _In_ ULONG Tag)
{
    UNREFERENCED_PARAMETER(Tag);
    return BlMmAllocateHeap(Bytes);
}

VOID
NTAPI
RtlpFreeMemory(
    _In_ PVOID Mem,
    _In_ ULONG Tag)
{
    UNREFERENCED_PARAMETER(Tag);
    BlMmFreeHeap(Mem);
}

NTSTATUS
NTAPI
RtlpSafeCopyMemory(
    _Out_writes_bytes_all_(Length) VOID UNALIGNED *Destination,
    _In_reads_bytes_(Length) CONST VOID UNALIGNED *Source,
    _In_ SIZE_T Length)
{
    RtlCopyMemory(Destination, Source, Length);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
RtlpImageNtHeaderEx(
    _In_ ULONG Flags,
    _In_ PVOID Base,
    _In_ ULONG64 Size,
    _Out_ PIMAGE_NT_HEADERS *OutHeaders);

/* No exception handling in the boot environment: the checked variant is it */
NTSTATUS
NTAPI
RtlImageNtHeaderEx(
    _In_ ULONG Flags,
    _In_ PVOID Base,
    _In_ ULONG64 Size,
    _Out_ PIMAGE_NT_HEADERS *OutHeaders)
{
    return RtlpImageNtHeaderEx(Flags, Base, Size, OutHeaders);
}

DECLSPEC_NORETURN
VOID
NTAPI
KeBugCheckEx(
    _In_ ULONG BugCheckCode,
    _In_ ULONG_PTR BugCheckParameter1,
    _In_ ULONG_PTR BugCheckParameter2,
    _In_ ULONG_PTR BugCheckParameter3,
    _In_ ULONG_PTR BugCheckParameter4)
{
    DbgPrint("Boot environment stop 0x%08lx (%p, %p, %p, %p)\n",
             BugCheckCode,
             (PVOID)BugCheckParameter1,
             (PVOID)BugCheckParameter2,
             (PVOID)BugCheckParameter3,
             (PVOID)BugCheckParameter4);

    for (;;)
    {
        _disable();
        __halt();
    }
}

/* EOF */
