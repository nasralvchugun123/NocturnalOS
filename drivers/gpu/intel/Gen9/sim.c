/*
 * PROJECT:     NocturnalOS Intel Gen9 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A software model of the Gen9 GT, to test the driver in QEMU
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "gen9.h"

#define NDEBUG
#include <debug.h>

#if GEN9_SIMULATOR

/*
 * QEMU has no Intel GPU and a Windows host cannot pass one through, so this
 * file plays the GT. The driver binds to QEMU's "edu" test device
 * (-device edu, PCI 1234:11e8) and every register access goes here instead
 * of to BAR 0. What is modelled is what the driver relies on:
 *
 *   - forcewake (the acks follow the requests), engine reset (the RESET_CTL
 *     handshake, GDRST), STOP_RING and MODE_IDLE
 *   - interrupts: IIR/IMR/IER of the GT banks and the master control. A
 *     DPC plays the interrupt line and calls the ISR of the driver
 *   - the GGTT (the 8 byte entries the driver writes, in a buffer instead of
 *     the upper half of GTTMMADR) and the legacy 32 bit PPGTT of a context
 *   - execlists: ELSP, the context image (checked against the gen9 layout),
 *     the context status buffer in MMIO and in the HWSP, the ring head
 *     saved back on switch out
 *   - a command streamer per engine, in a thread of its own so it runs
 *     asynchronously like the hardware: MI_NOOP, MI_USER_INTERRUPT, MI_ARB_*,
 *     MI_BATCH_BUFFER_START (also chained) and _END, MI_STORE_DWORD_IMM,
 *     MI_LOAD_REGISTER_IMM, MI_FLUSH_DW and PIPE_CONTROL with their post-sync
 *     writes, XY_COLOR_BLT and XY_SRC_COPY_BLT (linear, 8/16/32 bpp, any ROP3)
 *   - errors: an unknown command, a page fault or a bad context image stop
 *     the engine with RING_EIR set and the CS master error interrupt, as an
 *     instruction error does on the hardware
 *
 * The GPU reaches memory only through the pages the driver registered: an
 * entry pointing anywhere else is a page fault here, where the hardware would
 * have scribbled over whatever page it was. Things the hardware would take
 * badly (an ELSP write while a context runs, a TLB invalidate without a
 * post-sync write, a CSB overflow...) are counted and logged as driver bugs.
 */

#define SIM_TAG                 'mSnI'
#define SIM_HASH_BITS           12
#define SIM_HASH_SIZE           (1 << SIM_HASH_BITS)
#define SIM_ROW_BYTES           (64 * 1024)     /* a source and a destination line */
#define SIM_MAX_DWORDS          64              /* the longest command taken */
#define SIM_YIELD_EVERY         4096            /* commands of one batch before a nap */
#define SIM_MAX_LOG             16              /* messages of each kind */

/* Command headers */
#define SIM_CLIENT(h)           ((h) >> 29)
#define SIM_CLIENT_MI           0
#define SIM_CLIENT_2D           2
#define SIM_CLIENT_3D           3
#define SIM_MI_OPCODE(h)        (((h) >> 23) & 0x3F)
#define SIM_2D_OPCODE(h)        (((h) >> 22) & 0x7F)
#define SIM_PIPE_CONTROL        0x7A000000
#define SIM_3D_HEADER_MASK      0xFFFF0000
#define SIM_BB_SECOND_LEVEL     (1 << 22)

#define SIM_MI_NOOP             0x00
#define SIM_MI_USER_INTERRUPT   0x02
#define SIM_MI_ARB_CHECK        0x05
#define SIM_MI_ARB_ON_OFF       0x08
#define SIM_MI_BB_END           0x0A
#define SIM_MI_STORE_DWORD_IMM  0x20
#define SIM_MI_LRI              0x22
#define SIM_MI_FLUSH_DW         0x26
#define SIM_MI_BB_START         0x31

#define SIM_BLT_COLOR           0x50
#define SIM_BLT_SRC_COPY        0x53

/* Engine registers, offsets from the base */
#define SIM_RING_TAIL           0x030
#define SIM_RING_HEAD           0x034
#define SIM_RING_START          0x038
#define SIM_RING_CTL            0x03C
#define SIM_RING_MI_MODE        0x09C
#define SIM_RING_EIR            0x0B0
#define SIM_RING_RESET_CTL      0x0D0
#define SIM_RING_ELSP           0x230
#define SIM_RING_CTX_CONTROL    0x244
#define SIM_RING_MODE           0x29C
#define SIM_RING_CSB_PTR        0x3A0

typedef enum _SIM_SPACE
{
    SimGgtt = 0,
    SimPpgtt
} SIM_SPACE;

typedef enum _SIM_RESULT
{
    SimDone = 0,
    SimHalt,                    /* an error stopped the engine */
    SimReset                    /* a reset (or the end) took the context away */
} SIM_RESULT, *PSIM_RESULT;

typedef struct _SIM_PAGE
{
    struct _SIM_PAGE *Next;
    PFN_NUMBER Pfn;
    PUCHAR Cpu;
} SIM_PAGE, *PSIM_PAGE;

typedef struct _SIM_ENGINE
{
    PGEN9_SIM Sim;
    ULONG Id;
    PCSTR Name;
    ULONG Base;
    ULONG IrqShift;
    ULONG ResetDomain;
    BOOLEAN IsRender;

    KEVENT Doorbell;
    PKTHREAD Thread;

    /* Under the sim lock */
    ULONG ElspIndex;
    ULONG ElspDw[4];
    BOOLEAN Pending;            /* ELSP has a context the thread did not take yet */
    ULONGLONG PendingDesc;
    BOOLEAN Running;            /* a context is in */
    BOOLEAN Halted;             /* an error stopped it: until the reset */
    ULONG CsbWrite;             /* last entry written, 7 after a reset */
    volatile LONG ResetCount;
    volatile BOOLEAN Parked;    /* STOP_RING holds it between two commands */

    /* The context of the thread */
    LONG Gen;                   /* ResetCount it was loaded under */
    ULONG Lrca;
    ULONG CtxId;
    ULONG RingStart;
    ULONG RingSize;
    ULONG Head;
    ULONG Tail;
    ULONGLONG Pdp[GEN9_PDPES];
    PUCHAR Row;

    /* Statistics */
    ULONGLONG Contexts;
    ULONGLONG Commands;
    ULONGLONG Batches;
    ULONGLONG Blits;
    ULONGLONG BlitBytes;
    ULONGLONG Interrupts;
    ULONG Errors;
    ULONG Resets;
} SIM_ENGINE, *PSIM_ENGINE;

struct _GEN9_SIM
{
    PGEN9_ADAPTER Adapter;
    KSPIN_LOCK Lock;            /* registers and the execlist state */
    PULONG Regs;
    PULONGLONG Gsm;
    ULONG GsmBytes;
    ULONG GttEntries;
    KSPIN_LOCK PageLock;
    PSIM_PAGE Hash[SIM_HASH_SIZE];
    ULONG Pages;
    volatile LONG Stop;
    volatile LONG IrqEnabled;
    KDPC IrqDpc;
    SIM_ENGINE Engine[GEN9_ENGINE_COUNT];
    volatile LONG Faults;
    volatile LONG Violations;
    volatile LONG ScratchHits;
};

typedef struct _SIM_ENGINE_INFO
{
    PCSTR Name;
    ULONG Base;
    ULONG IrqShift;
    ULONG ResetDomain;
    BOOLEAN IsRender;
} SIM_ENGINE_INFO;

static const SIM_ENGINE_INFO SimEngineInfo[GEN9_ENGINE_COUNT] =
{
    { "RCS", GEN9_RENDER_RING_BASE, GEN9_RCS_IRQ_SHIFT, GEN9_GRDOM_RENDER, TRUE },
    { "BCS", GEN9_BLT_RING_BASE,    GEN9_BCS_IRQ_SHIFT, GEN9_GRDOM_BLT,    FALSE },
};

#define SIM_REG(Sim, Register)  ((Sim)->Regs[(Register) / sizeof(ULONG)])

/* LOGGING ********************************************************************/

static
VOID
SimpViolation(
    _In_ PGEN9_SIM Sim,
    _In_ PCSTR Format,
    ...)
{
    CHAR Message[192];
    va_list Args;

    if (InterlockedIncrement(&Sim->Violations) > SIM_MAX_LOG)
        return;

    va_start(Args, Format);
    RtlStringCbVPrintfA(Message, sizeof(Message), Format, Args);
    va_end(Args);

    DPRINT1("Gen9 sim: the hardware would not like this: %s\n", Message);
}

/* PAGES THE GPU MAY REACH ****************************************************/

static
ULONG
SimpHash(
    _In_ PFN_NUMBER Pfn)
{
    ULONGLONG Key = (ULONGLONG)Pfn;

    return (ULONG)(((ULONG)Key ^ (ULONG)(Key >> 32)) * 2654435761u) >> (32 - SIM_HASH_BITS);
}

