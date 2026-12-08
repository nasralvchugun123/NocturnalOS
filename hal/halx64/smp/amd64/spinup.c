/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     AMD64 Application Processor (AP) spinup setup
 * COPYRIGHT:   Copyright 2023 Justin Miller <justin.miller@reactos.org>
 */

/* INCLUDES ******************************************************************/

#include <hal.h>
#include <smp.h>

#define NDEBUG
#include <debug.h>

/* GLOBALS *******************************************************************/

extern PHYSICAL_ADDRESS HalpLowStubPhysicalAddress;
extern PVOID HalpLowStub;
extern HALP_APIC_INFO_TABLE HalpApicInfoTable;
extern LARGE_INTEGER HalpCpuClockFrequency;

/* Trampoline code and the fields patched in the copy, see apentry.S */
extern UCHAR HalpAPEntry16[], HalpAPEntry16End[];
extern UCHAR HalpAPEntry32[], HalpAPEntry64Low[], HalpAPEntry64[];
extern UCHAR HalpAPJump32[], HalpAPJump64[];
extern UCHAR HalpAPGdt[], HalpAPGdtrBase[];
extern UCHAR HalpAPPageTable[], HalpAPState[], HalpAPHighEntry[];

#define STUB_OFFSET(Symbol) ((ULONG)((ULONG_PTR)(Symbol) - (ULONG_PTR)HalpAPEntry16))
#define STUB_FIELD(Type, Symbol) ((Type *)((PUCHAR)HalpLowStub + STUB_OFFSET(Symbol)))

/* Page layout of the low stub */
#define STUB_PAGE_PML4 1
#define STUB_PAGE_PDPT 2
#define STUB_PAGE_PD   3
#define STUB_PAGE_PT   4

#define PTE_PRESENT_WRITE 3

#define AP_ARRIVAL_TIMEOUT_US 2000000
#define TSC_SYNC_ROUNDS       16
#define MSR_IA32_TSC          0x10
#define MSR_IA32_TSC_ADJUST   0x3B

typedef struct _HALP_TSC_SYNC
{
    volatile LONG Arrived;
    volatile LONG Sequence;
    volatile LONG Ack;
    volatile LONG Done;
    volatile LONG Applied;
    volatile LONG Checked;
    volatile ULONG64 ApTsc;
    volatile LONG64 Offset;
} HALP_TSC_SYNC;

static HALP_TSC_SYNC HalpTscSync;
extern BOOLEAN HalpTscUnsynchronized;

ULONG HalpStartedProcessorCount = 1;

/* FUNCTIONS *****************************************************************/

/* Long mode needs paging, so map the stub 1:1 next to the kernel's address space */
static
ULONG
HalpSetupTemporaryMappings(VOID)
{
    PULONG64 Pml4 = (PULONG64)((PUCHAR)HalpLowStub + STUB_PAGE_PML4 * PAGE_SIZE);
    PULONG64 Pdpt = (PULONG64)((PUCHAR)HalpLowStub + STUB_PAGE_PDPT * PAGE_SIZE);
    PULONG64 Pd = (PULONG64)((PUCHAR)HalpLowStub + STUB_PAGE_PD * PAGE_SIZE);
    PULONG64 Pt = (PULONG64)((PUCHAR)HalpLowStub + STUB_PAGE_PT * PAGE_SIZE);
    ULONG64 Base = HalpLowStubPhysicalAddress.QuadPart;
    ULONG i;

    RtlCopyMemory(Pml4, (PVOID)PXE_BASE, PAGE_SIZE);
    RtlZeroMemory(Pdpt, PAGE_SIZE);
    RtlZeroMemory(Pd, PAGE_SIZE);
    RtlZeroMemory(Pt, PAGE_SIZE);

    Pml4[0] = (Base + STUB_PAGE_PDPT * PAGE_SIZE) | PTE_PRESENT_WRITE;
    Pdpt[0] = (Base + STUB_PAGE_PD * PAGE_SIZE) | PTE_PRESENT_WRITE;
    Pd[0] = (Base + STUB_PAGE_PT * PAGE_SIZE) | PTE_PRESENT_WRITE;

    for (i = 0; i < HALP_LOW_STUB_SIZE_IN_PAGES; i++)
    {
        Pt[(Base >> PAGE_SHIFT) + i] = (Base + (ULONG64)i * PAGE_SIZE) | PTE_PRESENT_WRITE;
    }

    return (ULONG)(Base + STUB_PAGE_PML4 * PAGE_SIZE);
}

