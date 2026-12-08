/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     RtlWaitOnAddress and RtlWakeAddress* on a keyed event
 * COPYRIGHT:   Copyright 2026 Nasral vchugun
 */

#include <ntdll.h>

#define NDEBUG
#include <debug.h>

typedef struct _ADDRESS_WAITER
{
    LIST_ENTRY Entry;
    volatile const VOID *Address;   /* NULL once a waker dequeued us */
} ADDRESS_WAITER, *PADDRESS_WAITER;

typedef struct _ADDRESS_BUCKET
{
    RTL_SRWLOCK Lock;
    LIST_ENTRY Waiters;
} ADDRESS_BUCKET, *PADDRESS_BUCKET;

#define ADDRESS_BUCKET_COUNT 128

static ADDRESS_BUCKET AddressBuckets[ADDRESS_BUCKET_COUNT];
static HANDLE AddressKeyedEvent;

VOID
NTAPI
RtlpInitializeWaitOnAddress(VOID)
{
    ULONG i;

    for (i = 0; i < ADDRESS_BUCKET_COUNT; i++)
    {
        RtlInitializeSRWLock(&AddressBuckets[i].Lock);
        InitializeListHead(&AddressBuckets[i].Waiters);
    }
    NtCreateKeyedEvent(&AddressKeyedEvent, EVENT_ALL_ACCESS, NULL, 0);
}

static
PADDRESS_BUCKET
RtlpGetAddressBucket(volatile const VOID *Address)
{
    ULONG_PTR Hash = (ULONG_PTR)Address;

    Hash ^= Hash >> 9;
    Hash ^= Hash >> 17;
    return &AddressBuckets[(Hash >> 2) % ADDRESS_BUCKET_COUNT];
}

static
BOOLEAN
RtlpAddressMatches(volatile const VOID *Address, const VOID *Compare, SIZE_T Size)
{
    switch (Size)
    {
        case 1: return *(volatile const UCHAR *)Address == *(const UCHAR *)Compare;
        case 2: return *(volatile const USHORT *)Address == *(const USHORT *)Compare;
        case 4: return *(volatile const ULONG *)Address == *(const ULONG *)Compare;
        default: return *(volatile const ULONG64 *)Address == *(const ULONG64 *)Compare;
    }
}

NTSTATUS
NTAPI
RtlWaitOnAddress(
    _In_ volatile const VOID *Address,
    _In_ const VOID *CompareAddress,
    _In_ SIZE_T AddressSize,
    _In_opt_ const LARGE_INTEGER *Timeout)
{
    PADDRESS_BUCKET Bucket;
    ADDRESS_WAITER Waiter;
    NTSTATUS Status;

    if (AddressSize != 1 && AddressSize != 2 && AddressSize != 4 && AddressSize != 8)
        return STATUS_INVALID_PARAMETER;

    Bucket = RtlpGetAddressBucket(Address);

    /* Wakers take the same lock, so a change made before their wake cannot be missed */
    RtlAcquireSRWLockExclusive(&Bucket->Lock);
    if (!RtlpAddressMatches(Address, CompareAddress, AddressSize))
    {
        RtlReleaseSRWLockExclusive(&Bucket->Lock);
        return STATUS_SUCCESS;
    }
    Waiter.Address = Address;
    InsertTailList(&Bucket->Waiters, &Waiter.Entry);
    RtlReleaseSRWLockExclusive(&Bucket->Lock);

    Status = NtWaitForKeyedEvent(AddressKeyedEvent, &Waiter, FALSE, (PLARGE_INTEGER)Timeout);
    if (Status == STATUS_SUCCESS)
        return STATUS_SUCCESS;

    RtlAcquireSRWLockExclusive(&Bucket->Lock);
    if (Waiter.Address)
    {
        RemoveEntryList(&Waiter.Entry);
        RtlReleaseSRWLockExclusive(&Bucket->Lock);
        return Status == STATUS_TIMEOUT ? STATUS_TIMEOUT : Status;
    }
    RtlReleaseSRWLockExclusive(&Bucket->Lock);

    /* A waker already dequeued us and will release our key, consume it */
    NtWaitForKeyedEvent(AddressKeyedEvent, &Waiter, FALSE, NULL);
    return STATUS_SUCCESS;
}

static
VOID
RtlpWakeAddress(_In_ PVOID Address, _In_ BOOLEAN WakeAll)
{
    PADDRESS_BUCKET Bucket = RtlpGetAddressBucket(Address);
    LIST_ENTRY Woken, *Current, *Next;
    PADDRESS_WAITER Waiter;

    InitializeListHead(&Woken);

    RtlAcquireSRWLockExclusive(&Bucket->Lock);
    for (Current = Bucket->Waiters.Flink; Current != &Bucket->Waiters; Current = Next)
    {
        Next = Current->Flink;
        Waiter = CONTAINING_RECORD(Current, ADDRESS_WAITER, Entry);
        if (Waiter->Address != Address)
            continue;

        RemoveEntryList(Current);
        Waiter->Address = NULL;
        InsertTailList(&Woken, Current);
        if (!WakeAll)
            break;
    }
    RtlReleaseSRWLockExclusive(&Bucket->Lock);

    /* Each waiter stays blocked until its release, so its entry is still valid here */
    while (!IsListEmpty(&Woken))
    {
        Current = RemoveHeadList(&Woken);
        NtReleaseKeyedEvent(AddressKeyedEvent, CONTAINING_RECORD(Current, ADDRESS_WAITER, Entry), FALSE, NULL);
    }
}

VOID
NTAPI
RtlWakeAddressAll(_In_ PVOID Address)
{
    RtlpWakeAddress(Address, TRUE);
}

VOID
NTAPI
RtlWakeAddressSingle(_In_ PVOID Address)
{
    RtlpWakeAddress(Address, FALSE);
}
