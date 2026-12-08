/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Architecture specific source file to hold multiprocessor functions
 * COPYRIGHT:   Copyright 2023 Justin Miller <justin.miller@reactos.org>
 */

/* INCLUDES *****************************************************************/

#include <ntoskrnl.h>

#define NDEBUG
#include <debug.h>

#define AP_START_TIMEOUT_US 5000000

/* Per-processor structures that are not on a kernel stack */
typedef struct _APINFO
{
    DECLSPEC_ALIGN(PAGE_SIZE) KGDTENTRY64 Gdt[PAGE_SIZE / sizeof(KGDTENTRY64)];
    DECLSPEC_ALIGN(PAGE_SIZE) KIDTENTRY64 Idt[256];
    KIPCR Pcr;
    ETHREAD Thread;
    KTSS64 Tss;
} APINFO, *PAPINFO;

static ULONG KiSmtShift = MAXULONG;
static ULONG KiTopologyApicId[MAXIMUM_PROCESSORS];
static PKPRCB KiTopologyPrcb[MAXIMUM_PROCESSORS];
static KAFFINITY KiTopologyKnown;

/* FUNCTIONS *****************************************************************/

/* APIC ID bits that number the threads of one core */
static
ULONG
KiGetSmtShift(VOID)
{
    INT Regs[4];
    ULONG MaxLeaf, Threads = 1, Cores, Shift = 0;

    __cpuid(Regs, 0);
    MaxLeaf = Regs[0];

    /* Extended topology: the first level is the SMT one */
    if (MaxLeaf >= 0xB)
    {
        __cpuidex(Regs, 0xB, 0);
        if (Regs[1] != 0 && ((Regs[2] >> 8) & 0xFF) == 1)
            return Regs[0] & 0x1F;
    }

    __cpuid(Regs, 0x80000000);
    if (KeGetCurrentPrcb()->CpuVendor == CPU_AMD && (ULONG)Regs[0] >= 0x8000001E)
    {
        __cpuid(Regs, 0x8000001E);
        Threads = ((Regs[1] >> 8) & 0xFF) + 1;
    }
    else if (MaxLeaf >= 4)
    {
        __cpuid(Regs, 1);
        if (Regs[3] & (1 << 28))
        {
            Threads = (Regs[1] >> 16) & 0xFF;
            __cpuidex(Regs, 4, 0);
            Cores = ((Regs[0] >> 26) & 0x3F) + 1;
            Threads = (Cores && Threads > Cores) ? Threads / Cores : 1;
        }
    }

    while ((1UL << Shift) < Threads)
        Shift++;

    return Shift;
}

static
ULONG
KiGetApicId(VOID)
{
    INT Regs[4];

    __cpuid(Regs, 0);
    if (Regs[0] >= 0xB)
    {
        __cpuidex(Regs, 0xB, 0);
        if (Regs[1] != 0)
            return Regs[3];
    }

    __cpuid(Regs, 1);
    return (ULONG)Regs[1] >> 24;
}

/* Runs on each processor while it starts, one at a time */
VOID
NTAPI
KiSetProcessorTopology(
    _In_ PKPRCB Prcb)
{
    KAFFINITY Known;
    ULONG Id, Other;

    if (KiSmtShift == MAXULONG)
        KiSmtShift = KiGetSmtShift();

    Id = KiGetApicId();
    KiTopologyApicId[Prcb->Number] = Id;
    KiTopologyPrcb[Prcb->Number] = Prcb;

    Prcb->MultiThreadProcessorSet = Prcb->SetMember;
    Prcb->MultiThreadSetMaster = Prcb;

    for (Known = KiTopologyKnown; Known; Known &= Known - 1)
    {
        NT_VERIFY(BitScanForwardAffinity(&Other, Known) != FALSE);
        if ((KiTopologyApicId[Other] >> KiSmtShift) != (Id >> KiSmtShift))
            continue;

        KiTopologyPrcb[Other]->MultiThreadProcessorSet |= Prcb->SetMember;
        Prcb->MultiThreadProcessorSet |= KiTopologyPrcb[Other]->SetMember;
        Prcb->MultiThreadSetMaster = KiTopologyPrcb[Other]->MultiThreadSetMaster;
    }

    KiTopologyKnown |= Prcb->SetMember;

    if (Prcb->MultiThreadProcessorSet != Prcb->SetMember)
        DPRINT1("CPU %u shares its core: set %Ix\n", Prcb->Number, Prcb->MultiThreadProcessorSet);
}