static
VOID
HalpPrepareTrampoline(
    _In_ PKPROCESSOR_STATE ProcessorState)
{
    ULONG Base = (ULONG)HalpLowStubPhysicalAddress.QuadPart;
    ULONG PageTable = HalpSetupTemporaryMappings();

    RtlCopyMemory(HalpLowStub,
                  HalpAPEntry16,
                  (ULONG_PTR)HalpAPEntry16End - (ULONG_PTR)HalpAPEntry16);

    *STUB_FIELD(ULONG, HalpAPJump32) = Base + STUB_OFFSET(HalpAPEntry32);
    *STUB_FIELD(ULONG, HalpAPJump64) = Base + STUB_OFFSET(HalpAPEntry64Low);
    *STUB_FIELD(ULONG, HalpAPGdtrBase) = Base + STUB_OFFSET(HalpAPGdt);
    *STUB_FIELD(ULONG, HalpAPPageTable) = PageTable;
    *STUB_FIELD(PVOID, HalpAPState) = ProcessorState;
    *STUB_FIELD(PVOID, HalpAPHighEntry) = HalpAPEntry64;

    KeMemoryBarrier();
}

/* Answers the measuring rounds of the boot processor until Stop is set */
static
LONG
HalpAnswerTscRounds(
    _In_ volatile LONG *Stop,
    _In_ LONG Last)
{
    LONG Sequence;

    for (;;)
    {
        Sequence = HalpTscSync.Sequence;
        if (*Stop && (Sequence == Last))
            return Last;

        if (Sequence != Last)
        {
            Last = Sequence;
            HalpTscSync.ApTsc = __rdtsc();
            KeMemoryBarrier();
            HalpTscSync.Ack = Sequence;
        }

        YieldProcessor();
    }
}

/* Runs on the new processor before anything can depend on its time stamp counter */
VOID
HalpSynchronizeProcessorTsc(VOID)
{
    INT Regs[4];
    LONG Last;
    LONG64 Offset;

    InterlockedExchange(&HalpTscSync.Arrived, 1);

    Last = HalpAnswerTscRounds(&HalpTscSync.Done, 0);

    Offset = HalpTscSync.Offset;
    if (Offset != 0)
    {
        __cpuidex(Regs, 7, 0);
        if (Regs[1] & 2)
            __writemsr(MSR_IA32_TSC_ADJUST, __readmsr(MSR_IA32_TSC_ADJUST) - Offset);
        else
            __writemsr(MSR_IA32_TSC, __rdtsc() - Offset);
    }

    /* The boot processor checks the result once more */
    KeMemoryBarrier();
    InterlockedExchange(&HalpTscSync.Applied, 1);
    HalpAnswerTscRounds(&HalpTscSync.Checked, Last);
}

/* Offset of the other counter at the best round trip, interrupts off */
static
LONG64
HalpMeasureTscOffset(
    _In_ LONG FirstRound,
    _Out_ PULONG64 BestRttOut)
{
    ULONG64 Start, End, Rtt, BestRtt = (ULONG64)-1;
    LONG64 BestOffset = 0;
    ULONG_PTR Flags;
    KIRQL OldIrql;
    LONG i;

    KeRaiseIrql(HIGH_LEVEL, &OldIrql);
    Flags = __readeflags();
    _disable();

    for (i = FirstRound; i < FirstRound + TSC_SYNC_ROUNDS; i++)
    {
        Start = __rdtsc();
        HalpTscSync.Sequence = i;
        while (HalpTscSync.Ack != i)
        {
            YieldProcessor();
        }
        End = __rdtsc();

        Rtt = End - Start;
        if (Rtt < BestRtt)
        {
            BestRtt = Rtt;
            BestOffset = (LONG64)(HalpTscSync.ApTsc - (Start + Rtt / 2));
        }
    }

    __writeeflags(Flags);
    KeLowerIrql(OldIrql);

    *BestRttOut = BestRtt;
    return BestOffset;
}

