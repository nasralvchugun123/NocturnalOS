/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     SMP self test for debug builds, runs with the /SMPTEST[=scale] boot option
 */

/* INCLUDES *****************************************************************/

#include <ntoskrnl.h>

#define MODULE_INVOLVED_IN_ARM3
#include <mm/mi.h>

#define NDEBUG
#include <debug.h>

#if DBG

/* GLOBALS ******************************************************************/

#define ST_TAG 'tSmS'
#define ST_MAX_THREADS (3 * MAXIMUM_PROCESSORS)
#define ST_SHOWN_FAILURES 16
#define ST_HANG_SECONDS 180
#define ST_FLAG_SECONDS 10

typedef VOID (*ST_WORKER)(ULONG Index);

static volatile LONG StFailures;
static volatile LONG StReady;
static volatile LONG StGo;
static volatile LONG StStop;
static volatile LONG StFinished;
static ULONG StCpus;
static ULONG StScale;
static ULONG StThreadCount;
static BOOLEAN StPinned;
static ST_WORKER StRoutine;
static PCSTR StName;
static PKTHREAD StThreads[ST_MAX_THREADS];

#define StFail(...) \
    do \
    { \
        if (InterlockedIncrement(&StFailures) <= ST_SHOWN_FAILURES) \
        { \
            DbgPrint("SMPTEST: %s: ", StName); \
            DbgPrint(__VA_ARGS__); \
        } \
    } while (0)

/* HELPERS ******************************************************************/

static
VOID
NTAPI
StThread(
    _In_ PVOID Context)
{
    ULONG Index = (ULONG)(ULONG_PTR)Context;

    if (StPinned)
        KeSetSystemAffinityThread(AFFINITY_MASK(Index % StCpus));

    StThreads[Index] = KeGetCurrentThread();
    InterlockedIncrement(&StReady);

    while (!StGo)
    {
        YieldProcessor();
    }

    StRoutine(Index);

    if (StPinned)
        KeRevertToUserAffinityThread();

    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
VOID
StRunThreads(
    _In_ ST_WORKER Routine,
    _In_ ULONG Count,
    _In_ BOOLEAN Pinned)
{
    PHANDLE Handles;
    LARGE_INTEGER Timeout;
    NTSTATUS Status;
    ULONG i;

    Handles = ExAllocatePoolWithTag(NonPagedPool, sizeof(HANDLE) * Count, ST_TAG);
    if (!Handles)
    {
        StFail("no memory for handles\n");
        return;
    }

    StRoutine = Routine;
    StPinned = Pinned;
    StThreadCount = Count;
    StReady = 0;
    StGo = 0;
    StStop = 0;
    StFinished = 0;

    for (i = 0; i < Count; i++)
    {
        Status = PsCreateSystemThread(&Handles[i],
                                      THREAD_ALL_ACCESS,
                                      NULL,
                                      NULL,
                                      NULL,
                                      StThread,
                                      (PVOID)(ULONG_PTR)i);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint("SMPTEST: %s: cannot create thread %lu: 0x%lx\n", StName, i, Status);
            DbgBreakPoint();
        }
    }

    /* We run at high priority and would starve a worker pinned to our processor */
    Timeout.QuadPart = -10000LL;
    while ((ULONG)StReady != Count)
    {
        KeDelayExecutionThread(KernelMode, FALSE, &Timeout);
    }

    StGo = 1;

    Timeout.QuadPart = -10000000LL * ST_HANG_SECONDS;
    for (i = 0; i < Count; i++)
    {
        Status = ZwWaitForSingleObject(Handles[i], FALSE, &Timeout);
        if (Status != STATUS_SUCCESS)
        {
            DbgPrint("SMPTEST: %s: thread %lu is stuck (0x%lx)\n", StName, i, Status);
            DbgBreakPoint();
        }

        ZwClose(Handles[i]);
    }

    ExFreePoolWithTag(Handles, ST_TAG);
}

/* Spins at the current IRQL, DPCs and APCs get through below their level */
static
BOOLEAN
StWaitFlag(
    _In_ volatile LONG *Flag)
{
    ULONG64 Deadline = KeQueryInterruptTime() + 10000000ULL * ST_FLAG_SECONDS;

    while (!*Flag)
    {
        YieldProcessor();
        if (KeQueryInterruptTime() > Deadline)
            return FALSE;
    }

    return TRUE;
}

/* Keeps a worker reachable until the last one is through */
static
VOID
StRendezvous(VOID)
{
    InterlockedIncrement(&StFinished);
    while ((ULONG)StFinished != StThreadCount)
    {
        YieldProcessor();
    }
}

