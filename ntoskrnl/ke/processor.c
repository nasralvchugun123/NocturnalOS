/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Portable processor related routines
 * COPYRIGHT:   Copyright 2025 Timo Kreuzer <timo.kreuzer@reactos.org>
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS *******************************************************************/

KAFFINITY KeActiveProcessors = 0;

/* Number of processors */
CCHAR KeNumberProcessors = 0;

#ifdef CONFIG_SMP

/* Theoretical maximum number of processors that can be handled.
 * Set once at run-time. Returned by KeQueryMaximumProcessorCount(). */
ULONG KeMaximumProcessors = MAXIMUM_PROCESSORS;

/* Maximum number of logical processors that can be started
 * (including dynamically) at run-time. If 0: do not perform checks. */
ULONG KeNumprocSpecified = 0;

/* Maximum number of logical processors that can be started
 * at boot-time. If 0: do not perform checks. */
ULONG KeBootprocSpecified = 0;

#endif // CONFIG_SMP

/* FUNCTIONS *****************************************************************/

KAFFINITY
NTAPI
KeQueryActiveProcessors(VOID)
{
    return KeActiveProcessors;
}

/* KMDF sizes its per-CPU arrays with these and asserts without them */
ULONG
NTAPI
KeQueryMaximumProcessorCount(VOID)
{
#ifdef CONFIG_SMP
    return max(KeMaximumProcessors, (ULONG)KeNumberProcessors);
#else
    return 1;
#endif
}

ULONG
NTAPI
KeQueryMaximumProcessorCountEx(
    _In_ USHORT GroupNumber)
{
    /* One group only */
    if (GroupNumber != 0 && GroupNumber != ALL_PROCESSOR_GROUPS)
        return 0;

    return KeQueryMaximumProcessorCount();
}

/**
 * Retrieves the number of the current processor.
 *
 * \param ProcessorNumber Pointer to a PROCESSOR_NUMBER structure that receives the processor number.
 *
 * \return NTSTATUS The status of the operation.
 */