/* Waits for the processor and measures its time stamp counter against ours */
static
BOOLEAN
HalpSynchronizeWithArrivedProcessor(VOID)
{
    ULONG64 BestRtt;
    LONG64 Offset, Threshold;
    ULONG Stalled;

    for (Stalled = 0; !HalpTscSync.Arrived; Stalled += 10)
    {
        if (Stalled >= AP_ARRIVAL_TIMEOUT_US)
            return FALSE;

        KeStallExecutionProcessor(10);
    }

    Offset = HalpMeasureTscOffset(1, &BestRtt);

    /* Only a skew above the measurement error is worth correcting */
    Threshold = max((LONG64)BestRtt * 2, HalpCpuClockFrequency.QuadPart / 100000);
    if (((Offset < 0) ? -Offset : Offset) > Threshold)
    {
        DPRINT1("Correcting TSC of CPU %lu by %I64d cycles\n", HalpStartedProcessorCount, Offset);
        HalpTscSync.Offset = Offset;
    }
    else
    {
        HalpTscSync.Offset = 0;
    }

    KeMemoryBarrier();
    HalpTscSync.Done = TRUE;

    /* A write to the counter is not exact everywhere, and some cannot be corrected at all */
    for (Stalled = 0; !HalpTscSync.Applied && Stalled < AP_ARRIVAL_TIMEOUT_US; Stalled += 10)
    {
        KeStallExecutionProcessor(10);
    }

    if (HalpTscSync.Applied)
    {
        Offset = HalpMeasureTscOffset(1 + TSC_SYNC_ROUNDS, &BestRtt);
        Threshold = max((LONG64)BestRtt * 2, HalpCpuClockFrequency.QuadPart / 100000);
        if (((Offset < 0) ? -Offset : Offset) > Threshold)
        {
            DPRINT1("TSC of CPU %lu still %I64d cycles off, keeping the counter monotonic\n",
                    HalpStartedProcessorCount, Offset);
            HalpTscUnsynchronized = TRUE;
        }
    }
    else
    {
        HalpTscUnsynchronized = TRUE;
    }

    KeMemoryBarrier();
    HalpTscSync.Checked = TRUE;
    return TRUE;
}

BOOLEAN
NTAPI
HalStartNextProcessor(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ PKPROCESSOR_STATE ProcessorState)
{
    ULONG Index;

    if (!HalpLowStub)
    {
        DPRINT1("No low memory stub, processors stay offline\n");
        return FALSE;
    }

    while (HalpStartedProcessorCount < HalpApicInfoTable.ProcessorCount)
    {
        Index = HalpStartedProcessorCount;

        RtlZeroMemory((PVOID)&HalpTscSync, sizeof(HalpTscSync));
        KeMemoryBarrier();

        HalpPrepareTrampoline(ProcessorState);
        ApicStartApplicationProcessor(Index, HalpLowStubPhysicalAddress);

        if (HalpSynchronizeWithArrivedProcessor())
        {
            HalpStartedProcessorCount++;
            return TRUE;
        }

        /* NT numbers are dense, so close the gap and try the next one */
        DPRINT1("Processor with APIC ID %lu did not come up\n", HalpProcessorIdentity[Index].LapicId);
        ApicStopApplicationProcessor(Index);
        RtlMoveMemory(&HalpProcessorIdentity[Index],
                      &HalpProcessorIdentity[Index + 1],
                      (HalpApicInfoTable.ProcessorCount - Index - 1) * sizeof(HalpProcessorIdentity[0]));
        HalpApicInfoTable.ProcessorCount--;
    }

    return FALSE;
}

/* The kernel gave up on the processor it was starting */
VOID
NTAPI
HalAbandonProcessor(
    _In_ ULONG NTProcessorNumber)
{
    ApicStopApplicationProcessor(NTProcessorNumber);
    HalpProcessorIdentity[NTProcessorNumber].ProcessorStarted = FALSE;
    InterlockedAndAffinity((PLONG_PTR)&HalpActiveProcessors, ~AFFINITY_MASK(NTProcessorNumber));
    InterlockedAndAffinity((PLONG_PTR)&HalpDefaultInterruptAffinity, ~AFFINITY_MASK(NTProcessorNumber));
}
