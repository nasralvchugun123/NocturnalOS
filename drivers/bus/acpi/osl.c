/*******************************************************************************
*                                                                              *
* ACPI Component Architecture Operating System Layer (OSL) for ReactOS         *
*                                                                              *
*******************************************************************************/

#include "precomp.h"
#include <accommon.h>  /* AcpiGbl_FADT */

#include <arc/arc.h>
#include <reactos/drivers/acpi/acpi.h>
#include <pseh/pseh2.h>

#define NDEBUG
#include <debug.h>

#define TAG_ACPI_LOADER_RSDP_TABLE   'RpcA'

static PKINTERRUPT AcpiInterrupt;
static BOOLEAN AcpiInterruptHandlerRegistered = FALSE;
static ACPI_OSD_HANDLER AcpiIrqHandler = NULL;
static PVOID AcpiIrqContext = NULL;
static ULONG AcpiIrqNumber = 0;
/* TODO: Replace these local declarations with <ndk/kefuncs.h> once the
 * acpi.sys build context can consume the required NDK dependencies cleanly.
 */
extern NTSYSAPI PLOADER_PARAMETER_BLOCK KeLoaderBlock;
extern NTSYSAPI
PCONFIGURATION_COMPONENT_DATA
NTAPI
KeFindConfigurationNextEntry(
    _In_ PCONFIGURATION_COMPONENT_DATA Child,
    _In_ CONFIGURATION_CLASS Class,
    _In_ CONFIGURATION_TYPE Type,
    _In_opt_ PULONG ComponentKey,
    _Inout_ PCONFIGURATION_COMPONENT_DATA *NextLink);

static ACPI_TABLE_RSDP *AcpiLoaderRsdp = NULL;

static VOID OslEcamFree(VOID);

/* Kept mappings of memory-space registers, see AcpiOsReadMemory */
static KSPIN_LOCK OslMemMapLock;
static BOOLEAN OslMemMapLockReady;

/* AcpiOsExecute is called from the SCI handler at DIRQL too. Work goes through
 * a DPC to two threads: notify handlers may wait for GPE work, never the other way */
typedef struct _OSL_WORK
{
    SLIST_ENTRY Link;
    ACPI_OSD_EXEC_CALLBACK Function;
    PVOID Context;
    BOOLEAN Pooled;
} OSL_WORK, *POSL_WORK;

typedef struct _OSL_WORK_QUEUE
{
    SLIST_HEADER Pending;
    KEVENT Event;
    HANDLE Thread;
    HANDLE ThreadId;
} OSL_WORK_QUEUE, *POSL_WORK_QUEUE;

#define OSL_WORK_COUNT 64

static OSL_WORK OslWorkPool[OSL_WORK_COUNT];
static SLIST_HEADER OslWorkFree;
static OSL_WORK_QUEUE OslGpeQueue, OslNotifyQueue;
static KDPC OslWorkDpc;
static volatile LONG OslWorkActive;
static BOOLEAN OslWorkReady;

static
VOID
NTAPI
OslWorkThread(
    _In_ PVOID Parameter)
{
    POSL_WORK_QUEUE Queue = Parameter;
    PSLIST_ENTRY Entry, Ordered;
    POSL_WORK Work;
    ACPI_OSD_EXEC_CALLBACK Function;
    PVOID Context;

    Queue->ThreadId = PsGetCurrentThreadId();

    for (;;)
    {
        KeWaitForSingleObject(&Queue->Event, Executive, KernelMode, FALSE, NULL);

        /* The list comes out last in first, run it in the order it was queued */
        Entry = InterlockedFlushSList(&Queue->Pending);
        for (Ordered = NULL; Entry; )
        {
            PSLIST_ENTRY Next = Entry->Next;
            Entry->Next = Ordered;
            Ordered = Entry;
            Entry = Next;
        }

        while (Ordered)
        {
            Work = CONTAINING_RECORD(Ordered, OSL_WORK, Link);
            Ordered = Ordered->Next;

            Function = Work->Function;
            Context = Work->Context;
            if (Work->Pooled)
                InterlockedPushEntrySList(&OslWorkFree, &Work->Link);
            else
                ExFreePoolWithTag(Work, 'kwcA');

            Function(Context);
            InterlockedDecrement(&OslWorkActive);
        }
    }
}

static
VOID
NTAPI
OslWorkDpcRoutine(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    if (ExQueryDepthSList(&OslGpeQueue.Pending))
        KeSetEvent(&OslGpeQueue.Event, IO_NO_INCREMENT, FALSE);
    if (ExQueryDepthSList(&OslNotifyQueue.Pending))
        KeSetEvent(&OslNotifyQueue.Event, IO_NO_INCREMENT, FALSE);
}

static
VOID
OslStartWorkQueue(
    _Out_ POSL_WORK_QUEUE Queue)
{
    OBJECT_ATTRIBUTES ObjectAttributes;

    InitializeSListHead(&Queue->Pending);
    KeInitializeEvent(&Queue->Event, SynchronizationEvent, FALSE);

    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(PsCreateSystemThread(&Queue->Thread, THREAD_ALL_ACCESS, &ObjectAttributes,
                                        NULL, NULL, OslWorkThread, Queue)))
    {
        ZwClose(Queue->Thread);
    }
}

static
VOID
OslInitializeWork(VOID)
{
    ULONG i;

    InitializeSListHead(&OslWorkFree);
    for (i = 0; i < OSL_WORK_COUNT; i++)
    {
        OslWorkPool[i].Pooled = TRUE;
        InterlockedPushEntrySList(&OslWorkFree, &OslWorkPool[i].Link);
    }

    KeInitializeDpc(&OslWorkDpc, OslWorkDpcRoutine, NULL);
    OslStartWorkQueue(&OslGpeQueue);
    OslStartWorkQueue(&OslNotifyQueue);
    OslWorkReady = TRUE;
}

static
UCHAR
AcpiChecksumBuffer(
    _In_reads_bytes_(Length) const UCHAR *Buffer,
    _In_ ULONG Length)
{
    ULONG Index;
    UCHAR Sum;

    Sum = 0;
    for (Index = 0; Index < Length; ++Index)
        Sum = (UCHAR)(Sum + Buffer[Index]);

    return (UCHAR)(0 - Sum);
}

static
PACPI_BIOS_MULTI_NODE
AcpiGetLoaderAcpiBiosNode(VOID)
{
    PCONFIGURATION_COMPONENT_DATA ComponentEntry = NULL;
    PCONFIGURATION_COMPONENT_DATA Next = NULL;
    PCM_PARTIAL_RESOURCE_LIST ResourceList;

    if (!KeLoaderBlock || !KeLoaderBlock->ConfigurationRoot)
        return NULL;

    ComponentEntry = KeFindConfigurationNextEntry(KeLoaderBlock->ConfigurationRoot,
                                                  AdapterClass,
                                                  MultiFunctionAdapter,
                                                  NULL,
                                                  &Next);
    while (ComponentEntry)
    {
        if ((ComponentEntry->ComponentEntry.Identifier != NULL) &&
            !_stricmp(ComponentEntry->ComponentEntry.Identifier, "ACPI BIOS"))
        {
            break;
        }

        Next = ComponentEntry;
        ComponentEntry = KeFindConfigurationNextEntry(KeLoaderBlock->ConfigurationRoot,
                                                      AdapterClass,
                                                      MultiFunctionAdapter,
                                                      NULL,
                                                      &Next);
    }

    if (!ComponentEntry)
        return NULL;

    ResourceList = ComponentEntry->ConfigurationData;
    if (!ResourceList ||
        (ComponentEntry->ComponentEntry.ConfigurationDataLength <
         FIELD_OFFSET(CM_PARTIAL_RESOURCE_LIST, PartialDescriptors[1]) +
         FIELD_OFFSET(ACPI_BIOS_MULTI_NODE, E820Entry)) ||
        (ResourceList->Count < 1) ||
        (ResourceList->PartialDescriptors[0].Type != CmResourceTypeDeviceSpecific))
    {
        DPRINT1("Loader ACPI BIOS node is missing valid device-specific data\n");
        return NULL;
    }

    return (PACPI_BIOS_MULTI_NODE)(ResourceList + 1);
}