/* IPI **********************************************************************/

static volatile LONG StIpiHits[MAXIMUM_PROCESSORS];

static
ULONG_PTR
NTAPI
StIpiBroadcast(
    _In_ ULONG_PTR Argument)
{
    if (KeGetCurrentIrql() != IPI_LEVEL)
        StFail("wrong irql %u\n", KeGetCurrentIrql());

    InterlockedIncrement(&StIpiHits[KeGetCurrentProcessorNumber()]);
    return Argument;
}

static
VOID
StIpiWorker(
    _In_ ULONG Index)
{
    ULONG i;

    for (i = 0; i < 500 * StScale; i++)
    {
        if (KeIpiGenericCall(StIpiBroadcast, i) != i)
            StFail("wrong status\n");
    }
}

static
VOID
StIpiTest(VOID)
{
    ULONG i;

    RtlZeroMemory((PVOID)StIpiHits, sizeof(StIpiHits));
    StRunThreads(StIpiWorker, StCpus, TRUE);

    for (i = 0; i < StCpus; i++)
    {
        if (StIpiHits[i] != (LONG)(500 * StScale * StCpus))
            StFail("cpu %lu ran %ld calls\n", i, StIpiHits[i]);
    }
}

/* DPC **********************************************************************/

typedef struct _ST_DPC
{
    KDPC Dpc;
    ULONG Target;
    volatile LONG Fired;
} ST_DPC;

static
VOID
NTAPI
StDpcRoutine(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID Argument1,
    _In_opt_ PVOID Argument2)
{
    ST_DPC *Test = Context;

    if (KeGetCurrentProcessorNumber() != Test->Target)
        StFail("ran on %lu instead of %lu\n", KeGetCurrentProcessorNumber(), Test->Target);

    if (KeGetCurrentIrql() != DISPATCH_LEVEL)
        StFail("wrong irql %u\n", KeGetCurrentIrql());

    Test->Fired = 1;
}

static
VOID
StDpcWorker(
    _In_ ULONG Index)
{
    ST_DPC *Dpcs;
    ULONG Round, Target;

    Dpcs = ExAllocatePoolWithTag(NonPagedPool, sizeof(ST_DPC) * StCpus, ST_TAG);
    if (!Dpcs)
    {
        StFail("no memory\n");
        return;
    }

    for (Round = 0; Round < 300 * StScale; Round++)
    {
        for (Target = 0; Target < StCpus; Target++)
        {
            KeInitializeDpc(&Dpcs[Target].Dpc, StDpcRoutine, &Dpcs[Target]);
            KeSetTargetProcessorDpc(&Dpcs[Target].Dpc, (CCHAR)Target);
            KeSetImportanceDpc(&Dpcs[Target].Dpc, (Round & 1) ? MediumImportance : HighImportance);
            Dpcs[Target].Target = Target;
            Dpcs[Target].Fired = 0;
            if (!KeInsertQueueDpc(&Dpcs[Target].Dpc, NULL, NULL))
                StFail("not queued\n");
        }

        for (Target = 0; Target < StCpus; Target++)
        {
            if (!StWaitFlag(&Dpcs[Target].Fired))
            {
                StFail("dpc for cpu %lu from cpu %lu never ran\n", Target, Index);
                DbgBreakPoint();
            }
        }
    }

    ExFreePoolWithTag(Dpcs, ST_TAG);
}

static
VOID
StDpcTest(VOID)
{
    StRunThreads(StDpcWorker, StCpus, TRUE);
}

/* LOCKS ********************************************************************/

static KSPIN_LOCK StSpinLock;
static KSPIN_LOCK StQueuedLock;
static FAST_MUTEX StFastMutex;
static KGUARDED_MUTEX StGuardedMutex;
static ERESOURCE StResource;
static EX_PUSH_LOCK StPushLock;
static volatile ULONG64 StCounter;
static volatile ULONG64 StPairA, StPairB;
static volatile LONG StWrites;

/* Torn on purpose: only safe under a working lock */
FORCEINLINE
VOID
StBump(VOID)
{
    ULONG64 Value = StCounter;

    YieldProcessor();
    StCounter = Value + 1;
}

static
VOID
StSpinLockWorker(
    _In_ ULONG Index)
{
    KIRQL Irql;
    ULONG i;

    for (i = 0; i < 100000 * StScale; i++)
    {
        KeAcquireSpinLock(&StSpinLock, &Irql);
        StBump();
        KeReleaseSpinLock(&StSpinLock, Irql);
    }
}