static
PUCHAR
SimpPageCpu(
    _In_ PGEN9_SIM Sim,
    _In_ PFN_NUMBER Pfn)
{
    PSIM_PAGE Page;
    PUCHAR Cpu = NULL;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Sim->PageLock, &OldIrql);
    for (Page = Sim->Hash[SimpHash(Pfn)]; Page; Page = Page->Next)
    {
        if (Page->Pfn == Pfn)
        {
            Cpu = Page->Cpu;
            break;
        }
    }
    KeReleaseSpinLock(&Sim->PageLock, OldIrql);

    return Cpu;
}

VOID
Gen9SimAddPage(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ PFN_NUMBER Pfn,
    _In_ PVOID Cpu)
{
    PGEN9_SIM Sim = Adapter->Sim;
    PSIM_PAGE Page;
    KIRQL OldIrql;
    ULONG Bucket;

    if (!Sim)
        return;

    Page = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Page), SIM_TAG);
    if (!Page)
    {
        DPRINT1("Gen9 sim: no memory, page 0x%Ix stays out of reach of the GPU\n", Pfn);
        return;
    }

    Page->Pfn = Pfn;
    Page->Cpu = Cpu;
    Bucket = SimpHash(Pfn);

    KeAcquireSpinLock(&Sim->PageLock, &OldIrql);
    Page->Next = Sim->Hash[Bucket];
    Sim->Hash[Bucket] = Page;
    Sim->Pages++;
    KeReleaseSpinLock(&Sim->PageLock, OldIrql);
}

VOID
Gen9SimRemovePage(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ PFN_NUMBER Pfn,
    _In_ PVOID Cpu)
{
    PGEN9_SIM Sim = Adapter->Sim;
    PSIM_PAGE *Link, Page = NULL;
    KIRQL OldIrql;

    if (!Sim)
        return;

    KeAcquireSpinLock(&Sim->PageLock, &OldIrql);
    for (Link = &Sim->Hash[SimpHash(Pfn)]; *Link; Link = &(*Link)->Next)
    {
        if ((*Link)->Pfn == Pfn && (*Link)->Cpu == Cpu)
        {
            Page = *Link;
            *Link = Page->Next;
            Sim->Pages--;
            break;
        }
    }
    KeReleaseSpinLock(&Sim->PageLock, OldIrql);

    if (Page)
        ExFreePoolWithTag(Page, SIM_TAG);
    else
        SimpViolation(Sim, "page 0x%Ix (%p) taken back but never given", Pfn, Cpu);
}

VOID
Gen9SimAddMemory(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ PVOID Cpu,
    _In_ ULONGLONG Phys,
    _In_ SIZE_T Size)
{
    SIZE_T i;

    if (!Adapter->Sim)
        return;

    for (i = 0; i < BYTES_TO_PAGES(Size); i++)
        Gen9SimAddPage(Adapter, (PFN_NUMBER)(Phys >> PAGE_SHIFT) + i, (PUCHAR)Cpu + i * PAGE_SIZE);
}

VOID
Gen9SimRemoveMemory(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ PVOID Cpu,
    _In_ ULONGLONG Phys,
    _In_ SIZE_T Size)
{
    SIZE_T i;

    if (!Adapter->Sim)
        return;

    for (i = 0; i < BYTES_TO_PAGES(Size); i++)
        Gen9SimRemovePage(Adapter, (PFN_NUMBER)(Phys >> PAGE_SHIFT) + i, (PUCHAR)Cpu + i * PAGE_SIZE);
}

/* INTERRUPTS *****************************************************************/

/* The live master register: what the banks hold and the control bit */
static
ULONG
SimpMasterLocked(
    _In_ PGEN9_SIM Sim)
{
    ULONG Iir0 = SIM_REG(Sim, GEN9_GT_IIR(0));
    ULONG Master = SIM_REG(Sim, GEN9_MASTER_IRQ) & GEN9_MASTER_IRQ_CONTROL;

    if (Iir0 & 0xFFFF)
        Master |= GEN9_MASTER_GT_RCS;
    if (Iir0 >> 16)
        Master |= GEN9_MASTER_GT_BCS;
    if (SIM_REG(Sim, GEN9_GT_IIR(1)))
        Master |= GEN9_MASTER_GT_VCS0;
    if (SIM_REG(Sim, GEN9_GT_IIR(2)))
        Master |= GEN9_MASTER_GT_PM;
    if (SIM_REG(Sim, GEN9_GT_IIR(3)))
        Master |= GEN9_MASTER_GT_VECS;

    return Master;
}

/* Is the line up? */
static
BOOLEAN
SimpIrqAssertedLocked(
    _In_ PGEN9_SIM Sim)
{
    ULONG Bank;

    if (!(SIM_REG(Sim, GEN9_MASTER_IRQ) & GEN9_MASTER_IRQ_CONTROL))
        return FALSE;

    for (Bank = 0; Bank < 4; Bank++)
    {
        if (SIM_REG(Sim, GEN9_GT_IIR(Bank)) & SIM_REG(Sim, GEN9_GT_IER(Bank)))
            return TRUE;
    }

    return FALSE;
}

/* The interrupt line: the ISR of the driver at DISPATCH_LEVEL */
static
VOID
NTAPI
SimpIrqDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PGEN9_SIM Sim = DeferredContext;
    BOOLEAN Asserted;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    if (!Sim->IrqEnabled)
        return;

    KeAcquireSpinLockAtDpcLevel(&Sim->Lock);
    Asserted = SimpIrqAssertedLocked(Sim);
    KeReleaseSpinLockFromDpcLevel(&Sim->Lock);

    /* The ISR writes the master control back: if more came meanwhile, this runs again */
    if (Asserted)
        Gen9IsrBody(Sim->Adapter);
}

/* An event of an engine: per-engine bits (user interrupt, error, context switch) */
static
VOID
SimpRaise(
    _In_ PSIM_ENGINE Engine,
    _In_ ULONG Bits)
{
    PGEN9_SIM Sim = Engine->Sim;
    BOOLEAN Asserted;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Sim->Lock, &OldIrql);
    Bits &= ~SIM_REG(Sim, GEN9_RING_IMR(Engine->Base));
    Bits = (Bits << Engine->IrqShift) & ~SIM_REG(Sim, GEN9_GT_IMR(0));
    SIM_REG(Sim, GEN9_GT_IIR(0)) |= Bits;
    Asserted = Bits && SimpIrqAssertedLocked(Sim);
    KeReleaseSpinLock(&Sim->Lock, OldIrql);

    if (Bits)
        Engine->Interrupts++;
    if (Asserted)
        KeInsertQueueDpc(&Sim->IrqDpc, NULL, NULL);
}

VOID
Gen9SimEnableInterrupt(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ BOOLEAN Enable)
{
    PGEN9_SIM Sim = Adapter->Sim;

    if (!Sim)
        return;

    InterlockedExchange(&Sim->IrqEnabled, Enable);
    if (Enable)
        KeInsertQueueDpc(&Sim->IrqDpc, NULL, NULL);
}

/* REGISTERS ******************************************************************/

static
PSIM_ENGINE
SimpEngineOf(
    _In_ PGEN9_SIM Sim,
    _In_ ULONG Register)
{
    ULONG i;

    for (i = 0; i < GEN9_ENGINE_COUNT; i++)
    {
        if (Register >= Sim->Engine[i].Base && Register < Sim->Engine[i].Base + 0x1000)
            return &Sim->Engine[i];
    }

    return NULL;
}

/* The upper 16 bits select what changes */
static
BOOLEAN
SimpIsMasked(
    _In_ PGEN9_SIM Sim,
    _In_ ULONG Register)
{
    PSIM_ENGINE Engine;
    ULONG Offset;

    if (Register == GEN9_FORCEWAKE_RENDER || Register == GEN9_FORCEWAKE_GT || Register == GEN9_FORCEWAKE_MEDIA)
        return TRUE;

    Engine = SimpEngineOf(Sim, Register);
    if (!Engine)
        return FALSE;

    Offset = Register - Engine->Base;
    return Offset == SIM_RING_MI_MODE || Offset == SIM_RING_MODE || Offset == SIM_RING_RESET_CTL ||
           Offset == SIM_RING_CTX_CONTROL || Offset == SIM_RING_CSB_PTR;
}

/* GDRST. Sim lock held */
static
VOID
SimpResetLocked(
    _In_ PGEN9_SIM Sim,
    _In_ ULONG Domains)
{
    ULONG i;

    for (i = 0; i < GEN9_ENGINE_COUNT; i++)
    {
        PSIM_ENGINE Engine = &Sim->Engine[i];
        ULONG Base = Engine->Base;

        if (!(Domains & (GEN9_GRDOM_FULL | Engine->ResetDomain)))
            continue;

        /* The thread drops whatever it does at its next look */
        InterlockedIncrement(&Engine->ResetCount);
        Engine->Pending = FALSE;
        Engine->Running = FALSE;
        Engine->Halted = FALSE;
        Engine->ElspIndex = 0;
        Engine->CsbWrite = 7;
        Engine->Resets++;

        SIM_REG(Sim, Base + SIM_RING_CSB_PTR) = 0x0707;
        SIM_REG(Sim, Base + SIM_RING_MODE) = 0;
        SIM_REG(Sim, Base + SIM_RING_MI_MODE) = 0;
        SIM_REG(Sim, GEN9_RING_EIR(Base)) = 0;
        SIM_REG(Sim, GEN9_RING_ESR(Base)) = 0;
        SIM_REG(Sim, GEN9_RING_HWS_PGA(Base)) = 0;
        SIM_REG(Sim, Base + SIM_RING_HEAD) = 0;
        SIM_REG(Sim, Base + SIM_RING_TAIL) = 0;
        SIM_REG(Sim, Base + SIM_RING_START) = 0;
        SIM_REG(Sim, Base + SIM_RING_CTL) = 0;
        SIM_REG(Sim, GEN9_RING_IMR(Base)) = 0xFFFFFFFF;
        SIM_REG(Sim, GEN9_RING_EMR(Base)) = 0xFFFFFFFF;
        SIM_REG(Sim, GEN9_RING_HWSTAM(Base)) = 0xFFFFFFFF;

        KeSetEvent(&Engine->Doorbell, IO_NO_INCREMENT, FALSE);
    }
}