static
ACPI_PHYSICAL_ADDRESS
AcpiBuildLoaderRootPointer(VOID)
{
    PACPI_BIOS_MULTI_NODE NodeData;
    ACPI_TABLE_HEADER *RootTable = NULL;
    PHYSICAL_ADDRESS PhysicalAddress;

    if (AcpiLoaderRsdp != NULL)
    {
        PhysicalAddress = MmGetPhysicalAddress(AcpiLoaderRsdp);
        return (ACPI_PHYSICAL_ADDRESS)PhysicalAddress.QuadPart;
    }

    NodeData = AcpiGetLoaderAcpiBiosNode();
    if (!NodeData || (NodeData->RsdtAddress.QuadPart == 0))
        goto Failure;

    RootTable = MmMapIoSpace(NodeData->RsdtAddress, sizeof(*RootTable), MmNonCached);
    if (!RootTable)
    {
        DPRINT1("Unable to map loader ACPI root table at 0x%I64x\n",
                NodeData->RsdtAddress.QuadPart);
        goto Failure;
    }

    AcpiLoaderRsdp = ExAllocatePoolZero(NonPagedPool,
                                        sizeof(*AcpiLoaderRsdp),
                                        TAG_ACPI_LOADER_RSDP_TABLE);
    if (!AcpiLoaderRsdp)
    {
        DPRINT1("Unable to allocate synthetic RSDP for loader ACPI tables\n");
        goto Failure;
    }

    RtlCopyMemory(AcpiLoaderRsdp->Signature,
                  ACPI_SIG_RSDP,
                  sizeof(AcpiLoaderRsdp->Signature));
    RtlCopyMemory(AcpiLoaderRsdp->OemId, "ROS   ", sizeof(AcpiLoaderRsdp->OemId));

    if (RtlEqualMemory(RootTable->Signature, ACPI_SIG_XSDT, ACPI_NAMESEG_SIZE))
    {
        AcpiLoaderRsdp->Revision = 2;
        AcpiLoaderRsdp->Length = sizeof(*AcpiLoaderRsdp);
        AcpiLoaderRsdp->XsdtPhysicalAddress = NodeData->RsdtAddress.QuadPart;
    }
    else if (RtlEqualMemory(RootTable->Signature, ACPI_SIG_RSDT, ACPI_NAMESEG_SIZE))
    {
        if (NodeData->RsdtAddress.QuadPart > MAXULONG)
        {
            DPRINT1("Loader RSDT address does not fit in 32 bits: 0x%I64x\n",
                    NodeData->RsdtAddress.QuadPart);
            goto Failure;
        }

        AcpiLoaderRsdp->Revision = 0;
        AcpiLoaderRsdp->RsdtPhysicalAddress = NodeData->RsdtAddress.LowPart;
    }
    else
    {
        DPRINT1("Loader ACPI root table has unexpected signature '%.4s'\n",
                RootTable->Signature);
        goto Failure;
    }

    AcpiLoaderRsdp->Checksum = AcpiChecksumBuffer((const UCHAR *)AcpiLoaderRsdp,
                                                  ACPI_RSDP_CHECKSUM_LENGTH);
    if (AcpiLoaderRsdp->Revision >= 2)
    {
        AcpiLoaderRsdp->ExtendedChecksum =
            AcpiChecksumBuffer((const UCHAR *)AcpiLoaderRsdp,
                               sizeof(*AcpiLoaderRsdp));
    }

    MmUnmapIoSpace(RootTable, sizeof(*RootTable));
    PhysicalAddress = MmGetPhysicalAddress(AcpiLoaderRsdp);
    return (ACPI_PHYSICAL_ADDRESS)PhysicalAddress.QuadPart;

Failure:
    if (AcpiLoaderRsdp)
    {
        ExFreePoolWithTag(AcpiLoaderRsdp, TAG_ACPI_LOADER_RSDP_TABLE);
        AcpiLoaderRsdp = NULL;
    }
    if (RootTable)
        MmUnmapIoSpace(RootTable, sizeof(*RootTable));
    return 0;
}

ACPI_STATUS
AcpiOsInitialize (void)
{
    DPRINT("AcpiOsInitialize called\n");

#ifndef NDEBUG
    /* Verboseness level of the acpica core */
    AcpiDbgLevel = 0x00FFFFFF;
    AcpiDbgLayer = 0xFFFFFFFF;
#endif

    (VOID)AcpiBuildLoaderRootPointer();

    if (!OslMemMapLockReady)
    {
        KeInitializeSpinLock(&OslMemMapLock);
        OslMemMapLockReady = TRUE;
    }

    if (!OslWorkReady)
        OslInitializeWork();

    return AE_OK;
}

ACPI_STATUS
AcpiOsTerminate(void)
{
    DPRINT("AcpiOsTerminate() called\n");

    OslEcamFree();

    /* Release the synthetic RSDP built from the loader-provided ACPI tables.
     * ACPICA has already torn down its table mappings (AcpiUtSubsystemShutdown)
     * by the time it calls us, so nothing references this buffer anymore. */
    if (AcpiLoaderRsdp != NULL)
    {
        ExFreePoolWithTag(AcpiLoaderRsdp, TAG_ACPI_LOADER_RSDP_TABLE);
        AcpiLoaderRsdp = NULL;
    }

    return AE_OK;
}

ACPI_PHYSICAL_ADDRESS
AcpiOsGetRootPointer (
    void)
{
    ACPI_PHYSICAL_ADDRESS pa = 0;
    PHYSICAL_ADDRESS PhysicalAddress;

    DPRINT("AcpiOsGetRootPointer\n");

    if (AcpiLoaderRsdp != NULL)
    {
        PhysicalAddress = MmGetPhysicalAddress(AcpiLoaderRsdp);
        return (ACPI_PHYSICAL_ADDRESS)PhysicalAddress.QuadPart;
    }

    AcpiFindRootPointer(&pa);
    return pa;
}

ACPI_STATUS
AcpiOsPredefinedOverride(
    const ACPI_PREDEFINED_NAMES *PredefinedObject,
    ACPI_STRING                 *NewValue)
{
    if (!PredefinedObject || !NewValue)
    {
        DPRINT1("Invalid parameter\n");
        return AE_BAD_PARAMETER;
    }

    /* No override */
    *NewValue = NULL;

    return AE_OK;
}

ACPI_STATUS
AcpiOsTableOverride(
    ACPI_TABLE_HEADER *ExistingTable,
    ACPI_TABLE_HEADER **NewTable)
{
    if (!ExistingTable || !NewTable)
    {
        DPRINT1("Invalid parameter\n");
        return AE_BAD_PARAMETER;
    }

    /* No override */
    *NewTable = NULL;

    return AE_OK;
}

