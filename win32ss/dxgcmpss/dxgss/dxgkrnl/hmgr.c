/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     D3DKMT handle manager
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "dxgkrnl.h"

#define NDEBUG
#include <debug.h>

/* Handles are scoped to the process that got them: a handle of somebody else
 * simply does not resolve. Everything here runs under the global lock */

static PDXGK_HANDLE_ENTRY DxgkHandleTable;
static ULONG DxgkHandleTableSize;
static ULONG DxgkHandleHint;

NTSTATUS
DxgkHmgrInitialize(VOID)
{
    DxgkHandleTableSize = 256;
    DxgkHandleTable = ExAllocatePoolWithTag(PagedPool,
                                            DxgkHandleTableSize * sizeof(DXGK_HANDLE_ENTRY),
                                            DXGK_TAG_HANDLE);
    if (!DxgkHandleTable)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(DxgkHandleTable, DxgkHandleTableSize * sizeof(DXGK_HANDLE_ENTRY));

    /* Index 0 stays unused so that no handle looks like 0x40000000 */
    DxgkHandleHint = 1;
    return STATUS_SUCCESS;
}

VOID
DxgkHmgrCleanup(VOID)
{
    if (DxgkHandleTable)
    {
        ExFreePoolWithTag(DxgkHandleTable, DXGK_TAG_HANDLE);
        DxgkHandleTable = NULL;
    }
    DxgkHandleTableSize = 0;
}

static
BOOLEAN
DxgkHmgrGrow(VOID)
{
    PDXGK_HANDLE_ENTRY NewTable;
    ULONG NewSize = DxgkHandleTableSize * 2;

    if (NewSize > DXGK_HANDLE_LIMIT)
        return FALSE;

    NewTable = ExAllocatePoolWithTag(PagedPool,
                                     NewSize * sizeof(DXGK_HANDLE_ENTRY),
                                     DXGK_TAG_HANDLE);
    if (!NewTable)
        return FALSE;

    RtlZeroMemory(NewTable, NewSize * sizeof(DXGK_HANDLE_ENTRY));
    RtlCopyMemory(NewTable, DxgkHandleTable, DxgkHandleTableSize * sizeof(DXGK_HANDLE_ENTRY));
    ExFreePoolWithTag(DxgkHandleTable, DXGK_TAG_HANDLE);

    DxgkHandleHint = DxgkHandleTableSize;
    DxgkHandleTable = NewTable;
    DxgkHandleTableSize = NewSize;
    return TRUE;
}

D3DKMT_HANDLE
DxgkHmgrAllocate(
    _In_ DXGK_HMGR_TYPE Type,
    _In_ PVOID Object)
{
    ULONG i, Index = 0;
    PDXGK_HANDLE_ENTRY Entry;

    for (i = 0; i < DxgkHandleTableSize; i++)
    {
        ULONG Try = (DxgkHandleHint + i) % DxgkHandleTableSize;

        if (Try != 0 && DxgkHandleTable[Try].Type == DxgkHandleFree)
        {
            Index = Try;
            break;
        }
    }

    if (Index == 0)
    {
        if (!DxgkHmgrGrow())
            return 0;
        Index = DxgkHandleHint;
    }

    Entry = &DxgkHandleTable[Index];
    Entry->Type = Type;
    Entry->Object = Object;
    Entry->Process = PsGetCurrentProcess();
    Entry->Generation = (Entry->Generation + 1) & 0x3F;
    DxgkHandleHint = Index + 1;

    return DXGK_HANDLE_BASE | (Index << 6) | Entry->Generation;
}

static
PDXGK_HANDLE_ENTRY
DxgkHmgrEntry(
    _In_ D3DKMT_HANDLE Handle)
{
    ULONG Index = DXGK_HANDLE_INDEX(Handle);
    PDXGK_HANDLE_ENTRY Entry;

    if ((Handle & 0xC0000000u) != DXGK_HANDLE_BASE ||
        Index == 0 || Index >= DxgkHandleTableSize)
    {
        return NULL;
    }

    Entry = &DxgkHandleTable[Index];
    if (Entry->Type == DxgkHandleFree || Entry->Generation != DXGK_HANDLE_GEN(Handle))
        return NULL;

    return Entry;
}

PVOID
DxgkHmgrLookup(
    _In_ D3DKMT_HANDLE Handle,
    _In_ DXGK_HMGR_TYPE Type)
{
    PDXGK_HANDLE_ENTRY Entry = DxgkHmgrEntry(Handle);

    if (!Entry || Entry->Type != Type || Entry->Process != PsGetCurrentProcess())
        return NULL;

    return Entry->Object;
}

VOID
DxgkHmgrFree(
    _In_ D3DKMT_HANDLE Handle)
{
    PDXGK_HANDLE_ENTRY Entry = DxgkHmgrEntry(Handle);

    if (Entry)
    {
        Entry->Type = DxgkHandleFree;
        Entry->Object = NULL;
        Entry->Process = NULL;
    }
}

/* For the cleanup of a dead process: the next handle of a type it still owns */
D3DKMT_HANDLE
DxgkHmgrNextOfProcess(
    _In_ PEPROCESS Process,
    _In_ DXGK_HMGR_TYPE Type,
    _Out_ PVOID *Object)
{
    ULONG i;

    for (i = 1; i < DxgkHandleTableSize; i++)
    {
        if (DxgkHandleTable[i].Type == Type && DxgkHandleTable[i].Process == Process)
        {
            *Object = DxgkHandleTable[i].Object;
            return DXGK_HANDLE_BASE | (i << 6) | DxgkHandleTable[i].Generation;
        }
    }

    *Object = NULL;
    return 0;
}
