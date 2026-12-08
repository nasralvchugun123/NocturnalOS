/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Processor idle: MWAIT C-states, waking without an IPI, deferred TB flushes
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES *******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS ********************************************************************/

/* Lazy: waiting in MWAIT with interrupts off. Flush: a TB flush was skipped meanwhile */
#define KI_IDLE_LAZY    1
#define KI_IDLE_FLUSH   2

typedef struct _KI_IDLE_STATE
{
    /* A write to this line ends MWAIT */
    DECLSPEC_CACHEALIGN volatile LONG Monitor;

    /* Written by flushing processors, which must not wake us */
    DECLSPEC_CACHEALIGN volatile LONG Lazy;
    ULONG LastUs;
} KI_IDLE_STATE, *PKI_IDLE_STATE;

typedef struct _KI_CSTATE
{
    ULONG Hint;
    ULONG ResidencyUs;
} KI_CSTATE;

static KI_IDLE_STATE KiIdleStates[MAXIMUM_PROCESSORS];
static KI_CSTATE KiCStates[8];
static ULONG KiCStateCount;
static BOOLEAN KiIdleMwait;
static BOOLEAN KiPerformanceControl;

#define MSR_IA32_MISC_ENABLE        0x1A0
#define MSR_IA32_PERF_CTL           0x199
#define MSR_PLATFORM_INFO           0xCE
#define MSR_TURBO_RATIO_LIMIT       0x1AD
#define MSR_IA32_PM_ENABLE          0x770
#define MSR_IA32_HWP_CAPABILITIES   0x771
#define MSR_IA32_HWP_REQUEST        0x774
#define MSR_AMD_PSTATE_CONTROL      0xC0010062

#define HWP_EPP_BALANCED            0x80ULL

/* Target residencies of the MWAIT C-states 2 to 7 on recent Intel cores */
static const ULONG KiIntelResidencyUs[8] = { 0, 0, 100, 200, 800, 800, 5000, 5000 };

/* FUNCTIONS ******************************************************************/

FORCEINLINE
VOID
KiMonitor(
    _In_ volatile VOID *Address)
{
#ifdef __GNUC__
    __asm__ __volatile__("monitor" :: "a"(Address), "c"(0), "d"(0));
#else
    _mm_monitor((const void *)Address, 0, 0);
#endif
}

/* Extension 1: an interrupt ends the wait even while interrupts are masked */
FORCEINLINE
VOID
KiMwait(
    _In_ ULONG Hint)
{
#ifdef __GNUC__
    __asm__ __volatile__("mwait" :: "a"(Hint), "c"(1) : "memory");
#else
    _mm_mwait(1, Hint);
#endif
}

static
VOID
KiAddCState(
    _In_ ULONG Hint,
    _In_ ULONG ResidencyUs)
{
    if (KiCStateCount < RTL_NUMBER_OF(KiCStates))
    {
        KiCStates[KiCStateCount].Hint = Hint;
        KiCStates[KiCStateCount].ResidencyUs = ResidencyUs;
        KiCStateCount++;
    }
}

/*
 * Nothing else asks for a speed, so firmware leaves the processor wherever it
 * booted, usually without turbo. Hand it over to the hardware where it can
 * decide itself, else ask for the highest state. Called on every processor
 */