/* The fourth dword written to ELSP submits. Sim lock held */
static
VOID
SimpSubmitLocked(
    _In_ PSIM_ENGINE Engine,
    _Out_ PBOOLEAN Doorbell)
{
    PGEN9_SIM Sim = Engine->Sim;
    ULONGLONG Desc0 = ((ULONGLONG)Engine->ElspDw[2] << 32) | Engine->ElspDw[3];
    ULONGLONG Desc1 = ((ULONGLONG)Engine->ElspDw[0] << 32) | Engine->ElspDw[1];

    if (!(SIM_REG(Sim, Engine->Base + SIM_RING_MODE) & GEN9_GFX_RUN_LIST_ENABLE))
    {
        SimpViolation(Sim, "%s: ELSP written outside execlist mode", Engine->Name);
        return;
    }

    if (Desc1 & GEN9_CTX_VALID)
        SimpViolation(Sim, "%s: element 1 of ELSP is not modelled", Engine->Name);

    if (!(Desc0 & GEN9_CTX_VALID))
        return;

    if (Engine->Running || Engine->Pending)
    {
        /* A lite restore on the hardware, with its workarounds: the driver avoids it */
        SimpViolation(Sim, "%s: ELSP written while a context is in", Engine->Name);
        return;
    }

    Engine->Pending = TRUE;
    Engine->PendingDesc = Desc0;
    *Doorbell = TRUE;
}

ULONG
Gen9SimRead(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG Register)
{
    PGEN9_SIM Sim = Adapter->Sim;
    PSIM_ENGINE Engine;
    KIRQL OldIrql;
    ULONG Value;

    if (Register >= GEN9_MMIO_SIZE || (Register & 3))
    {
        SimpViolation(Sim, "read of register 0x%lx", Register);
        return 0;
    }

    KeAcquireSpinLock(&Sim->Lock, &OldIrql);

    Value = SIM_REG(Sim, Register);

    if (Register == GEN9_MASTER_IRQ)
    {
        Value = SimpMasterLocked(Sim);
    }
    else if (Register == GEN9_GDRST)
    {
        /* Resets complete at once here */
        Value = 0;
    }
    else if ((Engine = SimpEngineOf(Sim, Register)) != NULL)
    {
        ULONG Offset = Register - Engine->Base;

        if (Offset == SIM_RING_MI_MODE)
        {
            /* Idle: nothing in, stopped between two commands, or hung on an error */
            Value &= ~GEN9_MI_MODE_IDLE;
            if (!Engine->Running || Engine->Parked || Engine->Halted)
                Value |= GEN9_MI_MODE_IDLE;
        }
        else if (Offset == SIM_RING_RESET_CTL)
        {
            Value &= ~GEN9_RESET_CTL_READY_TO_RESET;
            if (Value & GEN9_RESET_CTL_REQUEST_RESET)
                Value |= GEN9_RESET_CTL_READY_TO_RESET;
        }
        else if (Offset == SIM_RING_ELSP)
        {
            Value = 0;
        }
    }

    KeReleaseSpinLock(&Sim->Lock, OldIrql);
    return Value;
}

VOID
Gen9SimWrite(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG Register,
    _In_ ULONG Value)
{
    PGEN9_SIM Sim = Adapter->Sim;
    PSIM_ENGINE Engine = NULL;
    BOOLEAN Doorbell = FALSE, Asserted = FALSE;
    KIRQL OldIrql;
    ULONG Old;

    if (Register >= GEN9_MMIO_SIZE || (Register & 3))
    {
        SimpViolation(Sim, "write of 0x%lx to register 0x%lx", Value, Register);
        return;
    }

    KeAcquireSpinLock(&Sim->Lock, &OldIrql);

    Old = SIM_REG(Sim, Register);
    if (SimpIsMasked(Sim, Register))
        SIM_REG(Sim, Register) = (Old & ~(Value >> 16)) | (Value & (Value >> 16) & 0xFFFF);
    else
        SIM_REG(Sim, Register) = Value;

    if (Register == GEN9_FORCEWAKE_RENDER)
    {
        SIM_REG(Sim, GEN9_FORCEWAKE_ACK_RENDER) = SIM_REG(Sim, Register) & 0xFFFF;
    }
    else if (Register == GEN9_FORCEWAKE_GT)
    {
        SIM_REG(Sim, GEN9_FORCEWAKE_ACK_GT) = SIM_REG(Sim, Register) & 0xFFFF;
    }
    else if (Register == GEN9_FORCEWAKE_MEDIA)
    {
        SIM_REG(Sim, GEN9_FORCEWAKE_ACK_MEDIA) = SIM_REG(Sim, Register) & 0xFFFF;
    }
    else if (Register == GEN9_MASTER_IRQ)
    {
        SIM_REG(Sim, Register) = Value & GEN9_MASTER_IRQ_CONTROL;
        Asserted = SimpIrqAssertedLocked(Sim);
    }
    else if (Register >= GEN9_GT_ISR(0) && Register < GEN9_GT_ISR(4))
    {
        switch (Register & 0xF)
        {
            case 0x0:   /* ISR: read only */
                SIM_REG(Sim, Register) = Old;
                break;
            case 0x8:   /* IIR: a 1 clears */
                SIM_REG(Sim, Register) = Old & ~Value;
                break;
            default:    /* IMR, IER */
                Asserted = SimpIrqAssertedLocked(Sim);
                break;
        }
    }
    else if (Register == GEN9_GDRST)
    {
        SimpResetLocked(Sim, Value);
        SIM_REG(Sim, Register) = 0;
    }
    else if ((Engine = SimpEngineOf(Sim, Register)) != NULL)
    {
        ULONG Offset = Register - Engine->Base;

        switch (Offset)
        {
            case SIM_RING_ELSP:
                SIM_REG(Sim, Register) = 0;
                Engine->ElspDw[Engine->ElspIndex++] = Value;
                if (Engine->ElspIndex == 4)
                {
                    Engine->ElspIndex = 0;
                    SimpSubmitLocked(Engine, &Doorbell);
                }
                break;

            case 0x0B0:     /* RING_EIR: a 1 clears */
                SIM_REG(Sim, Register) = Old & ~Value;
                break;

            case SIM_RING_CSB_PTR:
                /* Both pointers are writable by software on gen9 */
                Engine->CsbWrite = SIM_REG(Sim, Register) & GEN9_CSB_WRITE_PTR_MASK;
                break;

            case SIM_RING_TAIL:
            case SIM_RING_HEAD:
            case SIM_RING_START:
            case SIM_RING_CTL:
                if (SIM_REG(Sim, Engine->Base + SIM_RING_MODE) & GEN9_GFX_RUN_LIST_ENABLE)
                    SimpViolation(Sim, "%s: ring register 0x%lx written in execlist mode", Engine->Name, Offset);
                break;

            default:
                break;
        }
    }

    KeReleaseSpinLock(&Sim->Lock, OldIrql);

    if (Doorbell)
        KeSetEvent(&Engine->Doorbell, IO_NO_INCREMENT, FALSE);
    if (Asserted)
        KeInsertQueueDpc(&Sim->IrqDpc, NULL, NULL);
}

PVOID
Gen9SimGsm(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG Bytes)
{
    PGEN9_SIM Sim = Adapter->Sim;

    return (Sim && Bytes == Sim->GsmBytes) ? Sim->Gsm : NULL;
}

/* ERRORS *********************************************************************/

/* The engine stops as on an instruction error, until the reset */
static
SIM_RESULT
SimpHalt(
    _In_ PSIM_ENGINE Engine,
    _In_ ULONG Header,
    _In_ PCSTR Reason)
{
    PGEN9_SIM Sim = Engine->Sim;
    BOOLEAN Report = FALSE, First = FALSE;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Sim->Lock, &OldIrql);
    if (Engine->Gen == Engine->ResetCount && !Engine->Halted)
    {
        Engine->Halted = TRUE;
        SIM_REG(Sim, GEN9_RING_EIR(Engine->Base)) |= GEN9_ERROR_INSTRUCTION;
        SIM_REG(Sim, GEN9_RING_ESR(Engine->Base)) |= GEN9_ERROR_INSTRUCTION;
        SIM_REG(Sim, GEN9_RING_IPEHR(Engine->Base)) = Header;
        Report = !(SIM_REG(Sim, GEN9_RING_EMR(Engine->Base)) & GEN9_ERROR_INSTRUCTION);
        First = (++Engine->Errors <= SIM_MAX_LOG);
    }
    KeReleaseSpinLock(&Sim->Lock, OldIrql);

    if (First)
        DPRINT1("Gen9 sim: %s stops at header 0x%08lx: %s\n", Engine->Name, Header, Reason);

    if (Report)
        SimpRaise(Engine, GEN9_GT_CS_MASTER_ERROR_INTERRUPT);

    return SimHalt;
}