static
VOID
StQueuedLockWorker(
    _In_ ULONG Index)
{
    KLOCK_QUEUE_HANDLE Queue;
    ULONG i;

    for (i = 0; i < 100000 * StScale; i++)
    {
        KeAcquireInStackQueuedSpinLock(&StQueuedLock, &Queue);
        StBump();
        KeReleaseInStackQueuedSpinLock(&Queue);
    }
}

static
VOID
StFastMutexWorker(
    _In_ ULONG Index)
{
    ULONG i;

    for (i = 0; i < 30000 * StScale; i++)
    {
        ExAcquireFastMutex(&StFastMutex);
        StBump();
        ExReleaseFastMutex(&StFastMutex);
    }
}

static
VOID
StGuardedMutexWorker(
    _In_ ULONG Index)
{
    ULONG i;

    for (i = 0; i < 30000 * StScale; i++)
    {
        KeAcquireGuardedMutex(&StGuardedMutex);
        StBump();
        KeReleaseGuardedMutex(&StGuardedMutex);
    }
}

FORCEINLINE
VOID
StWritePair(VOID)
{
    StPairA++;
    YieldProcessor();
    StPairB++;
    InterlockedIncrement(&StWrites);
}

FORCEINLINE
VOID
StCheckPair(VOID)
{
    ULONG64 A = StPairA;
    ULONG64 B = StPairB;

    if (A != B)
        StFail("shared holder saw %I64u != %I64u\n", A, B);
}

static
VOID
StResourceWorker(
    _In_ ULONG Index)
{
    ULONG i;

    for (i = 0; i < 30000 * StScale; i++)
    {
        KeEnterCriticalRegion();

        if (((Index + i) % 4) == 0)
        {
            ExAcquireResourceExclusiveLite(&StResource, TRUE);
            StWritePair();
        }
        else
        {
            ExAcquireResourceSharedLite(&StResource, TRUE);
            StCheckPair();
        }

        ExReleaseResourceLite(&StResource);
        KeLeaveCriticalRegion();
    }
}

static
VOID
StPushLockWorker(
    _In_ ULONG Index)
{
    ULONG i;

    for (i = 0; i < 30000 * StScale; i++)
    {
        KeEnterCriticalRegion();

        if (((Index + i) % 4) == 0)
        {
            ExAcquirePushLockExclusive(&StPushLock);
            StWritePair();
            ExReleasePushLockExclusive(&StPushLock);
        }
        else
        {
            ExAcquirePushLockShared(&StPushLock);
            StCheckPair();
            ExReleasePushLockShared(&StPushLock);
        }

        KeLeaveCriticalRegion();
    }
}

static
VOID
StRunCounter(
    _In_ PCSTR Lock,
    _In_ ST_WORKER Worker,
    _In_ ULONG Rounds)
{
    ULONG64 Expected = (ULONG64)Rounds * StScale * StCpus;

    StCounter = 0;
    StRunThreads(Worker, StCpus, TRUE);
    if (StCounter != Expected)
        StFail("%s: counter %I64u, expected %I64u\n", Lock, StCounter, Expected);
}

static
VOID
StRunPair(
    _In_ PCSTR Lock,
    _In_ ST_WORKER Worker)
{
    StPairA = StPairB = 0;
    StWrites = 0;
    StRunThreads(Worker, StCpus * 2, TRUE);
    if ((StPairA != (ULONG64)StWrites) || (StPairB != (ULONG64)StWrites))
        StFail("%s: pair %I64u/%I64u, expected %ld\n", Lock, StPairA, StPairB, StWrites);
}

static
VOID
StLockTest(VOID)
{
    KeInitializeSpinLock(&StSpinLock);
    KeInitializeSpinLock(&StQueuedLock);
    ExInitializeFastMutex(&StFastMutex);
    KeInitializeGuardedMutex(&StGuardedMutex);
    ExInitializeResourceLite(&StResource);
    ExInitializePushLock(&StPushLock);

    StRunCounter("spinlock", StSpinLockWorker, 100000);
    StRunCounter("queued spinlock", StQueuedLockWorker, 100000);
    StRunCounter("fast mutex", StFastMutexWorker, 30000);
    StRunCounter("guarded mutex", StGuardedMutexWorker, 30000);
    StRunPair("resource", StResourceWorker);
    StRunPair("push lock", StPushLockWorker);

    ExDeleteResourceLite(&StResource);
}

/* AFFINITY *****************************************************************/