VOID
NTAPI
KiInitializeProcessorPerformance(VOID)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    CPU_INFO CpuInfo;
    ULONG64 Value;
    ULONG Ratio;

    if (!KiPerformanceControl)
        return;

    _SEH2_TRY
    {
        if (Prcb->CpuVendor == CPU_INTEL)
        {
            KiCpuId(&CpuInfo, 0);
            Ratio = CpuInfo.Eax;
            KiCpuId(&CpuInfo, 6);
            if (Ratio >= 6 && (CpuInfo.Eax & (1 << 7)))
            {
                /* Speed Shift: lowest to highest, desired 0 lets the hardware pick */
                __writemsr(MSR_IA32_PM_ENABLE, 1);
                Value = __readmsr(MSR_IA32_HWP_CAPABILITIES);
                __writemsr(MSR_IA32_HWP_REQUEST,
                           ((Value >> 24) & 0xFF) | (Value & 0xFF) << 8 | HWP_EPP_BALANCED << 24);
                if (Prcb->Number == 0)
                    DPRINT1("HWP on, performance %I64u to %I64u\n", (Value >> 24) & 0xFF, Value & 0xFF);
                _SEH2_YIELD(return);
            }

            /* Enhanced SpeedStep that firmware left enabled */
            KiCpuId(&CpuInfo, 1);
            if ((CpuInfo.Ecx & (1 << 7)) && (__readmsr(MSR_IA32_MISC_ENABLE) & (1ULL << 16)))
            {
                Ratio = (ULONG)(__readmsr(MSR_PLATFORM_INFO) >> 8) & 0xFF;
                if (!(__readmsr(MSR_IA32_MISC_ENABLE) & (1ULL << 38)))
                    Ratio = max(Ratio, (ULONG)(__readmsr(MSR_TURBO_RATIO_LIMIT) & 0xFF));
                if (Ratio)
                {
                    __writemsr(MSR_IA32_PERF_CTL, (ULONG64)Ratio << 8);
                    if (Prcb->Number == 0)
                        DPRINT1("Requested ratio %lu through PERF_CTL\n", Ratio);
                }
            }
        }
        else if (Prcb->CpuVendor == CPU_AMD)
        {
            /* P0, boost on top of it is up to the hardware */
            KiCpuId(&CpuInfo, 0x80000000);
            if (CpuInfo.Eax >= 0x80000007)
            {
                KiCpuId(&CpuInfo, 0x80000007);
                if (CpuInfo.Edx & (1 << 7))
                {
                    __writemsr(MSR_AMD_PSTATE_CONTROL, 0);
                    if (Prcb->Number == 0)
                        DPRINT1("Requested P0\n");
                }
            }
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        DPRINT1("CPU %u refused the performance MSRs (0x%lx)\n", Prcb->Number, _SEH2_GetExceptionCode());
        KiPerformanceControl = FALSE;
    }
    _SEH2_END;
}

CODE_SEG("INIT")
VOID
NTAPI
KiInitializeIdle(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    CPU_INFO CpuInfo;
    ULONG MaxLeaf, SubStates, i;
    BOOLEAN Invariant = FALSE;

    KiPerformanceControl = !(LoaderBlock->LoadOptions && strstr(LoaderBlock->LoadOptions, "NOPSTATE"));
    KiInitializeProcessorPerformance();

    if (LoaderBlock->LoadOptions && strstr(LoaderBlock->LoadOptions, "NOMWAIT"))
        return;

    KiCpuId(&CpuInfo, 0);
    MaxLeaf = CpuInfo.Eax;
    if (MaxLeaf < 5)
        return;

    KiCpuId(&CpuInfo, 1);
    if (!(CpuInfo.Ecx & (1 << 3)))
        return;

    /* Without the masked interrupt break we could not flush before an ISR runs */
    KiCpuId(&CpuInfo, 5);
    if ((CpuInfo.Ecx & 3) != 3)
        return;

    /* C1 everywhere. AMD reaches its deeper states through ACPI, not MWAIT */
    KiAddCState(0x00, 0);

    if (KeGetCurrentPrcb()->CpuVendor == CPU_INTEL)
    {
        ULONG SubStateMask = CpuInfo.Edx;

        /* The performance counter runs on the TSC, which may stop below C1 */
        KiCpuId(&CpuInfo, 0x80000000);
        if (CpuInfo.Eax >= 0x80000007)
        {
            KiCpuId(&CpuInfo, 0x80000007);
            Invariant = (CpuInfo.Edx & (1 << 8)) != 0;
        }

        SubStates = (SubStateMask >> 4) & 0xF;
        if (SubStates > 1)
            KiAddCState(0x01, 20);

        for (i = 2; i < 8 && Invariant; i++)
        {
            SubStates = (SubStateMask >> (4 * i)) & 0xF;
            if (SubStates)
                KiAddCState(((i - 1) << 4) | (SubStates - 1), KiIntelResidencyUs[i]);
        }
    }

    KiIdleMwait = TRUE;
    DPRINT1("Idle uses MWAIT with %lu C-states, deepest hint 0x%lx\n",
            KiCStateCount, KiCStates[KiCStateCount - 1].Hint);
}