ACPI_STATUS
AcpiOsPhysicalTableOverride(
    ACPI_TABLE_HEADER       *ExistingTable,
    ACPI_PHYSICAL_ADDRESS   *NewAddress,
    UINT32                  *NewTableLength)
{
    if (!ExistingTable || !NewAddress || !NewTableLength)
    {
        DPRINT1("Invalid parameter\n");
        return AE_BAD_PARAMETER;
    }

    /* No override */
    *NewAddress     = 0;
    *NewTableLength = 0;

    return AE_OK;
}

void *
AcpiOsMapMemory (
    ACPI_PHYSICAL_ADDRESS   phys,
    ACPI_SIZE               length)
{
    PHYSICAL_ADDRESS Address;
    PVOID Ptr;

    DPRINT("AcpiOsMapMemory(phys 0x%p  size 0x%X)\n", phys, length);

    Address.QuadPart = (ULONGLONG)phys;
    Ptr = MmMapIoSpace(Address, length, MmNonCached);
    if (!Ptr)
    {
        DPRINT1("Mapping failed\n");
    }

    return Ptr;
}

void
AcpiOsUnmapMemory (
    void                    *virt,
    ACPI_SIZE               length)
{
    DPRINT("AcpiOsMapMemory(phys 0x%p  size 0x%X)\n", virt, length);

    ASSERT(virt);

    MmUnmapIoSpace(virt, length);
}

ACPI_STATUS
AcpiOsGetPhysicalAddress(
    void *LogicalAddress,
    ACPI_PHYSICAL_ADDRESS *PhysicalAddress)
{
    PHYSICAL_ADDRESS PhysAddr;

    if (!LogicalAddress || !PhysicalAddress)
    {
        DPRINT1("Bad parameter\n");
        return AE_BAD_PARAMETER;
    }

    PhysAddr = MmGetPhysicalAddress(LogicalAddress);

    *PhysicalAddress = (ACPI_PHYSICAL_ADDRESS)PhysAddr.QuadPart;

    return AE_OK;
}

void *
AcpiOsAllocate (ACPI_SIZE size)
{
    DPRINT("AcpiOsAllocate size %d\n",size);
    return ExAllocatePoolWithTag(NonPagedPool, size, 'ipcA');
}

void
AcpiOsFree(void *ptr)
{
    if (!ptr)
        DPRINT1("Attempt to free null pointer!!!\n");
    ExFreePoolWithTag(ptr, 'ipcA');
}

BOOLEAN
AcpiOsReadable(
    void *Memory,
    ACPI_SIZE Length)
{
    BOOLEAN Ret = FALSE;

    _SEH2_TRY
    {
        ProbeForRead(Memory, Length, sizeof(UCHAR));
        Ret = TRUE;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Ret = FALSE;
    }
    _SEH2_END;

    return Ret;
}

BOOLEAN
AcpiOsWritable(
    void *Memory,
    ACPI_SIZE Length)
{
    BOOLEAN Ret = FALSE;

    _SEH2_TRY
    {
        ProbeForWrite(Memory, Length, sizeof(UCHAR));
        Ret = TRUE;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Ret = FALSE;
    }
    _SEH2_END;

    return Ret;
}

ACPI_THREAD_ID
AcpiOsGetThreadId (void)
{
    /* Thread ID must be non-zero */
    return (ULONG_PTR)PsGetCurrentThreadId() + 1;
}

ACPI_STATUS
AcpiOsExecute (
    ACPI_EXECUTE_TYPE       Type,
    ACPI_OSD_EXEC_CALLBACK  Function,
    void                    *Context)
{
    POSL_WORK Work;

    DPRINT("AcpiOsExecute\n");

    if (!OslWorkReady || !Function)
        return AE_ERROR;

    Work = (POSL_WORK)InterlockedPopEntrySList(&OslWorkFree);
    if (!Work)
    {
        /* Pool memory cannot be had above DISPATCH_LEVEL */
        if (KeGetCurrentIrql() > DISPATCH_LEVEL)
            return AE_NO_MEMORY;

        Work = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Work), 'kwcA');
        if (!Work)
            return AE_NO_MEMORY;
        Work->Pooled = FALSE;
    }

    Work->Function = Function;
    Work->Context = Context;
    InterlockedIncrement(&OslWorkActive);

    InterlockedPushEntrySList((Type == OSL_NOTIFY_HANDLER) ? &OslNotifyQueue.Pending : &OslGpeQueue.Pending,
                              &Work->Link);
    KeInsertQueueDpc(&OslWorkDpc, NULL, NULL);

    return AE_OK;
}