static
VOID
StAffinityWorker(
    _In_ ULONG Index)
{
    volatile ULONG Canary = 0xC0FE0000 + Index;
    ULONG Round, Target;

    for (Round = 0; Round < 2000 * StScale / StCpus; Round++)
    {
        for (Target = 0; Target < StCpus; Target++)
        {
            KeSetSystemAffinityThread(AFFINITY_MASK(Target));

            if (KeGetCurrentProcessorNumber() != Target)
                StFail("on cpu %lu instead of %lu\n", KeGetCurrentProcessorNumber(), Target);

            if (KeGetCurrentIrql() != PASSIVE_LEVEL)
                StFail("wrong irql %u\n", KeGetCurrentIrql());
        }

        if (Canary != 0xC0FE0000 + Index)
            StFail("stack got corrupted\n");
    }

    KeRevertToUserAffinityThread();
}

static
VOID
StAffinityTest(VOID)
{
    StRunThreads(StAffinityWorker, StCpus * 2, FALSE);
}

/* EVENTS AND PREEMPTION ****************************************************/

static KEVENT StRing[MAXIMUM_PROCESSORS];
static volatile ULONG64 StStamp[MAXIMUM_PROCESSORS];
static volatile ULONG64 StToken;
static volatile ULONG64 StMaxLatencyTicks;

static
VOID
StRingArrive(
    _In_ ULONG Slot)
{
    ULONG64 Latency, Max;
    NTSTATUS Status;
    LARGE_INTEGER Timeout;

    Timeout.QuadPart = -10000000LL * ST_FLAG_SECONDS * 3;
    Status = KeWaitForSingleObject(&StRing[Slot], Executive, KernelMode, FALSE, &Timeout);
    if (Status != STATUS_SUCCESS)
    {
        StFail("token never reached slot %lu (0x%lx)\n", Slot, Status);
        DbgBreakPoint();
    }

    Latency = __rdtsc() - StStamp[Slot];
    if ((LONG64)Latency < 0)
        Latency = 0;

    do
    {
        Max = StMaxLatencyTicks;
        if (Latency <= Max)
            break;
    } while (InterlockedCompareExchange64((PLONG64)&StMaxLatencyTicks, Latency, Max) != (LONG64)Max);
}

static
VOID
StRingSend(
    _In_ ULONG Slot)
{
    ULONG Next = (Slot + 1) % StCpus;

    StToken++;
    StStamp[Next] = __rdtsc();
    KeSetEvent(&StRing[Next], IO_NO_INCREMENT, FALSE);
}

static
VOID
StRingPass(
    _In_ ULONG Slot,
    _In_ ULONG Rounds)
{
    ULONG i;

    for (i = 0; i < Rounds; i++)
    {
        if (Slot == 0)
        {
            StRingSend(Slot);
            StRingArrive(Slot);
        }
        else
        {
            StRingArrive(Slot);
            StRingSend(Slot);
        }
    }
}

static
VOID
StRingWorker(
    _In_ ULONG Index)
{
    StRingPass(Index, 10000 * StScale);
}

static
VOID
StPreemptWorker(
    _In_ ULONG Index)
{
    if (Index < StCpus)
    {
        /* Keep the processor busy below the token threads */
        while (!StStop)
        {
            YieldProcessor();
        }
    }
    else
    {
        KeSetPriorityThread(KeGetCurrentThread(), HIGH_PRIORITY - 8);
        StRingPass(Index - StCpus, 2000 * StScale);

        if (InterlockedIncrement(&StFinished) == (LONG)StCpus)
            StStop = 1;
    }
}

static
VOID
StRingReset(VOID)
{
    ULONG i;

    for (i = 0; i < StCpus; i++)
        KeInitializeEvent(&StRing[i], SynchronizationEvent, FALSE);

    StToken = 0;
    StMaxLatencyTicks = 0;
}

static
VOID
StRingReport(
    _In_ ULONG Rounds)
{
    ULONG Mhz = KeGetCurrentPrcb()->MHz;

    if (StToken != (ULONG64)Rounds * StCpus)
        StFail("token count %I64u, expected %lu\n", StToken, Rounds * StCpus);

    DbgPrint("SMPTEST: %s: worst wake latency %I64u us\n",
             StName,
             StMaxLatencyTicks / (Mhz ? Mhz : 1000));
}

static
VOID
StEventTest(VOID)
{
    StRingReset();
    StRunThreads(StRingWorker, StCpus, TRUE);
    StRingReport(10000 * StScale);
}

static
VOID
StPreemptTest(VOID)
{
    StRingReset();
    StRunThreads(StPreemptWorker, StCpus * 2, TRUE);
    StRingReport(2000 * StScale);
}