/* MEMORY *********************************************************************/

/* The processor view of a GPU address, NULL with Why set if there is none */
static
PUCHAR
SimpTranslate(
    _In_ PSIM_ENGINE Engine,
    _In_ SIM_SPACE Space,
    _In_ ULONGLONG Gpu,
    _In_ BOOLEAN Write,
    _Out_ PCSTR *Why)
{
    PGEN9_SIM Sim = Engine->Sim;
    ULONGLONG Pte;
    PUCHAR Cpu;

    if (Space == SimGgtt)
    {
        ULONGLONG Index = Gpu >> PAGE_SHIFT;

        if (Index >= Sim->GttEntries)
        {
            *Why = "beyond the GGTT";
            return NULL;
        }

        Pte = ((volatile ULONGLONG *)Sim->Gsm)[Index];
        if (!(Pte & GEN9_PAGE_PRESENT))
        {
            *Why = "GGTT entry not present";
            return NULL;
        }
    }
    else
    {
        PULONGLONG Pd, Pt;
        ULONGLONG Pde;

        if (Gpu >> 32)
        {
            *Why = "beyond the 32 bit PPGTT";
            return NULL;
        }

        Pd = (PULONGLONG)SimpPageCpu(Sim, (PFN_NUMBER)((Engine->Pdp[(Gpu >> 30) & 3] & GEN9_PTE_ADDRESS_MASK) >> PAGE_SHIFT));
        if (!Pd)
        {
            *Why = "the page directory is not memory the driver gave the GPU";
            return NULL;
        }

        Pde = Pd[(Gpu >> 21) & (GEN9_PDES - 1)];
        if (!(Pde & GEN9_PAGE_PRESENT))
        {
            *Why = "PDE not present";
            return NULL;
        }

        Pt = (PULONGLONG)SimpPageCpu(Sim, (PFN_NUMBER)((Pde & GEN9_PTE_ADDRESS_MASK) >> PAGE_SHIFT));
        if (!Pt)
        {
            *Why = "the page table is not memory the driver gave the GPU";
            return NULL;
        }

        Pte = Pt[(Gpu >> PAGE_SHIFT) & (GEN9_PTES - 1)];
        if (!(Pte & GEN9_PAGE_PRESENT))
        {
            *Why = "PPGTT entry not present";
            return NULL;
        }

        if (Write && !(Pte & GEN9_PAGE_RW))
        {
            *Why = "write to a read only page";
            return NULL;
        }
    }

    Cpu = SimpPageCpu(Sim, (PFN_NUMBER)((Pte & GEN9_PTE_ADDRESS_MASK) >> PAGE_SHIFT));
    if (!Cpu)
    {
        *Why = "the entry points at a page the driver never gave the GPU";
        return NULL;
    }

    /* Legal for the hardware, but nothing is mapped there: an address the driver got wrong */
    if (Cpu == (PUCHAR)Sim->Adapter->Scratch.Cpu &&
        InterlockedIncrement(&Sim->ScratchHits) <= SIM_MAX_LOG)
    {
        DPRINT1("Gen9 sim: %s %s the scratch page at %s 0x%I64x\n", Engine->Name,
                Write ? "writes" : "reads", (Space == SimGgtt) ? "GGTT" : "PPGTT", Gpu);
    }

    return Cpu + (ULONG)(Gpu & (PAGE_SIZE - 1));
}

/* Page by page. A fault halts the engine, unless it is not a command's doing */
static
BOOLEAN
SimpAccess(
    _In_ PSIM_ENGINE Engine,
    _In_ SIM_SPACE Space,
    _In_ ULONGLONG Gpu,
    _Inout_updates_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _In_ BOOLEAN Write,
    _In_ BOOLEAN Command)
{
    PUCHAR Data = Buffer;

    while (Length)
    {
        ULONG Chunk = min(Length, PAGE_SIZE - (ULONG)(Gpu & (PAGE_SIZE - 1)));
        PCSTR Why = NULL;
        PUCHAR Cpu = SimpTranslate(Engine, Space, Gpu, Write, &Why);

        if (!Cpu)
        {
            InterlockedIncrement(&Engine->Sim->Faults);
            if (Command)
            {
                if (Engine->Errors < SIM_MAX_LOG)
                {
                    DPRINT1("Gen9 sim: %s page fault, %s %s 0x%I64x: %s\n", Engine->Name,
                            Write ? "write to" : "read of", (Space == SimGgtt) ? "GGTT" : "PPGTT", Gpu, Why);
                }
                SimpHalt(Engine, 0, "page fault");
            }
            else
            {
                SimpViolation(Engine->Sim, "%s: %s GGTT 0x%I64x: %s", Engine->Name,
                              Write ? "write to" : "read of", Gpu, Why);
            }
            return FALSE;
        }

        if (Write)
            RtlCopyMemory(Cpu, Data, Chunk);
        else
            RtlCopyMemory(Data, Cpu, Chunk);

        Data += Chunk;
        Gpu += Chunk;
        Length -= Chunk;
    }

    return TRUE;
}

#define SimpRead(e, s, g, b, l)     SimpAccess((e), (s), (g), (b), (l), FALSE, TRUE)
#define SimpWrite(e, s, g, b, l)    SimpAccess((e), (s), (g), (PVOID)(b), (l), TRUE, TRUE)

/* CONTEXTS *******************************************************************/

/* Out of ELSP into the engine: the register state page of the image */
static
BOOLEAN
SimpLoadContext(
    _In_ PSIM_ENGINE Engine,
    _In_ ULONGLONG Desc)
{
    PGEN9_SIM Sim = Engine->Sim;
    ULONG Regs[GEN9_CTX_R_PWR_CLK_STATE + 2];
    ULONG Base = Engine->Base, Ctl, n;
    KIRQL OldIrql;

    Engine->Lrca = (ULONG)Desc & ~(PAGE_SIZE - 1);
    Engine->CtxId = (ULONG)(Desc >> 32);

    if (((Desc >> GEN9_CTX_ADDRESSING_MODE_SHIFT) & 3) != GEN9_CTX_LEGACY_32B)
    {
        SimpHalt(Engine, 0, "only legacy 32 bit contexts are modelled");
        return FALSE;
    }

    if (!SimpRead(Engine, SimGgtt, Engine->Lrca + GEN9_LRC_STATE_PN * PAGE_SIZE, Regs, sizeof(Regs)))
        return FALSE;

    /* The layout of gen9_xcs_offsets and gen9_rcs_offsets in i915 */
    if ((Regs[GEN9_CTX_LRI_HEADER_0] & ~GEN9_MI_LRI_FORCE_POSTED) != GEN9_MI_LOAD_REGISTER_IMM(14) ||
        Regs[GEN9_CTX_CONTEXT_CONTROL] != GEN9_RING_CONTEXT_CONTROL(Base) ||
        Regs[GEN9_CTX_RING_HEAD] != GEN9_RING_HEAD(Base) ||
        Regs[GEN9_CTX_RING_TAIL] != GEN9_RING_TAIL(Base) ||
        Regs[GEN9_CTX_RING_START] != GEN9_RING_START(Base) ||
        Regs[GEN9_CTX_RING_CTL] != GEN9_RING_CTL(Base) ||
        Regs[GEN9_CTX_BB_STATE] != GEN9_RING_BBSTATE(Base) ||
        (Regs[GEN9_CTX_LRI_HEADER_1] & ~GEN9_MI_LRI_FORCE_POSTED) != GEN9_MI_LOAD_REGISTER_IMM(9) ||
        Regs[GEN9_CTX_TIMESTAMP] != GEN9_RING_CTX_TIMESTAMP(Base))
    {
        SimpHalt(Engine, 0, "the context image is not laid out like a gen9 one");
        return FALSE;
    }

    if (Engine->IsRender &&
        (Regs[GEN9_CTX_LRI_HEADER_2] != GEN9_MI_LOAD_REGISTER_IMM(1) ||
         Regs[GEN9_CTX_R_PWR_CLK_STATE] != GEN9_R_PWR_CLK_STATE))
    {
        SimpViolation(Sim, "RCS: no R_PWR_CLK_STATE in the context image");
    }

    for (n = 0; n < GEN9_PDPES; n++)
    {
        ULONG Index = GEN9_CTX_PDP0_UDW - 4 * n;

        if (Regs[Index] != GEN9_RING_PDP_UDW(Base, n) || Regs[Index + 2] != GEN9_RING_PDP_LDW(Base, n))
        {
            SimpHalt(Engine, 0, "the PDP registers of the context image are off");
            return FALSE;
        }

        Engine->Pdp[n] = ((ULONGLONG)Regs[Index + 1] << 32) | Regs[Index + 3];
    }

    Ctl = Regs[GEN9_CTX_RING_CTL + 1];
    if (!(Ctl & GEN9_RING_VALID))
    {
        SimpHalt(Engine, 0, "the ring of the context is not valid");
        return FALSE;
    }

    Engine->RingSize = (Ctl & 0x001FF000) + PAGE_SIZE;
    Engine->RingStart = Regs[GEN9_CTX_RING_START + 1] & ~(PAGE_SIZE - 1);
    Engine->Head = (Regs[GEN9_CTX_RING_HEAD + 1] & 0x001FFFFC) % Engine->RingSize;
    Engine->Tail = (Regs[GEN9_CTX_RING_TAIL + 1] & 0x001FFFF8) % Engine->RingSize;

    if (!(Regs[GEN9_CTX_CONTEXT_CONTROL + 1] & GEN9_CTX_CTRL_ENGINE_CTX_RESTORE_INHIBIT))
    {
        /* Fine for the hardware with a saved image; there is none in this model */
        SimpViolation(Sim, "%s: the engine state of the context is restored", Engine->Name);
    }

    /* What the engine shows of the context */
    KeAcquireSpinLock(&Sim->Lock, &OldIrql);
    SIM_REG(Sim, Base + SIM_RING_HEAD) = Engine->Head;
    SIM_REG(Sim, Base + SIM_RING_TAIL) = Engine->Tail;
    SIM_REG(Sim, Base + SIM_RING_START) = Engine->RingStart;
    SIM_REG(Sim, Base + SIM_RING_CTL) = Ctl;
    KeReleaseSpinLock(&Sim->Lock, OldIrql);

    return TRUE;
}