void
AcpiOsSleep (UINT64 milliseconds)
{
    LARGE_INTEGER Interval;

    DPRINT("AcpiOsSleep %d\n", milliseconds);

    if (KeGetCurrentIrql() > APC_LEVEL)
    {
        KeStallExecutionProcessor(milliseconds*1000);
        return;
    }

    /* The clock tick would stretch very short sleeps too much, so wait them out
     * but let other threads have the processor meanwhile */
    if (milliseconds < 5)
    {
        LARGE_INTEGER Start, Frequency;
        LONGLONG Wait;

        Start = KeQueryPerformanceCounter(&Frequency);
        Wait = (LONGLONG)(Frequency.QuadPart * milliseconds / 1000);
        Interval.QuadPart = 0;
        while (KeQueryPerformanceCounter(NULL).QuadPart - Start.QuadPart < Wait)
        {
            KeDelayExecutionThread(KernelMode, FALSE, &Interval);
        }
        return;
    }

    /* A busy wait here holds a whole work queue while AML sleeps */
    Interval.QuadPart = -(LONGLONG)milliseconds * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

void
AcpiOsStall (UINT32 microseconds)
{
    DPRINT("AcpiOsStall %d\n",microseconds);
    KeStallExecutionProcessor(microseconds);
}

/*
 * ACPICA mutexes are binary semaphores, as on Linux. A fast mutex raises to
 * APC_LEVEL and wants its releases in reverse order on the same thread, but
 * the interpreter releases AML mutexes and its own lock in any order: the
 * first early release dropped the IRQL under the next one (EC _Qxx on Caps
 * Lock, Lenovo V14 G4).
 */
ACPI_STATUS
AcpiOsCreateMutex(
    ACPI_MUTEX *OutHandle)
{
    PKEVENT Mutex;

    if (!OutHandle)
    {
        DPRINT1("Bad parameter\n");
        return AE_BAD_PARAMETER;
    }

    Mutex = ExAllocatePoolWithTag(NonPagedPool, sizeof(KEVENT), 'LpcA');
    if (!Mutex) return AE_NO_MEMORY;

    /* Signaled means free */
    KeInitializeEvent(Mutex, SynchronizationEvent, TRUE);

    *OutHandle = (ACPI_MUTEX)Mutex;

    return AE_OK;
}

void
AcpiOsDeleteMutex(
    ACPI_MUTEX Handle)
{
    if (!Handle)
    {
        DPRINT1("Bad parameter\n");
        return;
    }

    ExFreePoolWithTag(Handle, 'LpcA');
}

ACPI_STATUS
AcpiOsAcquireMutex(
    ACPI_MUTEX Handle,
    UINT16 Timeout)
{
    LARGE_INTEGER Wait, Zero = {{0}};
    NTSTATUS Status;
    ULONG Spins;

    if (!Handle)
    {
        DPRINT1("Bad parameter\n");
        return AE_BAD_PARAMETER;
    }

    if (Timeout == ACPI_DO_NOT_WAIT)
    {
        Status = KeWaitForSingleObject(Handle, Executive, KernelMode, FALSE, &Zero);
        return (Status == STATUS_SUCCESS) ? AE_OK : AE_TIME;
    }

    /* Nobody can block at DISPATCH_LEVEL: spin out the timeout instead, a
     * second at most since the owner may need this very processor */
    if (KeGetCurrentIrql() >= DISPATCH_LEVEL)
    {
        ULONG MaxSpins = (Timeout == ACPI_WAIT_FOREVER) ? 100000 : min(Timeout * 100UL, 100000UL);

        for (Spins = 0; Spins < MaxSpins; Spins++)
        {
            if (KeWaitForSingleObject(Handle, Executive, KernelMode, FALSE, &Zero) == STATUS_SUCCESS)
                return AE_OK;
            KeStallExecutionProcessor(10);
        }
        return AE_TIME;
    }

    if (Timeout == ACPI_WAIT_FOREVER)
    {
        Status = KeWaitForSingleObject(Handle, Executive, KernelMode, FALSE, NULL);
    }
    else
    {
        Wait.QuadPart = -(LONGLONG)Timeout * 10000;
        Status = KeWaitForSingleObject(Handle, Executive, KernelMode, FALSE, &Wait);
    }

    return (Status == STATUS_SUCCESS) ? AE_OK : AE_TIME;
}

void
AcpiOsReleaseMutex(
    ACPI_MUTEX Handle)
{
    if (!Handle)
    {
        DPRINT1("Bad parameter\n");
        return;
    }

    KeSetEvent((PKEVENT)Handle, IO_NO_INCREMENT, FALSE);
}

typedef struct _ACPI_SEM {
    UINT32 CurrentUnits;
    KEVENT Event;
    KSPIN_LOCK Lock;
} ACPI_SEM, *PACPI_SEM;

ACPI_STATUS
AcpiOsCreateSemaphore(
    UINT32 MaxUnits,
    UINT32 InitialUnits,
    ACPI_SEMAPHORE *OutHandle)
{
    PACPI_SEM Sem;

    if (!OutHandle)
    {
        DPRINT1("Bad parameter\n");
        return AE_BAD_PARAMETER;
    }

    Sem = ExAllocatePoolWithTag(NonPagedPool, sizeof(ACPI_SEM), 'LpcA');
    if (!Sem) return AE_NO_MEMORY;

    Sem->CurrentUnits = InitialUnits;
    KeInitializeEvent(&Sem->Event, SynchronizationEvent, Sem->CurrentUnits != 0);
    KeInitializeSpinLock(&Sem->Lock);

    *OutHandle = (ACPI_SEMAPHORE)Sem;

    return AE_OK;
}

ACPI_STATUS
AcpiOsDeleteSemaphore(
    ACPI_SEMAPHORE Handle)
{
    if (!Handle)
    {
        DPRINT1("Bad parameter\n");
        return AE_BAD_PARAMETER;
    }

    ExFreePoolWithTag(Handle, 'LpcA');

    return AE_OK;
}

ACPI_STATUS
AcpiOsWaitSemaphore(
    ACPI_SEMAPHORE Handle,
    UINT32 Units,
    UINT16 Timeout)
{
    PACPI_SEM Sem = Handle;
    KIRQL OldIrql;
    LARGE_INTEGER Wait;
    ULONGLONG Deadline = 0;
    BOOLEAN CanBlock;
    NTSTATUS Status;

    if (!Handle)
    {
        DPRINT1("Bad parameter\n");
        return AE_BAD_PARAMETER;
    }

    /* Nobody can block at DISPATCH_LEVEL: poll out the timeout instead, a
     * second at most, as AcpiOsAcquireMutex does */
    CanBlock = (KeGetCurrentIrql() < DISPATCH_LEVEL);
    if (Timeout != ACPI_DO_NOT_WAIT)
    {
        ULONG Ms = (Timeout == ACPI_WAIT_FOREVER) ? (CanBlock ? 0 : 1000) : (CanBlock ? Timeout : min(Timeout, 1000));
        if (Ms)
            Deadline = KeQueryInterruptTime() + (ULONGLONG)Ms * 10000;
    }

    KeAcquireSpinLock(&Sem->Lock, &OldIrql);

    /* Make sure we can wait if we have fewer units than we need */
    if ((Timeout == ACPI_DO_NOT_WAIT) && (Sem->CurrentUnits < Units))
    {
        /* We can't so we must bail now */
        KeReleaseSpinLock(&Sem->Lock, OldIrql);
        return AE_TIME;
    }

    /* Wait until we get enough units or the time is up. Wait(Event, 0x10)
     * in EC or thermal AML counts on coming back with a timeout */
    while (Sem->CurrentUnits < Units)
    {
        KeReleaseSpinLock(&Sem->Lock, OldIrql);

        if (!CanBlock)
        {
            if (KeQueryInterruptTime() >= Deadline)
                return AE_TIME;
            KeStallExecutionProcessor(10);
        }
        else if (!Deadline)
        {
            KeWaitForSingleObject(&Sem->Event, Executive, KernelMode, FALSE, NULL);
        }
        else
        {
            ULONGLONG Now = KeQueryInterruptTime();

            if (Now >= Deadline)
                return AE_TIME;

            Wait.QuadPart = -(LONGLONG)(Deadline - Now);
            Status = KeWaitForSingleObject(&Sem->Event, Executive, KernelMode, FALSE, &Wait);
            if (Status == STATUS_TIMEOUT)
            {
                /* Last look: units may have come in right at the deadline */
                KeAcquireSpinLock(&Sem->Lock, &OldIrql);
                if (Sem->CurrentUnits >= Units)
                    break;
                KeReleaseSpinLock(&Sem->Lock, OldIrql);
                return AE_TIME;
            }
        }

        KeAcquireSpinLock(&Sem->Lock, &OldIrql);
    }

    Sem->CurrentUnits -= Units;

    if (Sem->CurrentUnits != 0) KeSetEvent(&Sem->Event, IO_NO_INCREMENT, FALSE);

    KeReleaseSpinLock(&Sem->Lock, OldIrql);

    return AE_OK;
}

ACPI_STATUS
AcpiOsSignalSemaphore(
    ACPI_SEMAPHORE Handle,
    UINT32 Units)
{
    PACPI_SEM Sem = Handle;
    KIRQL OldIrql;

    if (!Handle)
    {
        DPRINT1("Bad parameter\n");
        return AE_BAD_PARAMETER;
    }

    KeAcquireSpinLock(&Sem->Lock, &OldIrql);

    Sem->CurrentUnits += Units;
    KeSetEvent(&Sem->Event, IO_NO_INCREMENT, FALSE);

    KeReleaseSpinLock(&Sem->Lock, OldIrql);

    return AE_OK;
}

ACPI_STATUS
AcpiOsCreateLock(
    ACPI_SPINLOCK *OutHandle)
{
    PKSPIN_LOCK SpinLock;

    if (!OutHandle)
    {
        DPRINT1("Bad parameter\n");
        return AE_BAD_PARAMETER;
    }

    SpinLock = ExAllocatePoolWithTag(NonPagedPool, sizeof(KSPIN_LOCK), 'LpcA');
    if (!SpinLock) return AE_NO_MEMORY;

    KeInitializeSpinLock(SpinLock);

    *OutHandle = (ACPI_SPINLOCK)SpinLock;

    return AE_OK;
}

void
AcpiOsDeleteLock(
    ACPI_SPINLOCK Handle)
{
    if (!Handle)
    {
        DPRINT1("Bad parameter\n");
        return;
    }

    ExFreePoolWithTag(Handle, 'LpcA');
}

ACPI_CPU_FLAGS
AcpiOsAcquireLock(
    ACPI_SPINLOCK Handle)
{
    KIRQL OldIrql;

    if ((OldIrql = KeGetCurrentIrql()) >= DISPATCH_LEVEL)
    {
        KeAcquireSpinLockAtDpcLevel((PKSPIN_LOCK)Handle);
    }
    else
    {
        KeAcquireSpinLock((PKSPIN_LOCK)Handle, &OldIrql);
    }

    return (ACPI_CPU_FLAGS)OldIrql;
}

void
AcpiOsReleaseLock(
    ACPI_SPINLOCK Handle,
    ACPI_CPU_FLAGS Flags)
{
    KIRQL OldIrql = (KIRQL)Flags;

    if (OldIrql >= DISPATCH_LEVEL)
    {
        KeReleaseSpinLockFromDpcLevel((PKSPIN_LOCK)Handle);
    }
    else
    {
        KeReleaseSpinLock((PKSPIN_LOCK)Handle, OldIrql);
    }
}

BOOLEAN NTAPI
OslIsrStub(
  PKINTERRUPT Interrupt,
  PVOID ServiceContext)
{
  INT32 Status;

  Status = (*AcpiIrqHandler)(AcpiIrqContext);

  if (Status == ACPI_INTERRUPT_HANDLED)
    return TRUE;
  else
    return FALSE;
}

UINT32
AcpiOsInstallInterruptHandler (
    UINT32                  InterruptNumber,
    ACPI_OSD_HANDLER        ServiceRoutine,
    void                    *Context)
{
    ULONG Vector;
    KIRQL DIrql;
    KAFFINITY Affinity;
    NTSTATUS Status;

    if (AcpiInterruptHandlerRegistered)
    {
        DPRINT1("Reregister interrupt attempt failed\n");
        return AE_ALREADY_EXISTS;
    }

    if (!ServiceRoutine)
    {
        DPRINT1("Bad parameter\n");
        return AE_BAD_PARAMETER;
    }

    DPRINT("AcpiOsInstallInterruptHandler()\n");
    Vector = HalGetInterruptVector(
        Internal,
        0,
        InterruptNumber,
        InterruptNumber,
        &DIrql,
        &Affinity);

    AcpiIrqNumber = InterruptNumber;
    AcpiIrqHandler = ServiceRoutine;
    AcpiIrqContext = Context;
    AcpiInterruptHandlerRegistered = TRUE;

    Status = IoConnectInterrupt(
        &AcpiInterrupt,
        OslIsrStub,
        NULL,
        NULL,
        Vector,
        DIrql,
        DIrql,
        LevelSensitive,
        TRUE,
        Affinity,
        FALSE);

    if (!NT_SUCCESS(Status))
    {
        DPRINT("Could not connect to interrupt %d\n", Vector);
        return AE_ERROR;
    }
    return AE_OK;
}

ACPI_STATUS
AcpiOsRemoveInterruptHandler (
    UINT32                  InterruptNumber,
    ACPI_OSD_HANDLER        ServiceRoutine)
{
    DPRINT("AcpiOsRemoveInterruptHandler()\n");

    if (!ServiceRoutine)
    {
        DPRINT1("Bad parameter\n");
        return AE_BAD_PARAMETER;
    }

    if (AcpiInterruptHandlerRegistered)
    {
        IoDisconnectInterrupt(AcpiInterrupt);
        AcpiInterrupt = NULL;
        AcpiInterruptHandlerRegistered = FALSE;
    }
    else
    {
        DPRINT1("Trying to remove non-existing interrupt handler\n");
        return AE_NOT_EXIST;
    }

    return AE_OK;
}

/*
 * Registers in SystemMemory (FADT/GAS: PM1 and GPE blocks on HW-reduced
 * machines, the reset register, sleep control) come here by physical
 * address. They are read from the SCI handler too, where nothing can be
 * mapped, so mappings are kept; OslPremapFadtRegisters maps the FADT ones
 * before the SCI is connected.
 */
typedef struct _OSL_MEM_MAP
{
    ULONGLONG Page;     /* Physical address of the first page */
    ULONG Size;         /* Bytes mapped */
    PUCHAR Va;
} OSL_MEM_MAP;

#define OSL_MEM_MAP_COUNT 32

static OSL_MEM_MAP OslMemMap[OSL_MEM_MAP_COUNT];
static volatile LONG OslMemMapCount;

static
PUCHAR
OslFindMapping(
    _In_ ULONGLONG Address,
    _In_ ULONG Bytes)
{
    LONG i, Count = OslMemMapCount;

    KeMemoryBarrier();
    for (i = 0; i < Count; i++)
    {
        if (Address >= OslMemMap[i].Page &&
            Address + Bytes <= OslMemMap[i].Page + OslMemMap[i].Size)
        {
            return OslMemMap[i].Va + (ULONG_PTR)(Address - OslMemMap[i].Page);
        }
    }
    return NULL;
}

/* Returns the virtual address; *Transient says it must be unmapped after use */
static
PUCHAR
OslMapRegister(
    _In_ ULONGLONG Address,
    _In_ ULONG Bytes,
    _Out_ PBOOLEAN Transient)
{
    PHYSICAL_ADDRESS Pa;
    ULONGLONG Page;
    ULONG Size;
    PUCHAR Va, Found;
    KIRQL OldIrql;

    *Transient = FALSE;

    Va = OslFindMapping(Address, Bytes);
    if (Va)
        return Va;

    if (KeGetCurrentIrql() > DISPATCH_LEVEL)
        return NULL;

    Page = Address & ~(ULONGLONG)(PAGE_SIZE - 1);
    Size = (ULONG)ROUND_TO_PAGES((Address - Page) + Bytes);
    Pa.QuadPart = (LONGLONG)Page;
    Va = MmMapIoSpace(Pa, Size, MmNonCached);
    if (!Va)
        return NULL;

    if (!OslMemMapLockReady)
    {
        /* Not set up yet (before AcpiOsInitialize): just this access */
        *Transient = TRUE;
        return Va + (ULONG_PTR)(Address - Page);
    }

    KeAcquireSpinLock(&OslMemMapLock, &OldIrql);
    Found = OslFindMapping(Address, Bytes);
    if (!Found && OslMemMapCount < OSL_MEM_MAP_COUNT)
    {
        OslMemMap[OslMemMapCount].Page = Page;
        OslMemMap[OslMemMapCount].Size = Size;
        OslMemMap[OslMemMapCount].Va = Va;
        KeMemoryBarrier();
        InterlockedIncrement(&OslMemMapCount);
        KeReleaseSpinLock(&OslMemMapLock, OldIrql);
        return Va + (ULONG_PTR)(Address - Page);
    }
    KeReleaseSpinLock(&OslMemMapLock, OldIrql);

    if (Found)
    {
        MmUnmapIoSpace(Va, Size);
        return Found;
    }

    /* The table is full: map for this one access */
    *Transient = TRUE;
    return Va + (ULONG_PTR)(Address - Page);
}

static
VOID
OslUnmapTransient(
    _In_ PUCHAR Va,
    _In_ ULONG Bytes)
{
    PUCHAR Base = (PUCHAR)((ULONG_PTR)Va & ~(ULONG_PTR)(PAGE_SIZE - 1));

    MmUnmapIoSpace(Base, (ULONG)ROUND_TO_PAGES((Va - Base) + Bytes));
}

static
VOID
OslPremapRegister(
    _In_ ACPI_GENERIC_ADDRESS *Reg,
    _In_ ULONG Bytes)
{
    BOOLEAN Transient;
    PUCHAR Va;

    if (Reg->SpaceId != ACPI_ADR_SPACE_SYSTEM_MEMORY || !Reg->Address)
        return;

    if (!Bytes)
        Bytes = max(Reg->BitWidth / 8, 1);

    Va = OslMapRegister(Reg->Address, Bytes, &Transient);
    if (Va && Transient)
        OslUnmapTransient(Va, Bytes);
    else if (!Va)
        DPRINT1("ACPI: cannot map register at 0x%I64x\n", (ULONGLONG)Reg->Address);
}

/* After AcpiInitializeTables, before the SCI handler can run */
VOID
OslPremapFadtRegisters(VOID)
{
    OslPremapRegister(&AcpiGbl_FADT.XPm1aEventBlock, AcpiGbl_FADT.Pm1EventLength);
    OslPremapRegister(&AcpiGbl_FADT.XPm1bEventBlock, AcpiGbl_FADT.Pm1EventLength);
    OslPremapRegister(&AcpiGbl_FADT.XPm1aControlBlock, AcpiGbl_FADT.Pm1ControlLength);
    OslPremapRegister(&AcpiGbl_FADT.XPm1bControlBlock, AcpiGbl_FADT.Pm1ControlLength);
    OslPremapRegister(&AcpiGbl_FADT.XPm2ControlBlock, AcpiGbl_FADT.Pm2ControlLength);
    OslPremapRegister(&AcpiGbl_FADT.XPmTimerBlock, AcpiGbl_FADT.PmTimerLength);
    OslPremapRegister(&AcpiGbl_FADT.XGpe0Block, AcpiGbl_FADT.Gpe0BlockLength);
    OslPremapRegister(&AcpiGbl_FADT.XGpe1Block, AcpiGbl_FADT.Gpe1BlockLength);
    OslPremapRegister(&AcpiGbl_FADT.ResetRegister, 0);
    OslPremapRegister(&AcpiGbl_FADT.SleepControl, 0);
    OslPremapRegister(&AcpiGbl_FADT.SleepStatus, 0);
}

ACPI_STATUS
AcpiOsReadMemory (
    ACPI_PHYSICAL_ADDRESS   Address,
    UINT64                  *Value,
    UINT32                  Width)
{
    PUCHAR Va;
    BOOLEAN Transient;

    DPRINT("AcpiOsReadMemory %I64x\n", (ULONGLONG)Address);

    if (Width != 8 && Width != 16 && Width != 32 && Width != 64)
    {
        DPRINT1("AcpiOsReadMemory got bad width: %d\n",Width);
        return (AE_BAD_PARAMETER);
    }

    /* A physical address: it has to be mapped before it can be touched */
    Va = OslMapRegister(Address, Width / 8, &Transient);
    if (!Va)
    {
        DPRINT1("AcpiOsReadMemory: 0x%I64x is not mapped\n", (ULONGLONG)Address);
        return (AE_NO_MEMORY);
    }

    switch (Width)
    {
    case 8:
        *Value = READ_REGISTER_UCHAR(Va);
        break;

    case 16:
        *Value = READ_REGISTER_USHORT((PUSHORT)Va);
        break;

    case 32:
        *Value = READ_REGISTER_ULONG((PULONG)Va);
        break;

    case 64:
        *Value = READ_REGISTER_ULONG((PULONG)Va) |
                 ((UINT64)READ_REGISTER_ULONG((PULONG)(Va + 4)) << 32);
        break;
    }

    if (Transient)
        OslUnmapTransient(Va, Width / 8);

    return (AE_OK);
}

ACPI_STATUS
AcpiOsWriteMemory (
    ACPI_PHYSICAL_ADDRESS   Address,
    UINT64                  Value,
    UINT32                  Width)
{
    PUCHAR Va;
    BOOLEAN Transient;

    DPRINT("AcpiOsWriteMemory %I64x\n", (ULONGLONG)Address);

    if (Width != 8 && Width != 16 && Width != 32 && Width != 64)
    {
        DPRINT1("AcpiOsWriteMemory got bad width: %d\n",Width);
        return (AE_BAD_PARAMETER);
    }

    Va = OslMapRegister(Address, Width / 8, &Transient);
    if (!Va)
    {
        DPRINT1("AcpiOsWriteMemory: 0x%I64x is not mapped\n", (ULONGLONG)Address);
        return (AE_NO_MEMORY);
    }

    switch (Width)
    {
    case 8:
        WRITE_REGISTER_UCHAR(Va, (UCHAR)Value);
        break;

    case 16:
        WRITE_REGISTER_USHORT((PUSHORT)Va, (USHORT)Value);
        break;

    case 32:
        WRITE_REGISTER_ULONG((PULONG)Va, (ULONG)Value);
        break;

    case 64:
        WRITE_REGISTER_ULONG((PULONG)Va, (ULONG)Value);
        WRITE_REGISTER_ULONG((PULONG)(Va + 4), (ULONG)(Value >> 32));
        break;
    }

    if (Transient)
        OslUnmapTransient(Va, Width / 8);

    return (AE_OK);
}

ACPI_STATUS
AcpiOsReadPort (
    ACPI_IO_ADDRESS         Address,
    UINT32                  *Value,
    UINT32                  Width)
{
    DPRINT("AcpiOsReadPort %p, width %d\n",Address,Width);

    switch (Width)
    {
    case 8:
        *Value = READ_PORT_UCHAR((PUCHAR)(ULONG_PTR)Address);
        break;

    case 16:
        *Value = READ_PORT_USHORT((PUSHORT)(ULONG_PTR)Address);
        break;

    case 32:
        *Value = READ_PORT_ULONG((PULONG)(ULONG_PTR)Address);
        break;

    default:
        DPRINT1("AcpiOsReadPort got bad width: %d\n",Width);
        return (AE_BAD_PARAMETER);
        break;
    }
    return (AE_OK);
}

ACPI_STATUS
AcpiOsWritePort (
    ACPI_IO_ADDRESS         Address,
    UINT32                  Value,
    UINT32                  Width)
{
    DPRINT("AcpiOsWritePort %p, width %d\n",Address,Width);
    switch (Width)
    {
    case 8:
        WRITE_PORT_UCHAR((PUCHAR)(ULONG_PTR)Address, Value);
        break;

    case 16:
        WRITE_PORT_USHORT((PUSHORT)(ULONG_PTR)Address, Value);
        break;

    case 32:
        WRITE_PORT_ULONG((PULONG)(ULONG_PTR)Address, Value);
        break;

    default:
        DPRINT1("AcpiOsWritePort got bad width: %d\n",Width);
        return (AE_BAD_PARAMETER);
        break;
    }
    return (AE_OK);
}

/*
 * PCI configuration space. The HAL only has CF8/CFC: segment 0 and the
 * first 0x100 bytes. Everything else (extended space of PCIe root ports:
 * RTD3 LEDM/L23E at 0x300+, other segments) goes through ECAM from the
 * MCFG table. Without ECAM such accesses read as all ones and writes are
 * dropped: the HAL would wrap 0x324 onto 0x24 and corrupt the bridge.
 */
typedef struct _OSL_ECAM
{
    ULONGLONG Base;
    USHORT Segment;
    UCHAR StartBus;
    UCHAR EndBus;
    PUCHAR *BusVa;      /* 1 MB mapping per bus, made on first use */
} OSL_ECAM, *POSL_ECAM;

#define OSL_ECAM_BUS_SIZE (1UL << 20)

static POSL_ECAM OslEcam;
static ULONG OslEcamCount;
static BOOLEAN OslEcamWarned;

static
PUCHAR
OslEcamConfig(
    _In_ ACPI_PCI_ID *PciId)
{
    POSL_ECAM Ecam;
    PHYSICAL_ADDRESS Pa;
    PUCHAR Va, Old;
    ULONG i, Bus;

    if (PciId->Device > 31 || PciId->Function > 7)
        return NULL;

    for (i = 0; i < OslEcamCount; i++)
    {
        Ecam = &OslEcam[i];
        if (Ecam->Segment != PciId->Segment ||
            PciId->Bus < Ecam->StartBus || PciId->Bus > Ecam->EndBus)
        {
            continue;
        }

        Bus = PciId->Bus - Ecam->StartBus;
        Va = Ecam->BusVa[Bus];
        if (!Va)
        {
            if (KeGetCurrentIrql() > DISPATCH_LEVEL)
                return NULL;

            Pa.QuadPart = (LONGLONG)(Ecam->Base + ((ULONGLONG)PciId->Bus << 20));
            Va = MmMapIoSpace(Pa, OSL_ECAM_BUS_SIZE, MmNonCached);
            if (!Va)
                return NULL;

            Old = InterlockedCompareExchangePointer((PVOID *)&Ecam->BusVa[Bus], Va, NULL);
            if (Old)
            {
                MmUnmapIoSpace(Va, OSL_ECAM_BUS_SIZE);
                Va = Old;
            }
        }

        return Va + ((ULONG)PciId->Device << 15) + ((ULONG)PciId->Function << 12);
    }

    return NULL;
}

static
VOID
OslEcamFree(VOID)
{
    ULONG i, Bus;

    for (i = 0; i < OslEcamCount; i++)
    {
        for (Bus = 0; Bus <= (ULONG)(OslEcam[i].EndBus - OslEcam[i].StartBus); Bus++)
        {
            if (OslEcam[i].BusVa[Bus])
                MmUnmapIoSpace(OslEcam[i].BusVa[Bus], OSL_ECAM_BUS_SIZE);
        }
        ExFreePoolWithTag(OslEcam[i].BusVa, 'EpcA');
    }
    if (OslEcam)
        ExFreePoolWithTag(OslEcam, 'EpcA');
    OslEcam = NULL;
    OslEcamCount = 0;
}

/* After AcpiInitializeTables, before the DSDT is loaded */
VOID
OslInitializePciEcam(VOID)
{
    ACPI_TABLE_HEADER *Table;
    ACPI_MCFG_ALLOCATION *Alloc;
    ACPI_PCI_ID Id = { 0, 0, 0, 0 };
    ULONG Count, i, n = 0;
    PUCHAR Cfg;
    ULONG HalId = 0, EcamId;

    if (OslEcam)
        return;

    if (ACPI_FAILURE(AcpiGetTable(ACPI_SIG_MCFG, 1, &Table)))
    {
        DPRINT1("ACPI: no MCFG, PCI config space past 0x100 is not reachable\n");
        return;
    }

    if (Table->Length < sizeof(ACPI_TABLE_MCFG))
        goto Done;

    Count = (Table->Length - sizeof(ACPI_TABLE_MCFG)) / sizeof(ACPI_MCFG_ALLOCATION);
    if (!Count)
        goto Done;

    OslEcam = ExAllocatePoolZero(NonPagedPool, Count * sizeof(OSL_ECAM), 'EpcA');
    if (!OslEcam)
        goto Done;

    Alloc = (ACPI_MCFG_ALLOCATION *)((PUCHAR)Table + sizeof(ACPI_TABLE_MCFG));
    for (i = 0; i < Count; i++, Alloc++)
    {
        if (!Alloc->Address || Alloc->EndBusNumber < Alloc->StartBusNumber)
            continue;

        OslEcam[n].BusVa = ExAllocatePoolZero(NonPagedPool,
                                              (Alloc->EndBusNumber - Alloc->StartBusNumber + 1) * sizeof(PUCHAR),
                                              'EpcA');
        if (!OslEcam[n].BusVa)
            continue;

        OslEcam[n].Base = Alloc->Address;
        OslEcam[n].Segment = Alloc->PciSegment;
        OslEcam[n].StartBus = Alloc->StartBusNumber;
        OslEcam[n].EndBus = Alloc->EndBusNumber;
        DPRINT1("ACPI: ECAM segment %u buses %02x-%02x at 0x%I64x\n",
                OslEcam[n].Segment, OslEcam[n].StartBus, OslEcam[n].EndBus, OslEcam[n].Base);
        n++;
    }
    OslEcamCount = n;

    /* A wrong MCFG would send AML writes to random memory: the host bridge
     * must look the same through ECAM as through CF8 */
    HalGetBusDataByOffset(PCIConfiguration, 0, 0, &HalId, 0, sizeof(HalId));
    Cfg = OslEcamConfig(&Id);
    EcamId = Cfg ? READ_REGISTER_ULONG((PULONG)Cfg) : 0;
    if (Cfg && HalId != EcamId && (HalId & 0xFFFF) != 0xFFFF)
    {
        DPRINT1("ACPI: ECAM disagrees with CF8 at 00:00.0 (%08lx/%08lx), not used\n", EcamId, HalId);
        OslEcamFree();
    }

Done:
    AcpiPutTable(Table);
}

static
UINT64
OslAllOnes(
    _In_ UINT32 Width)
{
    return (Width >= 64) ? ~0ULL : ((1ULL << Width) - 1);
}

static
VOID
OslPciUnreachable(
    _In_ ACPI_PCI_ID *PciId,
    _In_ UINT32 Reg)
{
    if (!OslEcamWarned)
    {
        OslEcamWarned = TRUE;
        DPRINT1("ACPI: PCI config %04x:%02x:%02x.%x+0x%lx needs ECAM, none: reads ones, writes dropped\n",
                PciId->Segment, PciId->Bus, PciId->Device, PciId->Function, Reg);
    }
}

static
BOOLEAN
OslUseHalPci(
    _In_ ACPI_PCI_ID *PciId,
    _In_ UINT32 Reg,
    _In_ UINT32 Bytes)
{
    return (PciId->Segment == 0 && Reg + Bytes <= sizeof(PCI_COMMON_CONFIG));
}

BOOLEAN
OslIsPciDevicePresent(ULONG BusNumber, ULONG SlotNumber)
{
    USHORT VendorId = PCI_INVALID_VENDORID;

    /* Detect device presence by reading the vendor ID */
    if (HalGetBusDataByOffset(PCIConfiguration,
                              BusNumber,
                              SlotNumber,
                              &VendorId,
                              0,
                              sizeof(VendorId)) < sizeof(VendorId))
    {
        DPRINT("PCI device is not present\n");
        return FALSE;
    }

    return (VendorId != PCI_INVALID_VENDORID);
}

ACPI_STATUS
AcpiOsReadPciConfiguration (
    ACPI_PCI_ID             *PciId,
    UINT32                  Reg,
    UINT64                  *Value,
    UINT32                  Width)
{
    PCI_SLOT_NUMBER slot;
    UINT32 Bytes = Width >> 3;
    PUCHAR Cfg;

    if (Width != 8 && Width != 16 && Width != 32 && Width != 64)
        return AE_BAD_PARAMETER;

    DPRINT("AcpiOsReadPciConfiguration %04x:%02x:%02x.%x+0x%X\n",
           PciId->Segment, PciId->Bus, PciId->Device, PciId->Function, Reg);

    /* An empty slot reads as all ones, as on real hardware. Failing here
     * aborts the AML that probes it, and from table-load code that throws
     * away the whole DSDT (empty PCIe root ports, \_SB.PCI0.RPxx.PXSX) */
    *Value = OslAllOnes(Width);

    if (Reg + Bytes > 0x1000)
        return AE_OK;

    if (OslUseHalPci(PciId, Reg, Bytes))
    {
        slot.u.AsULONG = 0;
        slot.u.bits.DeviceNumber = PciId->Device;
        slot.u.bits.FunctionNumber = PciId->Function;

        if (!OslIsPciDevicePresent(PciId->Bus, slot.u.AsULONG))
            return AE_OK;

        *Value = 0;
        HalGetBusDataByOffset(PCIConfiguration,
            PciId->Bus,
            slot.u.AsULONG,
            Value,
            Reg,
            Bytes);
        return AE_OK;
    }

    Cfg = OslEcamConfig(PciId);
    if (!Cfg)
    {
        OslPciUnreachable(PciId, Reg);
        return AE_OK;
    }

    if (READ_REGISTER_USHORT((PUSHORT)Cfg) == PCI_INVALID_VENDORID)
        return AE_OK;

    Cfg += Reg;
    switch (Width)
    {
    case 8:
        *Value = READ_REGISTER_UCHAR(Cfg);
        break;
    case 16:
        *Value = READ_REGISTER_USHORT((PUSHORT)Cfg);
        break;
    case 32:
        *Value = READ_REGISTER_ULONG((PULONG)Cfg);
        break;
    case 64:
        *Value = READ_REGISTER_ULONG((PULONG)Cfg) |
                 ((UINT64)READ_REGISTER_ULONG((PULONG)(Cfg + 4)) << 32);
        break;
    }

    return AE_OK;
}

ACPI_STATUS
AcpiOsWritePciConfiguration (
    ACPI_PCI_ID              *PciId,
    UINT32                   Reg,
    UINT64                   Value,
    UINT32                   Width)
{
    UINT64 buf = Value;
    PCI_SLOT_NUMBER slot;
    UINT32 Bytes = Width >> 3;
    PUCHAR Cfg;

    if (Width != 8 && Width != 16 && Width != 32 && Width != 64)
        return AE_BAD_PARAMETER;

    DPRINT("AcpiOsWritePciConfiguration %04x:%02x:%02x.%x+0x%X\n",
           PciId->Segment, PciId->Bus, PciId->Device, PciId->Function, Reg);

    if (Reg + Bytes > 0x1000)
        return AE_OK;

    if (OslUseHalPci(PciId, Reg, Bytes))
    {
        slot.u.AsULONG = 0;
        slot.u.bits.DeviceNumber = PciId->Device;
        slot.u.bits.FunctionNumber = PciId->Function;

        /* A write to an empty slot goes nowhere, as on real hardware */
        if (!OslIsPciDevicePresent(PciId->Bus, slot.u.AsULONG))
            return AE_OK;

        HalSetBusDataByOffset(PCIConfiguration,
            PciId->Bus,
            slot.u.AsULONG,
            &buf,
            Reg,
            Bytes);
        return AE_OK;
    }

    Cfg = OslEcamConfig(PciId);
    if (!Cfg)
    {
        OslPciUnreachable(PciId, Reg);
        return AE_OK;
    }

    if (READ_REGISTER_USHORT((PUSHORT)Cfg) == PCI_INVALID_VENDORID)
        return AE_OK;

    Cfg += Reg;
    switch (Width)
    {
    case 8:
        WRITE_REGISTER_UCHAR(Cfg, (UCHAR)Value);
        break;
    case 16:
        WRITE_REGISTER_USHORT((PUSHORT)Cfg, (USHORT)Value);
        break;
    case 32:
        WRITE_REGISTER_ULONG((PULONG)Cfg, (ULONG)Value);
        break;
    case 64:
        WRITE_REGISTER_ULONG((PULONG)Cfg, (ULONG)Value);
        WRITE_REGISTER_ULONG((PULONG)(Cfg + 4), (ULONG)(Value >> 32));
        break;
    }

    return AE_OK;
}

void ACPI_INTERNAL_VAR_XFACE
AcpiOsPrintf (
    const char              *Fmt,
    ...)
{
    va_list                 Args;
    va_start (Args, Fmt);

    AcpiOsVprintf (Fmt, Args);

    va_end (Args);
    return;
}

void
AcpiOsVprintf (
    const char              *Fmt,
    va_list                 Args)
{
    /* Only errors and warnings of ACPICA come here (no ACPI_DEBUG_OUTPUT):
     * always shown, a DSDT that fails to load said nothing before */
    vDbgPrintEx (-1, DPFLTR_ERROR_LEVEL, Fmt, Args);
}

void
AcpiOsRedirectOutput(
    void *Destination)
{
    /* No-op */
    DPRINT1("Output redirection not supported\n");
}

/* 100 ns units. The system time moves in whole ticks and can be set back */
UINT64
AcpiOsGetTimer(
    void)
{
    LARGE_INTEGER Counter, Frequency;

    Counter = KeQueryPerformanceCounter(&Frequency);
    return (Counter.QuadPart / Frequency.QuadPart) * 10000000ULL +
           ((Counter.QuadPart % Frequency.QuadPart) * 10000000ULL) / Frequency.QuadPart;
}

void
AcpiOsWaitEventsComplete(void)
{
    LARGE_INTEGER Interval;

    /* Called while handlers are removed, the work queued so far must have run.
     * Queued work itself would wait for its own end */
    if (KeGetCurrentIrql() > APC_LEVEL ||
        PsGetCurrentThreadId() == OslGpeQueue.ThreadId ||
        PsGetCurrentThreadId() == OslNotifyQueue.ThreadId)
    {
        return;
    }

    Interval.QuadPart = -10 * 1000 * 10;
    while (OslWorkActive)
        KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

ACPI_STATUS
AcpiOsSignal (
    UINT32                  Function,
    void                    *Info)
{
    ACPI_SIGNAL_FATAL_INFO *FatalInfo = Info;

    switch (Function)
    {
    case ACPI_SIGNAL_FATAL:
        if (Info)
            DPRINT1 ("AcpiOsBreakpoint: %d %d %d ****\n", FatalInfo->Type, FatalInfo->Code, FatalInfo->Argument);
        else
            DPRINT1 ("AcpiOsBreakpoint ****\n");
        break;
    case ACPI_SIGNAL_BREAKPOINT:
        if (Info)
            DPRINT1 ("AcpiOsBreakpoint: %s ****\n", Info);
        else
            DPRINT1 ("AcpiOsBreakpoint ****\n");
        break;
    }

    ASSERT(FALSE);

    return (AE_OK);
}

ACPI_STATUS
AcpiOsEnterSleep(
    UINT8 SleepState,
    UINT32 RegaValue,
    UINT32 RegbValue)
{
    DPRINT1("Entering sleep state S%u.\n", SleepState);
    return AE_OK;
}

ACPI_STATUS
AcpiOsGetLine(
    char *Buffer,
    UINT32 BufferLength,
    UINT32 *BytesRead)
{
    DPRINT1("File reading not supported\n");
    return AE_ERROR;
}