/* APC **********************************************************************/

typedef struct _ST_APC
{
    KAPC Apc;
    volatile LONG Fired;
} ST_APC;

static
VOID
NTAPI
StApcRoutine(
    _In_ PKAPC Apc,
    _Inout_ PKNORMAL_ROUTINE *NormalRoutine,
    _Inout_ PVOID *NormalContext,
    _Inout_ PVOID *SystemArgument1,
    _Inout_ PVOID *SystemArgument2)
{
    ST_APC *Test = CONTAINING_RECORD(Apc, ST_APC, Apc);

    if (KeGetCurrentThread() != Apc->Thread)
        StFail("ran in the wrong thread\n");

    if (KeGetCurrentIrql() != APC_LEVEL)
        StFail("wrong irql %u\n", KeGetCurrentIrql());

    Test->Fired = 1;
}

static
VOID
StApcWorker(
    _In_ ULONG Index)
{
    PKTHREAD Target = StThreads[(Index + 1) % StCpus];
    ST_APC Test;
    ULONG i;

    for (i = 0; i < 20000 * StScale; i++)
    {
        Test.Fired = 0;
        KeInitializeApc(&Test.Apc,
                        Target,
                        OriginalApcEnvironment,
                        StApcRoutine,
                        NULL,
                        NULL,
                        KernelMode,
                        NULL);

        if (!KeInsertQueueApc(&Test.Apc, NULL, NULL, IO_NO_INCREMENT))
        {
            StFail("not queued\n");
            break;
        }

        if (!StWaitFlag(&Test.Fired))
        {
            StFail("apc from cpu %lu never ran\n", Index);
            DbgBreakPoint();
        }
    }

    StRendezvous();
}

static
VOID
StApcTest(VOID)
{
    StRunThreads(StApcWorker, StCpus, TRUE);
}

/* THREADS ******************************************************************/

static volatile LONG StChurned;