/* The ring head goes back into the image when the context switches out */
static
BOOLEAN
SimpSaveContext(
    _In_ PSIM_ENGINE Engine)
{
    return SimpWrite(Engine, SimGgtt,
                     Engine->Lrca + GEN9_LRC_STATE_PN * PAGE_SIZE + (GEN9_CTX_RING_HEAD + 1) * sizeof(ULONG),
                     &Engine->Head, sizeof(ULONG));
}

/* An entry of the context status buffer. FALSE if a reset took the context meanwhile */
static
BOOLEAN
SimpCsbEvent(
    _In_ PSIM_ENGINE Engine,
    _In_ ULONG Status)
{
    PGEN9_SIM Sim = Engine->Sim;
    ULONG Base = Engine->Base, Next, Read, Unread, Hwsp, Mirror[2];
    KIRQL OldIrql;

    KeAcquireSpinLock(&Sim->Lock, &OldIrql);

    if (Sim->Stop || Engine->Gen != Engine->ResetCount)
    {
        KeReleaseSpinLock(&Sim->Lock, OldIrql);
        return FALSE;
    }

    if (Status & GEN9_CTX_STATUS_ACTIVE_IDLE)
        Engine->Running = FALSE;

    Read = (SIM_REG(Sim, Base + SIM_RING_CSB_PTR) & GEN9_CSB_READ_PTR_MASK) >> 8;
    Next = (Engine->CsbWrite >= GEN9_CSB_ENTRIES) ? 0 : (Engine->CsbWrite + 1) % GEN9_CSB_ENTRIES;
    Unread = (Engine->CsbWrite >= GEN9_CSB_ENTRIES || Read >= GEN9_CSB_ENTRIES) ? 0 :
             (Engine->CsbWrite + GEN9_CSB_ENTRIES - Read) % GEN9_CSB_ENTRIES;

    SIM_REG(Sim, GEN9_RING_CONTEXT_STATUS_BUF_LO(Base, Next)) = Status;
    SIM_REG(Sim, GEN9_RING_CONTEXT_STATUS_BUF_HI(Base, Next)) = Engine->CtxId;
    SIM_REG(Sim, Base + SIM_RING_CSB_PTR) = (SIM_REG(Sim, Base + SIM_RING_CSB_PTR) & ~GEN9_CSB_WRITE_PTR_MASK) | Next;
    Engine->CsbWrite = Next;
    Hwsp = SIM_REG(Sim, GEN9_RING_HWS_PGA(Base));

    KeReleaseSpinLock(&Sim->Lock, OldIrql);

    if (Unread == GEN9_CSB_ENTRIES - 1)
        SimpViolation(Sim, "%s: the context status buffer overflows", Engine->Name);

    /* Gen8+ mirrors the buffer in the HWSP */
    Mirror[0] = Status;
    Mirror[1] = Engine->CtxId;
    SimpAccess(Engine, SimGgtt, Hwsp + (GEN9_HWS_CSB_BUF0_INDEX + 2 * Next) * sizeof(ULONG),
               Mirror, sizeof(Mirror), TRUE, FALSE);
    SimpAccess(Engine, SimGgtt, Hwsp + GEN9_HWS_CSB_WRITE_INDEX * sizeof(ULONG),
               &Next, sizeof(Next), TRUE, FALSE);

    SimpRaise(Engine, GEN9_GT_CONTEXT_SWITCH_INTERRUPT);
    return TRUE;
}

/* COMMANDS *******************************************************************/

/* Between two commands: a reset or the end takes the context, STOP_RING parks it */
static
BOOLEAN
SimpCheckpoint(
    _In_ PSIM_ENGINE Engine)
{
    PGEN9_SIM Sim = Engine->Sim;
    LARGE_INTEGER Nap;

    for (;;)
    {
        if (Sim->Stop || Engine->ResetCount != Engine->Gen)
        {
            Engine->Parked = FALSE;
            return FALSE;
        }

        if (!(((volatile ULONG *)Sim->Regs)[(Engine->Base + SIM_RING_MI_MODE) / sizeof(ULONG)] &
              GEN9_MI_MODE_STOP_RING))
        {
            break;
        }

        Engine->Parked = TRUE;
        Nap.QuadPart = -10000;      /* 1 ms */
        KeDelayExecutionThread(KernelMode, FALSE, &Nap);
    }

    Engine->Parked = FALSE;
    return TRUE;
}

static
BOOLEAN
SimpCommandLength(
    _In_ ULONG Header,
    _Out_ PULONG Length)
{
    ULONG Opcode;

    switch (SIM_CLIENT(Header))
    {
        case SIM_CLIENT_MI:
            Opcode = SIM_MI_OPCODE(Header);
            if (Opcode < 0x10)
                *Length = 1;
            else if (Opcode == SIM_MI_STORE_DWORD_IMM || Opcode == SIM_MI_FLUSH_DW)
                *Length = (Header & 0x3F) + 2;
            else
                *Length = (Header & 0xFF) + 2;
            return TRUE;

        case SIM_CLIENT_2D:
        case SIM_CLIENT_3D:
            *Length = (Header & 0xFF) + 2;
            return TRUE;

        default:
            *Length = 1;
            return FALSE;
    }
}

static
ULONGLONG
SimpTimestamp(VOID)
{
    /* 100 ns units: the real one ticks at 12 MHz, close enough to tell order */
    return KeQueryInterruptTime();
}

static
SIM_RESULT
SimpStoreDword(
    _In_ PSIM_ENGINE Engine,
    _In_reads_(Length) const ULONG *Cs,
    _In_ ULONG Length,
    _In_ BOOLEAN Privileged)
{
    SIM_SPACE Space = (Cs[0] & GEN9_MI_USE_GGTT) ? SimGgtt : SimPpgtt;
    ULONGLONG Address = Cs[1] | ((ULONGLONG)(Cs[2] & 0xFFFF) << 32);

    if (Length != 4 && Length != 5)
        return SimpHalt(Engine, Cs[0], "MI_STORE_DWORD_IMM of a wrong length");
    if (Space == SimGgtt && !Privileged)
        return SimpHalt(Engine, Cs[0], "a GGTT store from a batch that is not privileged");
    if (Address & 3)
        return SimpHalt(Engine, Cs[0], "MI_STORE_DWORD_IMM to a misaligned address");

    return SimpWrite(Engine, Space, Address, &Cs[3], (Length - 3) * sizeof(ULONG)) ? SimDone : SimHalt;
}

static
SIM_RESULT
SimpLoadRegisters(
    _In_ PSIM_ENGINE Engine,
    _In_reads_(Length) const ULONG *Cs,
    _In_ ULONG Length)
{
    ULONG i;

    if (!(Length & 1))
        return SimpHalt(Engine, Cs[0], "MI_LOAD_REGISTER_IMM of an even length");

    for (i = 1; i + 1 < Length; i += 2)
        Gen9SimWrite(Engine->Sim->Adapter, Cs[i] & 0x007FFFFC, Cs[i + 1]);

    return SimDone;
}

/* The post-sync write of MI_FLUSH_DW and PIPE_CONTROL */
static
SIM_RESULT
SimpPostSync(
    _In_ PSIM_ENGINE Engine,
    _In_ ULONG Header,
    _In_ ULONG Op,
    _In_ SIM_SPACE Space,
    _In_ ULONGLONG Address,
    _In_ ULONGLONG Immediate,
    _In_ ULONG Bytes)
{
    ULONGLONG Data = (Op == 1) ? Immediate : SimpTimestamp();

    if (Op == 2 && !Engine->IsRender)
        return SimpHalt(Engine, Header, "a post-sync op that MI_FLUSH_DW does not have");
    if (Address & (Bytes - 1))
        return SimpHalt(Engine, Header, "a misaligned post-sync write");

    return SimpWrite(Engine, Space, Address, &Data, Bytes) ? SimDone : SimHalt;
}