static
VOID
KiFlushEntireTbLocal(VOID)
{
    ULONG64 Cr4 = __readcr4();

    /* Toggling PGE drops global entries too */
    if (Cr4 & CR4_PGE)
    {
        __writecr4(Cr4 & ~CR4_PGE);
        __writecr4(Cr4);
    }
    else
    {
        __writecr3(__readcr3());
    }
}

/* Called from the idle loop with interrupts disabled, returns with them enabled */
VOID
NTAPI
KiIdleProcessor(VOID)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    PKI_IDLE_STATE Idle = &KiIdleStates[Prcb->Number];
    ULONG64 Start, Elapsed;
    ULONG Index;
    LONG Old;

    if (!KiIdleMwait)
    {
        HalProcessorIdle();
        return;
    }

    /* The last idle period predicts the next one */
    for (Index = KiCStateCount - 1; Index > 0; Index--)
    {
        if (KiCStates[Index].ResidencyUs * 2 <= Idle->LastUs)
            break;
    }

    Idle->Monitor = 0;
    InterlockedExchange(&Idle->Lazy, KI_IDLE_LAZY);
    KiMonitor(&Idle->Monitor);

    /* Work posted after the idle loop looked ends the wait before it starts */
    if (!Idle->Monitor &&
        !Prcb->NextThread &&
        !Prcb->DpcData[0].DpcQueueDepth &&
        !Prcb->TimerRequest &&
        !Prcb->DeferredReadyListHead.Next)
    {
        Start = __rdtsc();
        KiMwait(KiCStates[Index].Hint);
        Elapsed = __rdtsc() - Start;

        Idle->LastUs = Prcb->MHz ? (ULONG)min(Elapsed / Prcb->MHz, (ULONG64)MAXULONG) : 0;
    }

    /* Interrupts are still off, nothing ran with a stale TB yet */
    Old = InterlockedExchange(&Idle->Lazy, 0);
    if (Old & KI_IDLE_FLUSH)
        KiFlushEntireTbLocal();

    _enable();
}

/* Wakes a processor waiting in MWAIT by writing its monitored line.
 * The caller has published the work with a locked operation already */
BOOLEAN
FASTCALL
KiIdleWakeProcessor(
    _In_ ULONG Processor)
{
    PKI_IDLE_STATE Idle = &KiIdleStates[Processor];

    if (!KiIdleMwait)
        return FALSE;

    KeMemoryBarrier();
    if (!(Idle->Lazy & KI_IDLE_LAZY))
        return FALSE;

    Idle->Monitor = 1;
    return TRUE;
}

/* A processor in MWAIT flushes its whole TB before it runs anything again,
 * so it needs no IPI. TRUE if the flush was left to it */
BOOLEAN
FASTCALL
KiIdleDeferTbFlush(
    _In_ ULONG Processor)
{
    PKI_IDLE_STATE Idle = &KiIdleStates[Processor];
    LONG Old, Previous;

    if (!KiIdleMwait)
        return FALSE;

    Old = Idle->Lazy;
    while (Old & KI_IDLE_LAZY)
    {
        Previous = InterlockedCompareExchange(&Idle->Lazy, Old | KI_IDLE_FLUSH, Old);
        if (Previous == Old)
            return TRUE;

        Old = Previous;
    }

    return FALSE;
}

/* EOF */
