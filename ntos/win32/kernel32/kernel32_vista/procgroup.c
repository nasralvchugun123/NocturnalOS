/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Win7 processor group functions (single group, up to 64 CPUs)
 * COPYRIGHT:   Copyright 2026 Nasral vchugun
 */

#undef _WIN32_WINNT
#define _WIN32_WINNT 0x601
#include "k32_vista.h"

#include <ndk/exfuncs.h>
#include <ndk/psfuncs.h>

#define NDEBUG
#include <debug.h>

BOOL WINAPI GetNumaNodeProcessorMask(UCHAR Node, PULONGLONG ProcessorMask);

static
PSYSTEM_LOGICAL_PROCESSOR_INFORMATION
QueryLogicalProcessors(PULONG Count)
{
    PSYSTEM_LOGICAL_PROCESSOR_INFORMATION Info;
    ULONG Size = 16 * sizeof(*Info), Needed = 0;
    NTSTATUS Status;

    for (;;)
    {
        Info = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
        if (!Info)
        {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return NULL;
        }
        Status = NtQuerySystemInformation(SystemLogicalProcessorInformation, Info, Size, &Needed);
        if (Status != STATUS_INFO_LENGTH_MISMATCH)
            break;
        RtlFreeHeap(RtlGetProcessHeap(), 0, Info);
        Size = max(Needed, Size * 2);
    }
    if (!NT_SUCCESS(Status))
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, Info);
        BaseSetLastNTError(Status);
        return NULL;
    }
    *Count = Needed / sizeof(*Info);
    return Info;
}

static
VOID
SetGroupMask(PGROUP_AFFINITY Affinity, KAFFINITY Mask)
{
    RtlZeroMemory(Affinity, sizeof(*Affinity));
    Affinity->Mask = Mask;
}

static
VOID
EmitEntry(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX Entry, PBYTE Buffer, ULONG Length, PULONG Used)
{
    if (*Used + Entry->Size <= Length)
        RtlCopyMemory(Buffer + *Used, Entry, Entry->Size);
    *Used += Entry->Size;
}

BOOL
WINAPI
GetLogicalProcessorInformationEx(
    LOGICAL_PROCESSOR_RELATIONSHIP RelationshipType,
    PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX Buffer,
    PDWORD ReturnedLength)
{
    SYSTEM_BASIC_INFORMATION Basic;
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX Entry;
    PSYSTEM_LOGICAL_PROCESSOR_INFORMATION Info;
    ULONG Count, i, Used = 0, Base = FIELD_OFFSET(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Processor);
    BOOLEAN HaveNuma = FALSE;
    NTSTATUS Status;
    KAFFINITY All;

    if (!ReturnedLength)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (RelationshipType > RelationGroup && RelationshipType != RelationAll)
    {
        /* What Windows returns for an unknown relation */
        *ReturnedLength = 0;
        SetLastError(ERROR_GEN_FAILURE);
        return FALSE;
    }

    Status = NtQuerySystemInformation(SystemBasicInformation, &Basic, sizeof(Basic), NULL);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return FALSE;
    }
    All = Basic.ActiveProcessorsAffinityMask;

    Info = QueryLogicalProcessors(&Count);
    if (!Info)
        return FALSE;

    for (i = 0; i < Count; i++)
    {
        if (RelationshipType != RelationAll && RelationshipType != Info[i].Relationship)
            continue;

        RtlZeroMemory(&Entry, sizeof(Entry));
        Entry.Relationship = Info[i].Relationship;
        switch (Info[i].Relationship)
        {
            case RelationProcessorCore:
                Entry.Size = Base + sizeof(PROCESSOR_RELATIONSHIP);
                Entry.Processor.Flags = Info[i].ProcessorCore.Flags;
                Entry.Processor.GroupCount = 1;
                SetGroupMask(&Entry.Processor.GroupMask[0], Info[i].ProcessorMask);
                break;

            case RelationNumaNode:
                Entry.Size = Base + sizeof(NUMA_NODE_RELATIONSHIP);
                Entry.NumaNode.NodeNumber = Info[i].NumaNode.NodeNumber;
                SetGroupMask(&Entry.NumaNode.GroupMask, Info[i].ProcessorMask);
                HaveNuma = TRUE;
                break;

            case RelationCache:
                Entry.Size = Base + sizeof(CACHE_RELATIONSHIP);
                Entry.Cache.Level = Info[i].Cache.Level;
                Entry.Cache.Associativity = Info[i].Cache.Associativity;
                Entry.Cache.LineSize = Info[i].Cache.LineSize;
                Entry.Cache.CacheSize = Info[i].Cache.Size;
                Entry.Cache.Type = Info[i].Cache.Type;
                SetGroupMask(&Entry.Cache.GroupMask, Info[i].ProcessorMask);
                break;

            case RelationProcessorPackage:
                Entry.Size = Base + sizeof(PROCESSOR_RELATIONSHIP);
                Entry.Processor.GroupCount = 1;
                SetGroupMask(&Entry.Processor.GroupMask[0], Info[i].ProcessorMask);
                break;

            default:
                continue;
        }
        EmitEntry(&Entry, (PBYTE)Buffer, *ReturnedLength, &Used);
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, Info);

    /* The kernel does not report these, one socket and one node is what we run on */
    if (!HaveNuma && (RelationshipType == RelationNumaNode || RelationshipType == RelationAll))
    {
        RtlZeroMemory(&Entry, sizeof(Entry));
        Entry.Relationship = RelationNumaNode;
        Entry.Size = Base + sizeof(NUMA_NODE_RELATIONSHIP);
        SetGroupMask(&Entry.NumaNode.GroupMask, All);
        EmitEntry(&Entry, (PBYTE)Buffer, *ReturnedLength, &Used);
    }
    if (RelationshipType == RelationProcessorPackage || RelationshipType == RelationAll)
    {
        RtlZeroMemory(&Entry, sizeof(Entry));
        Entry.Relationship = RelationProcessorPackage;
        Entry.Size = Base + sizeof(PROCESSOR_RELATIONSHIP);
        Entry.Processor.GroupCount = 1;
        SetGroupMask(&Entry.Processor.GroupMask[0], All);
        EmitEntry(&Entry, (PBYTE)Buffer, *ReturnedLength, &Used);
    }
    if (RelationshipType == RelationGroup || RelationshipType == RelationAll)
    {
        RtlZeroMemory(&Entry, sizeof(Entry));
        Entry.Relationship = RelationGroup;
        Entry.Size = Base + sizeof(GROUP_RELATIONSHIP);
        Entry.Group.MaximumGroupCount = 1;
        Entry.Group.ActiveGroupCount = 1;
        Entry.Group.GroupInfo[0].MaximumProcessorCount = Basic.NumberOfProcessors;
        Entry.Group.GroupInfo[0].ActiveProcessorCount = Basic.NumberOfProcessors;
        Entry.Group.GroupInfo[0].ActiveProcessorMask = All;
        EmitEntry(&Entry, (PBYTE)Buffer, *ReturnedLength, &Used);
    }

    if (Used > *ReturnedLength)
    {
        *ReturnedLength = Used;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    *ReturnedLength = Used;
    return TRUE;
}