static
SIM_RESULT
SimpFlushDw(
    _In_ PSIM_ENGINE Engine,
    _In_reads_(Length) const ULONG *Cs,
    _In_ ULONG Length)
{
    ULONG Op = (Cs[0] >> 14) & 3;
    ULONGLONG Address, Immediate;
    SIM_SPACE Space;

    if (Length != 4 && Length != 5)
        return SimpHalt(Engine, Cs[0], "MI_FLUSH_DW of a wrong length");

    /* Nothing is cached here: a flush alone has nothing to do */
    if (!Op)
        return SimDone;

    if (Cs[0] & GEN9_MI_FLUSH_DW_STORE_INDEX)
    {
        /* Into the per-process HWSP, page 0 of the context */
        Space = SimGgtt;
        Address = Engine->Lrca + (Cs[1] & 0xFF8);
    }
    else
    {
        Space = (Cs[1] & GEN9_MI_FLUSH_DW_USE_GTT) ? SimGgtt : SimPpgtt;
        Address = (Cs[1] & ~7u) | ((ULONGLONG)(Cs[2] & 0xFFFF) << 32);
        if (Cs[1] & (1 << 5))
            SimpViolation(Engine->Sim, "%s: MI_FLUSH_DW address 0x%lx has bit 5 set", Engine->Name, Cs[1]);
    }

    Immediate = Cs[3] | ((Length == 5) ? ((ULONGLONG)Cs[4] << 32) : 0);
    return SimpPostSync(Engine, Cs[0], Op, Space, Address, Immediate,
                        (Op == 3 || Length == 5) ? 8 : 4);
}

static
SIM_RESULT
SimpPipeControl(
    _In_ PSIM_ENGINE Engine,
    _In_reads_(Length) const ULONG *Cs,
    _In_ ULONG Length)
{
    ULONG Flags = Cs[1], Op;
    ULONGLONG Address;
    SIM_SPACE Space;

    if (Length != 6)
        return SimpHalt(Engine, Cs[0], "PIPE_CONTROL of a wrong length");

    Op = (Flags >> 14) & 3;

    if ((Flags & GEN9_PIPE_CONTROL_TLB_INVALIDATE) && !Op)
        SimpViolation(Engine->Sim, "RCS: PIPE_CONTROL invalidates the TLBs without a post-sync write");
    if ((Flags & GEN9_PIPE_CONTROL_TLB_INVALIDATE) && !(Flags & GEN9_PIPE_CONTROL_CS_STALL))
        SimpViolation(Engine->Sim, "RCS: PIPE_CONTROL invalidates the TLBs without a CS stall");

    if (!Op)
        return SimDone;

    if (Flags & GEN9_PIPE_CONTROL_STORE_DATA_INDEX)
    {
        Space = SimGgtt;
        Address = Engine->Lrca + (Cs[2] & 0xFF8);
    }
    else
    {
        Space = (Flags & GEN9_PIPE_CONTROL_GLOBAL_GTT_IVB) ? SimGgtt : SimPpgtt;
        Address = (Cs[2] & ~3u) | ((ULONGLONG)(Cs[3] & 0xFFFF) << 32);
    }

    return SimpPostSync(Engine, Cs[0], Op, Space, Address,
                        Cs[4] | ((ULONGLONG)Cs[5] << 32), (Address & 7) ? 4 : 8);
}

/* ROP3: bit (P << 2 | S << 1 | D) of the code is the result for those inputs */
static
ULONG
SimpRop3(
    _In_ UCHAR Rop,
    _In_ ULONG D,
    _In_ ULONG S,
    _In_ ULONG P)
{
    ULONG Result = 0, i;

    for (i = 0; i < 8; i++)
    {
        if (Rop & (1 << i))
            Result |= ((i & 4) ? P : ~P) & ((i & 2) ? S : ~S) & ((i & 1) ? D : ~D);
    }

    return Result;
}

/* XY_COLOR_BLT and XY_SRC_COPY_BLT of linear surfaces, through the PPGTT */
static
SIM_RESULT
SimpBlt(
    _In_ PSIM_ENGINE Engine,
    _In_ ULONG Header,
    _In_ ULONG Br13,
    _In_ ULONG DstTopLeft,
    _In_ ULONG DstBottomRight,
    _In_ ULONGLONG Dst,
    _In_ BOOLEAN UseSource,
    _In_ ULONG SrcTopLeft,
    _In_ LONG SrcPitch,
    _In_ ULONGLONG Src,
    _In_ ULONG Color)
{
    LONG DstPitch = (SHORT)(Br13 & 0xFFFF);
    UCHAR Rop = (UCHAR)(Br13 >> 16);
    ULONG Depth = (Br13 >> 24) & 3;
    ULONG Cpp = (Depth == 0) ? 1 : (Depth == 3) ? 4 : 2;
    LONG X1 = DstTopLeft & 0xFFFF, Y1 = DstTopLeft >> 16;
    LONG X2 = DstBottomRight & 0xFFFF, Y2 = DstBottomRight >> 16;
    LONG SrcX = SrcTopLeft & 0xFFFF, SrcY = SrcTopLeft >> 16;
    PUCHAR DstRow = Engine->Row, SrcRow = Engine->Row + SIM_ROW_BYTES / 2;
    ULONG Width, Height, RowBytes, WriteMask, Pattern, i, x;
    BOOLEAN NeedDst, NeedSrc, BottomUp = FALSE;

    if (X2 <= X1 || Y2 <= Y1)
        return SimDone;

    Width = X2 - X1;
    Height = Y2 - Y1;
    RowBytes = Width * Cpp;
    if (RowBytes > SIM_ROW_BYTES / 2)
        return SimpHalt(Engine, Header, "a blt wider than the model takes");

    /* Which inputs the ROP looks at */
    NeedDst = ((Rop >> 1) & 0x55) != (Rop & 0x55);
    NeedSrc = ((Rop >> 2) & 0x33) != (Rop & 0x33);
    if (NeedSrc && !UseSource)
        return SimpHalt(Engine, Header, "a ROP with a source on XY_COLOR_BLT");

    /* 32 bpp write enables: RGB is 23:0, alpha 31:24 */
    WriteMask = 0xFFFFFFFF;
    if (Cpp == 4)
    {
        WriteMask = ((Header & GEN9_BLT_WRITE_RGB) ? 0x00FFFFFF : 0) |
                    ((Header & GEN9_BLT_WRITE_A) ? 0xFF000000 : 0);
        if (WriteMask != 0xFFFFFFFF)
            NeedDst = TRUE;
    }

    Pattern = (Cpp == 1) ? (Color & 0xFF) * 0x01010101 :
              (Cpp == 2) ? (Color & 0xFFFF) * 0x00010001 : Color;

    /* Overlapping copies in one surface: bottom up when the destination is below */
    if (UseSource && NeedSrc)
    {
        LONGLONG DstFirst = (LONGLONG)Dst + (LONGLONG)Y1 * DstPitch + (LONGLONG)X1 * Cpp;
        LONGLONG SrcFirst = (LONGLONG)Src + (LONGLONG)SrcY * SrcPitch + (LONGLONG)SrcX * Cpp;

        BottomUp = (DstFirst > SrcFirst);
    }

    for (i = 0; i < Height; i++)
    {
        ULONG y = BottomUp ? Height - 1 - i : i;
        ULONGLONG DstLine = Dst + (LONGLONG)(Y1 + (LONG)y) * DstPitch + (ULONGLONG)X1 * Cpp;

        if ((i & 63) == 0 && !SimpCheckpoint(Engine))
            return SimReset;

        if (NeedSrc)
        {
            ULONGLONG SrcLine = Src + (LONGLONG)(SrcY + (LONG)y) * SrcPitch + (ULONGLONG)SrcX * Cpp;

            if (!SimpRead(Engine, SimPpgtt, SrcLine, SrcRow, RowBytes))
                return SimHalt;
        }

        if (!NeedDst && Rop == 0xCC)
        {
            /* SRCCOPY, the present */
            if (!SimpWrite(Engine, SimPpgtt, DstLine, SrcRow, RowBytes))
                return SimHalt;
        }
        else
        {
            if (NeedDst && !SimpRead(Engine, SimPpgtt, DstLine, DstRow, RowBytes))
                return SimHalt;

            for (x = 0; x < Width; x++)
            {
                ULONG D = 0, S = 0, R;

                if (NeedDst)
                    RtlCopyMemory(&D, DstRow + x * Cpp, Cpp);
                if (NeedSrc)
                    RtlCopyMemory(&S, SrcRow + x * Cpp, Cpp);

                R = (Rop == 0xF0) ? Pattern : SimpRop3(Rop, D, S, Pattern);
                R = (R & WriteMask) | (D & ~WriteMask);
                RtlCopyMemory(DstRow + x * Cpp, &R, Cpp);
            }

            if (!SimpWrite(Engine, SimPpgtt, DstLine, DstRow, RowBytes))
                return SimHalt;
        }

        Engine->BlitBytes += RowBytes;
    }

    Engine->Blits++;
    return SimDone;
}