CODE_SEG("INIT")
static
BOOLEAN
KiStartProcessor(
    _In_ ULONG ProcessorNumber)
{
    PAPINFO APInfo;
    PVOID KernelStack, DpcStack, FaultStack;
    KDESCRIPTOR BootGdt = {{0}, 0, 0}, BootIdt = {{0}, 0, 0};
    PKPROCESSOR_STATE State;
    ULONG Stalled;

    APInfo = ExAllocatePoolZero(NonPagedPool, sizeof(*APInfo), TAG_KERNEL);
    if (!APInfo)
        return FALSE;

    KernelStack = MmCreateKernelStack(FALSE, 0);
    DpcStack = MmCreateKernelStack(FALSE, 0);
    FaultStack = MmCreateKernelStack(FALSE, 0);
    if (!KernelStack || !DpcStack || !FaultStack)
        goto Cleanup;

    __sgdt(&BootGdt.Limit);
    __sidt(&BootIdt.Limit);
    RtlCopyMemory(APInfo->Gdt, BootGdt.Base, min(BootGdt.Limit + 1, sizeof(APInfo->Gdt)));
    RtlCopyMemory(APInfo->Idt, BootIdt.Base, min(BootIdt.Limit + 1, sizeof(APInfo->Idt)));

    KiInitializeProcessorBootStructures(ProcessorNumber,
                                        &APInfo->Pcr,
                                        APInfo->Gdt,
                                        APInfo->Idt,
                                        &APInfo->Tss,
                                        &APInfo->Thread.Tcb,
                                        KernelStack,
                                        DpcStack,
                                        FaultStack,
                                        FaultStack);

    /* What the trampoline loads before jumping to the kernel */
    State = &APInfo->Pcr.Prcb.ProcessorState;
    State->SpecialRegisters.Cr0 = __readcr0();
    State->SpecialRegisters.Cr3 = __readcr3();
    State->SpecialRegisters.Cr4 = __readcr4();
    State->SpecialRegisters.Gdtr.Base = APInfo->Gdt;
    State->SpecialRegisters.Gdtr.Limit = sizeof(APInfo->Gdt) - 1;
    State->SpecialRegisters.Idtr.Base = APInfo->Idt;
    State->SpecialRegisters.Idtr.Limit = sizeof(APInfo->Idt) - 1;
    State->ContextFrame.Rip = (ULONG64)KiSystemStartup;
    State->ContextFrame.Rsp = (ULONG64)KernelStack - 0x28;
    State->ContextFrame.Rcx = (ULONG64)KeLoaderBlock;

    KeLoaderBlock->KernelStack = (ULONG_PTR)KernelStack;
    KeLoaderBlock->Thread = (ULONG_PTR)&APInfo->Thread;
    KeLoaderBlock->Prcb = (ULONG_PTR)&APInfo->Pcr.Prcb;

    /* The new processor starts at HIGH_LEVEL and cannot allocate its own */
    ExInitProcessorPoolLookaside(ProcessorNumber);
    KeMemoryBarrier();

    if (!HalStartNextProcessor(KeLoaderBlock, State))
        goto Cleanup;

    /* Started processors clear this right before they enter their idle loop */
    for (Stalled = 0; KeLoaderBlock->Prcb != 0; Stalled += 50)
    {
        if (Stalled >= AP_START_TIMEOUT_US)
        {
            /* Not safe to free anything: it may still run */
            DPRINT1("Processor %lu started but never finished its initialization\n", ProcessorNumber);
            HalAbandonProcessor(ProcessorNumber);
            KeActiveProcessors &= ~AFFINITY_MASK(ProcessorNumber);
            KiProcessorBlock[ProcessorNumber] = NULL;
            KeNumberProcessors = (CCHAR)ProcessorNumber;
            KeLoaderBlock->Prcb = 0;
            return FALSE;
        }

        KeStallExecutionProcessor(50);
        KeMemoryBarrier();
    }

    return TRUE;

Cleanup:
    KeLoaderBlock->Prcb = 0;
    if (FaultStack) MmDeleteKernelStack(FaultStack, FALSE);
    if (DpcStack) MmDeleteKernelStack(DpcStack, FALSE);
    if (KernelStack) MmDeleteKernelStack(KernelStack, FALSE);
    ExFreePoolWithTag(APInfo, TAG_KERNEL);
    return FALSE;
}

CODE_SEG("INIT")
VOID
NTAPI
KeStartAllProcessors(VOID)
{
    ULONG ProcessorNumber, Limit = MAXIMUM_PROCESSORS;
    PCSTR Options = KeLoaderBlock ? KeLoaderBlock->LoadOptions : NULL;
    PCSTR Option;

    /* ONECPU and NUMPROC=n hold the application processors back */
    if (Options)
    {
        if (strstr(Options, "ONECPU"))
            Limit = 1;

        Option = strstr(Options, "NUMPROC=");
        if (Option && atol(Option + 8) > 0)
            Limit = min(Limit, (ULONG)atol(Option + 8));
    }

    for (ProcessorNumber = 1; ProcessorNumber < Limit; ProcessorNumber++)
    {
        if (!KiStartProcessor(ProcessorNumber))
            break;
    }

    DPRINT1("%u processor(s) running\n", KeNumberProcessors);

    /* The system process was created while only the boot processor was active */
    KeSetAffinityProcess(&PsInitialSystemProcess->Pcb, KeActiveProcessors);
}