BOOL
WINAPI
GetProcessGroupAffinity(HANDLE hProcess, PUSHORT GroupCount, PUSHORT GroupArray)
{
    PROCESS_BASIC_INFORMATION BasicInfo;
    NTSTATUS Status;

    Status = NtQueryInformationProcess(hProcess, ProcessBasicInformation, &BasicInfo, sizeof(BasicInfo), NULL);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return FALSE;
    }
    if (*GroupCount < 1)
    {
        *GroupCount = 1;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    GroupArray[0] = 0;
    *GroupCount = 1;
    return TRUE;
}

BOOL
WINAPI
GetNumaNodeProcessorMaskEx(USHORT Node, PGROUP_AFFINITY ProcessorMask)
{
    ULONGLONG Mask;

    if (Node > 0xFF || !GetNumaNodeProcessorMask((UCHAR)Node, &Mask))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    SetGroupMask(ProcessorMask, (KAFFINITY)Mask);
    return TRUE;
}

WORD
WINAPI
GetMaximumProcessorGroupCount(VOID)
{
    return 1;
}

BOOL
WINAPI
GetThreadIdealProcessorEx(HANDLE hThread, PPROCESSOR_NUMBER lpIdealProcessor)
{
    DWORD Ideal;

    if (!lpIdealProcessor)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    /* There is no query class for it: MAXIMUM_PROCESSORS leaves the ideal CPU
     * alone and only hands back the current one, as on Windows */
    Ideal = SetThreadIdealProcessor(hThread, MAXIMUM_PROCESSORS);
    if (Ideal == (DWORD)-1)
        return FALSE;

    lpIdealProcessor->Group = 0;
    lpIdealProcessor->Number = (BYTE)Ideal;
    lpIdealProcessor->Reserved = 0;
    return TRUE;
}

BOOL
WINAPI
GetNumaProcessorNodeEx(PPROCESSOR_NUMBER Processor, PUSHORT NodeNumber)
{
    UCHAR Node;

    if (!Processor || !NodeNumber)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (Processor->Group != 0 || !GetNumaProcessorNode(Processor->Number, &Node))
    {
        *NodeNumber = 0xFFFF;
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *NodeNumber = Node;
    return TRUE;
}