static
VOID
NTAPI
StChurnThread(
    _In_ PVOID Context)
{
    InterlockedIncrement(&StChurned);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
VOID
StChurnWorker(
    _In_ ULONG Index)
{
    LARGE_INTEGER Timeout;
    NTSTATUS Status;
    HANDLE Handle;
    ULONG i;

    Timeout.QuadPart = -10000000LL * ST_HANG_SECONDS;

    for (i = 0; i < 500 * StScale; i++)
    {
        Status = PsCreateSystemThread(&Handle,
                                      THREAD_ALL_ACCESS,
                                      NULL,
                                      NULL,
                                      NULL,
                                      StChurnThread,
                                      NULL);
        if (!NT_SUCCESS(Status))
        {
            StFail("cannot create thread: 0x%lx\n", Status);
            return;
        }

        Status = ZwWaitForSingleObject(Handle, FALSE, &Timeout);
        if (Status != STATUS_SUCCESS)
        {
            StFail("thread never ended: 0x%lx\n", Status);
            DbgBreakPoint();
        }

        ZwClose(Handle);
    }
}

static
VOID
StChurnTest(VOID)
{
    StChurned = 0;
    StRunThreads(StChurnWorker, StCpus, TRUE);
    if (StChurned != (LONG)(500 * StScale * StCpus))
        StFail("%ld threads ran\n", StChurned);
}

/* MEMORY *******************************************************************/

typedef struct _ST_BLOCK
{
    SLIST_ENTRY Entry;
    SIZE_T Size;
    POOL_TYPE Type;
    ULONG Seed;
} ST_BLOCK;

static DECLSPEC_ALIGN(16) SLIST_HEADER StBlocks;

static
VOID
StFillBlock(
    _Inout_ ST_BLOCK *Block,
    _In_ BOOLEAN Check)
{
    PUCHAR Data = (PUCHAR)(Block + 1);
    SIZE_T Count = Block->Size - sizeof(*Block);
    SIZE_T i;

    for (i = 0; i < Count; i += 64)
    {
        UCHAR Expected = (UCHAR)(Block->Seed + i / 64);

        if (!Check)
        {
            Data[i] = Expected;
        }
        else if (Data[i] != Expected)
        {
            StFail("block %p byte %Iu is %02x instead of %02x\n", Block, i, Data[i], Expected);
            return;
        }
    }
}

static
VOID
StFreeBlock(
    _In_ ST_BLOCK *Block)
{
    StFillBlock(Block, TRUE);
    ExFreePoolWithTag(Block, ST_TAG);
}

static
VOID
StPoolWorker(
    _In_ ULONG Index)
{
    ULONG Seed = 0x1234567 + Index * 77;
    PSLIST_ENTRY Entry;
    ST_BLOCK *Block;
    POOL_TYPE Type;
    SIZE_T Size;
    ULONG i, Random;

    for (i = 0; i < 20000 * StScale; i++)
    {
        Random = RtlRandomEx(&Seed);
        Size = sizeof(ST_BLOCK) + (Random % 16) * (Random % 701);
        Type = (Random & 0x10000) ? PagedPool : NonPagedPool;

        Block = ExAllocatePoolWithTag(Type, Size, ST_TAG);
        if (Block)
        {
            Block->Size = Size;
            Block->Type = Type;
            Block->Seed = Random;
            StFillBlock(Block, FALSE);
            InterlockedPushEntrySList(&StBlocks, &Block->Entry);
        }

        /* The block we get is mostly someone else's */
        Entry = InterlockedPopEntrySList(&StBlocks);
        if (Entry)
            StFreeBlock(CONTAINING_RECORD(Entry, ST_BLOCK, Entry));
    }
}

static
VOID
StPoolTest(VOID)
{
    PSLIST_ENTRY Entry;

    InitializeSListHead(&StBlocks);
    StRunThreads(StPoolWorker, StCpus, TRUE);

    while ((Entry = InterlockedPopEntrySList(&StBlocks)) != NULL)
    {
        StFreeBlock(CONTAINING_RECORD(Entry, ST_BLOCK, Entry));
    }
}

typedef struct _ST_ENTRY
{
    SLIST_ENTRY Entry;
    volatile LONG Owner;
} ST_ENTRY;

#define ST_SLIST_ENTRIES 64

static DECLSPEC_ALIGN(16) SLIST_HEADER StList;

static
VOID
StSListWorker(
    _In_ ULONG Index)
{
    PSLIST_ENTRY Entry;
    ST_ENTRY *Item;
    ULONG i;

    for (i = 0; i < 1000000 * StScale; i++)
    {
        Entry = InterlockedPopEntrySList(&StList);
        if (!Entry)
            continue;

        Item = CONTAINING_RECORD(Entry, ST_ENTRY, Entry);
        if (InterlockedExchange(&Item->Owner, (LONG)Index + 1) != 0)
            StFail("entry owned twice\n");

        YieldProcessor();

        if (InterlockedExchange(&Item->Owner, 0) != (LONG)Index + 1)
            StFail("entry changed its owner\n");

        InterlockedPushEntrySList(&StList, &Item->Entry);
    }
}

static
VOID
StSListTest(VOID)
{
    ST_ENTRY *Items;
    ULONG i, Count = 0;

    Items = ExAllocatePoolWithTag(NonPagedPool, sizeof(ST_ENTRY) * ST_SLIST_ENTRIES, ST_TAG);
    if (!Items)
    {
        StFail("no memory\n");
        return;
    }

    InitializeSListHead(&StList);
    for (i = 0; i < ST_SLIST_ENTRIES; i++)
    {
        Items[i].Owner = 0;
        InterlockedPushEntrySList(&StList, &Items[i].Entry);
    }

    StRunThreads(StSListWorker, StCpus, TRUE);

    while (InterlockedPopEntrySList(&StList))
    {
        Count++;
    }

    if (Count != ST_SLIST_ENTRIES)
        StFail("%lu entries left\n", Count);

    ExFreePoolWithTag(Items, ST_TAG);
}

/* REGISTRY *****************************************************************/

#define ST_REG_ROOT L"\\Registry\\Machine\\SYSTEM\\SmpTest"

static
HANDLE
StOpenRegKey(
    _In_ PCWSTR Path)
{
    OBJECT_ATTRIBUTES Attributes;
    UNICODE_STRING Name;
    HANDLE Handle;
    ULONG Disposition;
    NTSTATUS Status;

    RtlInitUnicodeString(&Name, Path);
    InitializeObjectAttributes(&Attributes,
                               &Name,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL,
                               NULL);

    Status = ZwCreateKey(&Handle,
                         KEY_ALL_ACCESS,
                         &Attributes,
                         0,
                         NULL,
                         REG_OPTION_VOLATILE,
                         &Disposition);
    if (!NT_SUCCESS(Status))
    {
        StFail("cannot create %S: 0x%lx\n", Path, Status);
        return NULL;
    }

    return Handle;
}

static
VOID
StRegistryWorker(
    _In_ ULONG Index)
{
    UCHAR Buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 1024];
    PKEY_VALUE_PARTIAL_INFORMATION Info = (PVOID)Buffer;
    UNICODE_STRING ValueName;
    WCHAR Path[80];
    HANDLE Handle;
    ULONG i, Length, Result, Bytes;
    UCHAR Pattern[1024];

    RtlInitUnicodeString(&ValueName, L"StTest");

    for (i = 0; i < 400 * StScale; i++)
    {
        _snwprintf(Path, RTL_NUMBER_OF(Path), ST_REG_ROOT L"\\Key%lu_%lu", Index, i & 15);

        Handle = StOpenRegKey(Path);
        if (!Handle)
            return;

        /* Different sizes keep the cell allocator and its bins busy */
        Bytes = 16 + (i * 37 + Index * 11) % (RTL_NUMBER_OF(Pattern) - 16);
        RtlFillMemory(Pattern, Bytes, (UCHAR)(i + Index));

        if (!NT_SUCCESS(ZwSetValueKey(Handle, &ValueName, 0, REG_BINARY, Pattern, Bytes)))
        {
            StFail("set value failed\n");
        }
        else if (!NT_SUCCESS(ZwQueryValueKey(Handle,
                                             &ValueName,
                                             KeyValuePartialInformation,
                                             Info,
                                             sizeof(Buffer),
                                             &Result)))
        {
            StFail("query value failed\n");
        }
        else
        {
            Length = Info->DataLength;
            if ((Length != Bytes) || (RtlCompareMemory(Info->Data, Pattern, Bytes) != Bytes))
                StFail("value of %S got damaged (%lu bytes, expected %lu)\n", Path, Length, Bytes);
        }

        ZwDeleteValueKey(Handle, &ValueName);

        /* A key that is left behind has to be reopened by the next round */
        if (i & 16)
            ZwDeleteKey(Handle);

        ZwClose(Handle);
    }
}