static
SIM_RESULT
SimpCommand(
    _In_ PSIM_ENGINE Engine,
    _In_reads_(Length) const ULONG *Cs,
    _In_ ULONG Length,
    _In_ BOOLEAN Privileged)
{
    ULONG Header = Cs[0];

    Engine->Commands++;

    switch (SIM_CLIENT(Header))
    {
        case SIM_CLIENT_MI:
            switch (SIM_MI_OPCODE(Header))
            {
                case SIM_MI_NOOP:
                case SIM_MI_ARB_CHECK:
                case SIM_MI_ARB_ON_OFF:
                    return SimDone;

                case SIM_MI_USER_INTERRUPT:
                    SimpRaise(Engine, GEN9_GT_RENDER_USER_INTERRUPT);
                    return SimDone;

                case SIM_MI_STORE_DWORD_IMM:
                    return SimpStoreDword(Engine, Cs, Length, Privileged);

                case SIM_MI_LRI:
                    if (!Privileged)
                        return SimpHalt(Engine, Header, "MI_LOAD_REGISTER_IMM from a batch that is not privileged");
                    return SimpLoadRegisters(Engine, Cs, Length);

                case SIM_MI_FLUSH_DW:
                    if (Engine->IsRender)
                        break;
                    return SimpFlushDw(Engine, Cs, Length);
            }
            break;

        case SIM_CLIENT_2D:
            /* The blitter is the only engine that takes 2D commands since gen6 */
            if (Engine->IsRender)
                break;

            switch (SIM_2D_OPCODE(Header))
            {
                case SIM_BLT_COLOR:
                    if (Length != GEN9_XY_COLOR_BLT_DWORDS)
                        return SimpHalt(Engine, Header, "XY_COLOR_BLT of a wrong length");
                    if (Header & GEN9_BLT_DST_TILED)
                        return SimpHalt(Engine, Header, "tiled surfaces are not modelled");
                    return SimpBlt(Engine, Header, Cs[1], Cs[2], Cs[3],
                                   Cs[4] | ((ULONGLONG)(Cs[5] & 0xFFFF) << 32),
                                   FALSE, 0, 0, 0, Cs[6]);

                case SIM_BLT_SRC_COPY:
                    if (Length != GEN9_XY_SRC_COPY_BLT_DWORDS)
                        return SimpHalt(Engine, Header, "XY_SRC_COPY_BLT of a wrong length");
                    if (Header & (GEN9_BLT_DST_TILED | GEN9_BLT_SRC_TILED))
                        return SimpHalt(Engine, Header, "tiled surfaces are not modelled");
                    return SimpBlt(Engine, Header, Cs[1], Cs[2], Cs[3],
                                   Cs[4] | ((ULONGLONG)(Cs[5] & 0xFFFF) << 32),
                                   TRUE, Cs[6], (SHORT)(Cs[7] & 0xFFFF),
                                   Cs[8] | ((ULONGLONG)(Cs[9] & 0xFFFF) << 32), 0);
            }
            break;

        case SIM_CLIENT_3D:
            if (Engine->IsRender && (Header & SIM_3D_HEADER_MASK) == SIM_PIPE_CONTROL)
                return SimpPipeControl(Engine, Cs, Length);
            break;
    }

    return SimpHalt(Engine, Header, "a command this engine does not take");
}

/* Fetches a whole command: the header, then the rest by its length */
static
BOOLEAN
SimpFetch(
    _In_ PSIM_ENGINE Engine,
    _In_ BOOLEAN Ring,
    _In_ SIM_SPACE Space,
    _In_ ULONGLONG Address,
    _Out_writes_(SIM_MAX_DWORDS) PULONG Cs,
    _Out_ PULONG Length,
    _Out_ PSIM_RESULT Result)
{
    ULONG i;

    *Result = SimHalt;

    for (i = 0; i == 0 || i < *Length; i++)
    {
        /* The ring wraps, batches do not */
        ULONGLONG Dword = Ring ? Engine->RingStart + (ULONG)((Address + 4 * i) % Engine->RingSize) :
                                 Address + 4 * i;

        if (!SimpRead(Engine, Ring ? SimGgtt : Space, Dword, &Cs[i], sizeof(ULONG)))
            return FALSE;

        if (i == 0)
        {
            if (!SimpCommandLength(Cs[0], Length))
            {
                *Result = SimpHalt(Engine, Cs[0], "a header the parser does not know");
                return FALSE;
            }
            if (*Length > SIM_MAX_DWORDS)
            {
                *Result = SimpHalt(Engine, Cs[0], "a command longer than the model takes");
                return FALSE;
            }
        }
    }

    *Result = SimDone;
    return TRUE;
}

static
SIM_RESULT
SimpExecuteBatch(
    _In_ PSIM_ENGINE Engine,
    _In_ SIM_SPACE Space,
    _In_ ULONGLONG Address)
{
    ULONG Cs[SIM_MAX_DWORDS], Length;
    ULONGLONG Count = 0;
    LARGE_INTEGER Nap;
    SIM_RESULT Result;

    Engine->Batches++;

    for (;;)
    {
        if (!SimpCheckpoint(Engine))
            return SimReset;

        if (++Count % SIM_YIELD_EVERY == 0)
        {
            /* That long a batch probably spins: the rest of the machine gets a turn */
            Nap.QuadPart = -10000;
            KeDelayExecutionThread(KernelMode, FALSE, &Nap);
        }

        if (Address & 3)
            return SimpHalt(Engine, 0, "a batch at a misaligned address");

        if (!SimpFetch(Engine, FALSE, Space, Address, Cs, &Length, &Result))
            return Result;

        if (SIM_CLIENT(Cs[0]) == SIM_CLIENT_MI && SIM_MI_OPCODE(Cs[0]) == SIM_MI_BB_END)
            return SimDone;

        if (SIM_CLIENT(Cs[0]) == SIM_CLIENT_MI && SIM_MI_OPCODE(Cs[0]) == SIM_MI_BB_START)
        {
            if (Length != 3)
                return SimpHalt(Engine, Cs[0], "MI_BATCH_BUFFER_START of a wrong length");
            if (Cs[0] & SIM_BB_SECOND_LEVEL)
                return SimpHalt(Engine, Cs[0], "second level batches are not modelled");

            /* Chained: no way back to here */
            Space = (Cs[0] & GEN9_MI_BATCH_PPGTT) ? SimPpgtt : SimGgtt;
            Address = Cs[1] | ((ULONGLONG)(Cs[2] & 0xFFFF) << 32);
            continue;
        }

        Result = SimpCommand(Engine, Cs, Length, Space == SimGgtt);
        if (Result != SimDone)
            return Result;

        Address += Length * sizeof(ULONG);
    }
}

/* From the head of the context to its tail */
static
SIM_RESULT
SimpExecuteRing(
    _In_ PSIM_ENGINE Engine)
{
    PGEN9_SIM Sim = Engine->Sim;
    ULONG Cs[SIM_MAX_DWORDS], Length;
    SIM_RESULT Result;

    while (Engine->Head != Engine->Tail)
    {
        if (!SimpCheckpoint(Engine))
            return SimReset;

        if (!SimpFetch(Engine, TRUE, SimGgtt, Engine->Head, Cs, &Length, &Result))
            return Result;

        if (SIM_CLIENT(Cs[0]) == SIM_CLIENT_MI && SIM_MI_OPCODE(Cs[0]) == SIM_MI_BB_START)
        {
            if (Length != 3)
                return SimpHalt(Engine, Cs[0], "MI_BATCH_BUFFER_START of a wrong length");
            if (Cs[0] & SIM_BB_SECOND_LEVEL)
                return SimpHalt(Engine, Cs[0], "second level batches are not modelled");

            Result = SimpExecuteBatch(Engine, (Cs[0] & GEN9_MI_BATCH_PPGTT) ? SimPpgtt : SimGgtt,
                                      Cs[1] | ((ULONGLONG)(Cs[2] & 0xFFFF) << 32));
        }
        else if (SIM_CLIENT(Cs[0]) == SIM_CLIENT_MI && SIM_MI_OPCODE(Cs[0]) == SIM_MI_BB_END)
        {
            Result = SimpHalt(Engine, Cs[0], "MI_BATCH_BUFFER_END in the ring");
        }
        else
        {
            /* The ring of a context is privileged */
            Result = SimpCommand(Engine, Cs, Length, TRUE);
        }

        if (Result != SimDone)
            return Result;

        Engine->Head = (Engine->Head + Length * sizeof(ULONG)) % Engine->RingSize;
        ((volatile ULONG *)Sim->Regs)[(Engine->Base + SIM_RING_HEAD) / sizeof(ULONG)] = Engine->Head;
    }

    return SimDone;
}

/* THE ENGINES ****************************************************************/