NTSTATUS
NTAPI
NtGetCurrentProcessorNumberEx(
    _Out_ PPROCESSOR_NUMBER ProcessorNumber)
{
    _SEH2_TRY
    {
        ProbeForWrite(ProcessorNumber, sizeof(PROCESSOR_NUMBER), __alignof(PROCESSOR_NUMBER));
        ProcessorNumber->Group = 0; // TODO: Support processor groups
        ProcessorNumber->Number = (UCHAR)KeGetCurrentProcessorNumber();
        ProcessorNumber->Reserved = 0;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        return _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    return STATUS_SUCCESS;
}

/* LOGICAL PROCESSOR RELATIONSHIPS (NT 6.1) ***********************************/

/* SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX and its parts, private names */
typedef struct _KIP_GROUP_AFFINITY
{
    KAFFINITY Mask;
    USHORT Group;
    USHORT Reserved[3];
} KIP_GROUP_AFFINITY;

typedef struct _KIP_PROCESSOR_GROUP_INFO
{
    UCHAR MaximumProcessorCount;
    UCHAR ActiveProcessorCount;
    UCHAR Reserved[38];
    KAFFINITY ActiveProcessorMask;
} KIP_PROCESSOR_GROUP_INFO;

typedef struct _KIP_PROCESSOR_NUMBER
{
    USHORT Group;
    UCHAR Number;
    UCHAR Reserved;
} KIP_PROCESSOR_NUMBER, *PKIP_PROCESSOR_NUMBER;

typedef struct _KIP_LPI_EX
{
    ULONG Relationship;
    ULONG Size;
    union
    {
        struct
        {
            UCHAR Flags;
            UCHAR EfficiencyClass;
            UCHAR Reserved[20];
            USHORT GroupCount;
            KIP_GROUP_AFFINITY GroupMask[1];
        } Processor;
        struct
        {
            ULONG NodeNumber;
            UCHAR Reserved[18];
            USHORT GroupCount;
            KIP_GROUP_AFFINITY GroupMask;
        } NumaNode;
        struct
        {
            USHORT MaximumGroupCount;
            USHORT ActiveGroupCount;
            UCHAR Reserved[20];
            KIP_PROCESSOR_GROUP_INFO GroupInfo[1];
        } Group;
    } u;
} KIP_LPI_EX, *PKIP_LPI_EX;

#define KIP_RELATION_CORE       0
#define KIP_RELATION_NUMA       1
#define KIP_RELATION_PACKAGE    3
#define KIP_RELATION_GROUP      4
#define KIP_RELATION_ALL        0xFFFF

/*
 * @implemented NT 6.1
 *
 * One group, one NUMA node, one package. Every logical processor counts as
 * a core of its own: SMT siblings are not tracked. No caches are listed.
 */
NTSTATUS
NTAPI
KeQueryLogicalProcessorRelationship(IN PKIP_PROCESSOR_NUMBER ProcessorNumber OPTIONAL,
                                    IN ULONG RelationshipType,
                                    OUT PKIP_LPI_EX Information OPTIONAL,
                                    IN OUT PULONG Length)
{
    const ULONG EntrySize = RTL_SIZEOF_THROUGH_FIELD(KIP_LPI_EX, u.Processor.GroupMask[0]);
    const ULONG GroupSize = RTL_SIZEOF_THROUGH_FIELD(KIP_LPI_EX, u.Group.GroupInfo[0]);
    KAFFINITY Active = KeActiveProcessors;
    ULONG Count = (ULONG)KeNumberProcessors;
    ULONG First = 0, Last = Count, Needed = 0, i;
    BOOLEAN All = (RelationshipType == KIP_RELATION_ALL);
    PKIP_LPI_EX Entry;
    PUCHAR Out;

    if (!Length)
        return STATUS_INVALID_PARAMETER;

    if (ProcessorNumber)
    {
        if (ProcessorNumber->Group != 0 || ProcessorNumber->Number >= Count)
            return STATUS_INVALID_PARAMETER;
        First = ProcessorNumber->Number;
        Last = First + 1;
    }

    if (All || RelationshipType == KIP_RELATION_CORE)
        Needed += (Last - First) * EntrySize;
    if (All || RelationshipType == KIP_RELATION_NUMA)
        Needed += EntrySize;
    if (All || RelationshipType == KIP_RELATION_PACKAGE)
        Needed += EntrySize;
    if (All || RelationshipType == KIP_RELATION_GROUP)
        Needed += GroupSize;

    if (*Length < Needed || (Needed && !Information))
    {
        *Length = Needed;
        return STATUS_INFO_LENGTH_MISMATCH;
    }

    *Length = Needed;
    if (!Needed)
        return STATUS_SUCCESS;

    RtlZeroMemory(Information, Needed);
    Out = (PUCHAR)Information;

    if (All || RelationshipType == KIP_RELATION_CORE)
    {
        for (i = First; i < Last; i++)
        {
            Entry = (PKIP_LPI_EX)Out;
            Entry->Relationship = KIP_RELATION_CORE;
            Entry->Size = EntrySize;
            Entry->u.Processor.GroupCount = 1;
            Entry->u.Processor.GroupMask[0].Mask = (KAFFINITY)1 << i;
            Out += EntrySize;
        }
    }

    if (All || RelationshipType == KIP_RELATION_NUMA)
    {
        Entry = (PKIP_LPI_EX)Out;
        Entry->Relationship = KIP_RELATION_NUMA;
        Entry->Size = EntrySize;
        Entry->u.NumaNode.GroupCount = 1;
        Entry->u.NumaNode.GroupMask.Mask = Active;
        Out += EntrySize;
    }

    if (All || RelationshipType == KIP_RELATION_PACKAGE)
    {
        Entry = (PKIP_LPI_EX)Out;
        Entry->Relationship = KIP_RELATION_PACKAGE;
        Entry->Size = EntrySize;
        Entry->u.Processor.GroupCount = 1;
        Entry->u.Processor.GroupMask[0].Mask = Active;
        Out += EntrySize;
    }

    if (All || RelationshipType == KIP_RELATION_GROUP)
    {
        Entry = (PKIP_LPI_EX)Out;
        Entry->Relationship = KIP_RELATION_GROUP;
        Entry->Size = GroupSize;
        Entry->u.Group.MaximumGroupCount = 1;
        Entry->u.Group.ActiveGroupCount = 1;
        Entry->u.Group.GroupInfo[0].MaximumProcessorCount = (UCHAR)Count;
        Entry->u.Group.GroupInfo[0].ActiveProcessorCount = (UCHAR)Count;
        Entry->u.Group.GroupInfo[0].ActiveProcessorMask = Active;
    }

    return STATUS_SUCCESS;
}