static
VOID
StRegistryTest(VOID)
{
    HANDLE Root;

    Root = StOpenRegKey(ST_REG_ROOT);
    if (!Root)
        return;

    StRunThreads(StRegistryWorker, StCpus, TRUE);

    ZwClose(Root);
}

/* TLB SHOOTDOWN ************************************************************/

#define ST_TLB_PAGES 8

static PMMPTE StTlbPte;
static volatile ULONG64 *StTlbVa;
static volatile ULONG64 StTlbEpoch;
static volatile ULONG64 *StTlbPage[ST_TLB_PAGES];
static PFN_NUMBER StTlbPfn[ST_TLB_PAGES];

static
VOID
StTlbWriter(VOID)
{
    MMPTE TempPte = ValidKernelPte;
    ULONG64 Sequence;
    ULONG Slot;

    for (Sequence = 1; Sequence <= 100000ULL * StScale; Sequence++)
    {
        Slot = (ULONG)(Sequence % ST_TLB_PAGES);
        *StTlbPage[Slot] = Sequence;

        TempPte.u.Hard.PageFrameNumber = StTlbPfn[Slot];
        InterlockedExchange64((PLONG64)&StTlbPte->u.Long, TempPte.u.Long);

        if ((Sequence % 32) == 0)
            KeFlushEntireTb(TRUE, TRUE);
        else
            KeInvalidateTlbEntry((PVOID)StTlbVa);

        if (*StTlbVa != Sequence)
            StFail("own mapping is stale at %I64u\n", Sequence);

        StTlbEpoch = Sequence;
    }

    StStop = 1;
}

static
VOID
StTlbWorker(
    _In_ ULONG Index)
{
    ULONG64 Epoch, Value;

    if (Index == 0)
    {
        StTlbWriter();
        return;
    }

    while (!StStop)
    {
        Epoch = StTlbEpoch;
        Value = *StTlbVa;

        if (Value < Epoch)
        {
            StFail("cpu %lu read generation %I64u after %I64u was flushed\n", Index, Value, Epoch);
            break;
        }
    }
}