static
VOID
SimpEngineRun(
    _In_ PSIM_ENGINE Engine)
{
    PGEN9_SIM Sim = Engine->Sim;
    ULONGLONG Desc;
    KIRQL OldIrql;

    for (;;)
    {
        KeAcquireSpinLock(&Sim->Lock, &OldIrql);

        /* Halted, or a context still in after a reset took it: nothing to do */
        if (Sim->Stop || Engine->Halted || Engine->Running || !Engine->Pending)
        {
            KeReleaseSpinLock(&Sim->Lock, OldIrql);
            return;
        }

        Desc = Engine->PendingDesc;
        Engine->Pending = FALSE;
        Engine->Running = TRUE;
        Engine->Gen = Engine->ResetCount;

        KeReleaseSpinLock(&Sim->Lock, OldIrql);

        /* In: idle to active */
        if (!SimpLoadContext(Engine, Desc) || !SimpCsbEvent(Engine, GEN9_CTX_STATUS_IDLE_ACTIVE))
            continue;

        Engine->Contexts++;

        if (SimpExecuteRing(Engine) != SimDone)
            continue;

        /* The ring ran dry: the context goes out, active to idle */
        if (!SimpSaveContext(Engine))
            continue;

        SimpCsbEvent(Engine, GEN9_CTX_STATUS_COMPLETE | GEN9_CTX_STATUS_ACTIVE_IDLE);
    }
}

static
VOID
NTAPI
SimpThread(
    _In_ PVOID Context)
{
    PSIM_ENGINE Engine = Context;
    PGEN9_SIM Sim = Engine->Sim;

    /* Above the normal threads, so a present does not wait for them */
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY - 4);

    for (;;)
    {
        KeWaitForSingleObject(&Engine->Doorbell, Executive, KernelMode, FALSE, NULL);
        if (Sim->Stop)
            break;

        SimpEngineRun(Engine);
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* SETUP **********************************************************************/

VOID
Gen9SimReport(
    _In_ PGEN9_ADAPTER Adapter)
{
    PGEN9_SIM Sim = Adapter->Sim;
    ULONG i;

    if (!Sim)
        return;

    for (i = 0; i < GEN9_ENGINE_COUNT; i++)
    {
        PSIM_ENGINE Engine = &Sim->Engine[i];

        DPRINT1("Gen9 sim: %s ran %I64u contexts, %I64u commands, %I64u batches, %I64u blts (%I64u KB), "
                "%I64u interrupts, %lu errors, %lu resets\n",
                Engine->Name, Engine->Contexts, Engine->Commands, Engine->Batches, Engine->Blits,
                Engine->BlitBytes >> 10, Engine->Interrupts, Engine->Errors, Engine->Resets);
    }

    DPRINT1("Gen9 sim: %lu page faults, %lu scratch page hits, %ld driver bugs seen, %lu pages within reach\n",
            Sim->Faults, Sim->ScratchHits, Sim->Violations, Sim->Pages);
}

NTSTATUS
Gen9SimCreate(
    _In_ PGEN9_ADAPTER Adapter)
{
    ULONG Ggms = (GEN9_SIM_GGC >> GEN9_GGC_GGMS_SHIFT) & GEN9_GGC_GGMS_MASK;
    NTSTATUS Status = STATUS_SUCCESS;
    PGEN9_SIM Sim;
    HANDLE Thread;
    ULONG i, Bank;

    PAGED_CODE();

    Sim = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Sim), SIM_TAG);
    if (!Sim)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(Sim, sizeof(*Sim));
    Sim->Adapter = Adapter;
    KeInitializeSpinLock(&Sim->Lock);
    KeInitializeSpinLock(&Sim->PageLock);
    KeInitializeDpc(&Sim->IrqDpc, SimpIrqDpc, Sim);

    Sim->GsmBytes = (1u << Ggms) << 20;
    Sim->GttEntries = Sim->GsmBytes / sizeof(ULONGLONG);
    Sim->Regs = ExAllocatePoolWithTag(NonPagedPool, GEN9_MMIO_SIZE, SIM_TAG);
    Sim->Gsm = ExAllocatePoolWithTag(NonPagedPool, Sim->GsmBytes, SIM_TAG);
    if (!Sim->Regs || !Sim->Gsm)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }

    /* Power-on state: everything masked, no entry present */
    RtlZeroMemory(Sim->Regs, GEN9_MMIO_SIZE);
    RtlZeroMemory(Sim->Gsm, Sim->GsmBytes);
    for (Bank = 0; Bank < 4; Bank++)
        SIM_REG(Sim, GEN9_GT_IMR(Bank)) = 0xFFFFFFFF;

    for (i = 0; i < GEN9_ENGINE_COUNT; i++)
    {
        PSIM_ENGINE Engine = &Sim->Engine[i];

        Engine->Sim = Sim;
        Engine->Id = i;
        Engine->Name = SimEngineInfo[i].Name;
        Engine->Base = SimEngineInfo[i].Base;
        Engine->IrqShift = SimEngineInfo[i].IrqShift;
        Engine->ResetDomain = SimEngineInfo[i].ResetDomain;
        Engine->IsRender = SimEngineInfo[i].IsRender;
        Engine->CsbWrite = 7;
        KeInitializeEvent(&Engine->Doorbell, SynchronizationEvent, FALSE);

        SIM_REG(Sim, Engine->Base + SIM_RING_CSB_PTR) = 0x0707;
        SIM_REG(Sim, GEN9_RING_IMR(Engine->Base)) = 0xFFFFFFFF;
        SIM_REG(Sim, GEN9_RING_EMR(Engine->Base)) = 0xFFFFFFFF;
        SIM_REG(Sim, GEN9_RING_HWSTAM(Engine->Base)) = 0xFFFFFFFF;

        Engine->Row = ExAllocatePoolWithTag(NonPagedPool, SIM_ROW_BYTES, SIM_TAG);
        if (!Engine->Row)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto Fail;
        }
    }

    for (i = 0; i < GEN9_ENGINE_COUNT; i++)
    {
        PSIM_ENGINE Engine = &Sim->Engine[i];

        Status = PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, SimpThread, Engine);
        if (!NT_SUCCESS(Status))
            goto Fail;

        Status = ObReferenceObjectByHandle(Thread, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
                                           (PVOID *)&Engine->Thread, NULL);
        ZwClose(Thread);
        if (!NT_SUCCESS(Status))
            goto Fail;
    }

    Adapter->Sim = Sim;

    DPRINT1("Gen9 sim: a GT2 with RCS and BCS, a %lu MB GGTT, the command streamers in threads of their own\n",
            Sim->GttEntries / 256);
    return STATUS_SUCCESS;

Fail:
    /* Threads that started end at the stop flag */
    InterlockedExchange(&Sim->Stop, 1);
    for (i = 0; i < GEN9_ENGINE_COUNT; i++)
    {
        PSIM_ENGINE Engine = &Sim->Engine[i];

        if (Engine->Thread)
        {
            KeSetEvent(&Engine->Doorbell, IO_NO_INCREMENT, FALSE);
            KeWaitForSingleObject(Engine->Thread, Executive, KernelMode, FALSE, NULL);
            ObDereferenceObject(Engine->Thread);
        }
        if (Engine->Row)
            ExFreePoolWithTag(Engine->Row, SIM_TAG);
    }
    if (Sim->Gsm)
        ExFreePoolWithTag(Sim->Gsm, SIM_TAG);
    if (Sim->Regs)
        ExFreePoolWithTag(Sim->Regs, SIM_TAG);
    ExFreePoolWithTag(Sim, SIM_TAG);
    return Status;
}

VOID
Gen9SimDestroy(
    _In_ PGEN9_ADAPTER Adapter)
{
    PGEN9_SIM Sim = Adapter->Sim;
    ULONG i, Left = 0;

    PAGED_CODE();

    if (!Sim)
        return;

    InterlockedExchange(&Sim->IrqEnabled, 0);
    InterlockedExchange(&Sim->Stop, 1);

    for (i = 0; i < GEN9_ENGINE_COUNT; i++)
    {
        PSIM_ENGINE Engine = &Sim->Engine[i];

        KeSetEvent(&Engine->Doorbell, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(Engine->Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Engine->Thread);
        ExFreePoolWithTag(Engine->Row, SIM_TAG);
    }

    KeRemoveQueueDpc(&Sim->IrqDpc);
    KeFlushQueuedDpcs();

    Gen9SimReport(Adapter);

    /* Whatever the driver did not take back: a leak in its bookkeeping */
    for (i = 0; i < SIM_HASH_SIZE; i++)
    {
        while (Sim->Hash[i])
        {
            PSIM_PAGE Page = Sim->Hash[i];

            Sim->Hash[i] = Page->Next;
            ExFreePoolWithTag(Page, SIM_TAG);
            Left++;
        }
    }
    if (Left)
        DPRINT1("Gen9 sim: %lu pages were never taken back from the GPU\n", Left);

    /* No register access after this: the driver is done with the GT */
    Adapter->Sim = NULL;

    ExFreePoolWithTag(Sim->Gsm, SIM_TAG);
    ExFreePoolWithTag(Sim->Regs, SIM_TAG);
    ExFreePoolWithTag(Sim, SIM_TAG);
}

#endif /* GEN9_SIMULATOR */