static
VOID
StTlbTest(VOID)
{
    PVOID Backing[ST_TLB_PAGES];
    MMPTE TempPte = ValidKernelPte;
    ULONG i;

    if (StCpus < 2)
        return;

    for (i = 0; i < ST_TLB_PAGES; i++)
    {
        Backing[i] = ExAllocatePoolWithTag(NonPagedPool, PAGE_SIZE, ST_TAG);
        if (!Backing[i])
        {
            StFail("no memory\n");
            return;
        }

        StTlbPage[i] = Backing[i];
        StTlbPfn[i] = (PFN_NUMBER)(MmGetPhysicalAddress(Backing[i]).QuadPart >> PAGE_SHIFT);
        *StTlbPage[i] = 0;
    }

    StTlbPte = MiReserveSystemPtes(1, SystemPteSpace);
    if (!StTlbPte)
    {
        StFail("no system ptes\n");
        return;
    }

    StTlbVa = MiPteToAddress(StTlbPte);
    TempPte.u.Hard.PageFrameNumber = StTlbPfn[0];
    MI_WRITE_VALID_PTE(StTlbPte, TempPte);
    StTlbEpoch = 0;

    StRunThreads(StTlbWorker, StCpus, TRUE);

    MI_ERASE_PTE(StTlbPte);
    KeInvalidateTlbEntry((PVOID)StTlbVa);
    MiReleaseSystemPtes(StTlbPte, 1, SystemPteSpace);

    for (i = 0; i < ST_TLB_PAGES; i++)
        ExFreePoolWithTag(Backing[i], ST_TAG);
}

/* TIME AND BALANCE *********************************************************/

static
VOID
StDelayWorker(
    _In_ ULONG Index)
{
    LARGE_INTEGER Interval;
    ULONG64 Start, Elapsed;
    ULONG i, Milliseconds;

    for (i = 0; i < 40 * StScale; i++)
    {
        Milliseconds = 1 + (i + Index) % 16;
        Interval.QuadPart = -10000LL * Milliseconds;

        Start = KeQueryInterruptTime();
        KeDelayExecutionThread(KernelMode, FALSE, &Interval);
        Elapsed = KeQueryInterruptTime() - Start;

        /* The clock ticks at 15.6 ms */
        if (Elapsed + 200000 < Milliseconds * 10000ULL)
            StFail("delay of %lu ms took %I64u us\n", Milliseconds, Elapsed / 10);

        if (Elapsed > 10000000ULL * ST_FLAG_SECONDS)
            StFail("delay of %lu ms took %I64u ms\n", Milliseconds, Elapsed / 10000);
    }
}

static
VOID
StDelayTest(VOID)
{
    StRunThreads(StDelayWorker, StCpus, TRUE);
}

static volatile LONG64 StSeenCpus;

static
VOID
StBalanceWorker(
    _In_ ULONG Index)
{
    ULONG64 Deadline = KeQueryInterruptTime() + 5000000ULL * StScale;
    LONG64 Bit;

    while (KeQueryInterruptTime() < Deadline)
    {
        Bit = (LONG64)KeGetCurrentPrcb()->SetMember;
        if (!(StSeenCpus & Bit))
            InterlockedOr64(&StSeenCpus, Bit);

        YieldProcessor();
    }
}

static
VOID
StBalanceTest(VOID)
{
    StSeenCpus = 0;
    StRunThreads(StBalanceWorker, StCpus * 3, FALSE);

    if ((KAFFINITY)StSeenCpus != KeActiveProcessors)
        StFail("only ran on %p of %p\n", (PVOID)StSeenCpus, (PVOID)KeActiveProcessors);
}

/* ENTRY ********************************************************************/

static
VOID
StRunTest(
    _In_ PCSTR Name,
    _In_ VOID (*Test)(VOID))
{
    LONG Before = StFailures;
    ULONG64 Start = KeQueryInterruptTime();

    StName = Name;
    Test();

    DbgPrint("SMPTEST: %-10s %s, %I64u ms\n",
             Name,
             (StFailures == Before) ? "ok" : "FAILED",
             (KeQueryInterruptTime() - Start) / 10000);
}

VOID
KiRunSmpSelfTest(
    _In_ ULONG Scale)
{
    StCpus = (ULONG)KeNumberProcessors;
    StScale = Scale ? Scale : 1;
    StFailures = 0;

    DbgPrint("SMPTEST: start, %lu processors, scale %lu\n", StCpus, StScale);

    StRunTest("ipi", StIpiTest);
    StRunTest("dpc", StDpcTest);
    StRunTest("locks", StLockTest);
    StRunTest("affinity", StAffinityTest);
    StRunTest("events", StEventTest);
    StRunTest("preempt", StPreemptTest);
    StRunTest("apc", StApcTest);
    StRunTest("threads", StChurnTest);
    StRunTest("pool", StPoolTest);
    StRunTest("slist", StSListTest);
    StRunTest("registry", StRegistryTest);
    StRunTest("tlb", StTlbTest);
    StRunTest("delay", StDelayTest);
    StRunTest("balance", StBalanceTest);

    DbgPrint("SMPTEST: done, %ld failures\n", StFailures);
}

#endif /* DBG */
