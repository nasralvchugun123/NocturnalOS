/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     VidSch software node: a processor thread that plays an engine
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "dxgmms.h"

#define NDEBUG
#include <debug.h>

/*
 * The software adapter of dxgkrnl gets a scheduler adapter like any hardware
 * driver, with this "driver" behind it. It behaves the way an engine does:
 * packets run one after the other, the fence of each one is reported when it
 * is through, a fault stops the engine until the scheduler resets it, and a
 * reset throws away whatever it holds.
 */

#define VIDSCH_SW_SLOTS     4

typedef struct _VIDSCH_SWJOB
{
    UINT FenceId;
    RXGK_DMA_BUFFER Buffer;
} VIDSCH_SWJOB, *PVIDSCH_SWJOB;

typedef struct _VIDSCH_SWENGINE
{
    KSPIN_LOCK Lock;
    VIDSCH_SWJOB Job[VIDSCH_SW_SLOTS];
    ULONG First;
    ULONG Count;
    BOOLEAN Busy;               /* the thread works on Job[First] */
    BOOLEAN Halted;             /* a packet faulted, waiting for the reset */
    BOOLEAN Resetting;
    volatile LONG Abort;
    volatile LONG CompletedFence;
    KEVENT WorkEvent;
    KEVENT ResetDoneEvent;
    PVIDSCH_ADAPTER Scheduler;
    LONGLONG QpcFrequency;
} VIDSCH_SWENGINE, *PVIDSCH_SWENGINE;

static VIDSCH_SWENGINE VidSchSw;
PVIDSCH_ADAPTER VidSchSoftwareAdapter;

PVIDSCH_ADAPTER
VidSchGetSoftwareAdapter(VOID)
{
    return VidSchSoftwareAdapter;
}

/* EXECUTION ******************************************************************/

static
NTSTATUS
VidSchSwBusy(
    _In_ PVIDSCH_SWENGINE Engine,
    _In_ ULONG Milliseconds)
{
    LARGE_INTEGER Slice;
    LONGLONG Deadline;

    /* Wall clock, whatever the timer resolution makes of the slices */
    Deadline = KeQueryPerformanceCounter(NULL).QuadPart +
               (Engine->QpcFrequency * Milliseconds) / 1000;
    Slice.QuadPart = -10000;

    while (KeQueryPerformanceCounter(NULL).QuadPart < Deadline)
    {
        if (Engine->Abort)
            return STATUS_CANCELLED;
        KeDelayExecutionThread(KernelMode, FALSE, &Slice);
    }

    return STATUS_SUCCESS;
}

static
NTSTATUS
VidSchSwExecute(
    _In_ PVIDSCH_SWENGINE Engine,
    _In_ const RXGK_DMA_BUFFER *Buffer)
{
    PVIDSCH_SWCMD Cmd = Buffer->CpuAddress;
    ULONG Count = Buffer->Length / sizeof(VIDSCH_SWCMD);
    ULONG i, x, y;
    NTSTATUS Status;

    if (!Cmd || !Count)
        return STATUS_INVALID_PARAMETER;

    for (i = 0; i < Count; i++, Cmd++)
    {
        if (Engine->Abort)
            return STATUS_CANCELLED;

        switch (Cmd->Op)
        {
            case VIDSCH_SWOP_END:
                return STATUS_SUCCESS;

            case VIDSCH_SWOP_NOP:
                break;

            case VIDSCH_SWOP_STORE32:
                if (!Cmd->Dst)
                    return STATUS_ACCESS_VIOLATION;
                *(volatile ULONG *)Cmd->Dst = Cmd->Value;
                break;

            case VIDSCH_SWOP_FILL32:
                if (!Cmd->Dst)
                    return STATUS_ACCESS_VIOLATION;
                for (y = 0; y < Cmd->Height; y++)
                {
                    PULONG Row = (PULONG)((PUCHAR)Cmd->Dst + (LONG_PTR)y * Cmd->DstPitch);

                    for (x = 0; x < Cmd->Width; x++)
                        Row[x] = Cmd->Value;
                }
                break;

            case VIDSCH_SWOP_COPY32:
                if (!Cmd->Dst || !Cmd->Src)
                    return STATUS_ACCESS_VIOLATION;
                for (y = 0; y < Cmd->Height; y++)
                {
                    RtlCopyMemory((PUCHAR)Cmd->Dst + (LONG_PTR)y * Cmd->DstPitch,
                                  (PUCHAR)Cmd->Src + (LONG_PTR)y * Cmd->SrcPitch,
                                  Cmd->Width * sizeof(ULONG));
                }
                break;

            case VIDSCH_SWOP_LOG32:
            {
                PULONG Counter = Cmd->Src;

                if (!Cmd->Dst || !Counter)
                    return STATUS_ACCESS_VIOLATION;
                ((PULONG)Cmd->Dst)[(*Counter)++] = Cmd->Value;
                break;
            }

            case VIDSCH_SWOP_BUSY:
                Status = VidSchSwBusy(Engine, Cmd->Value);
                if (!NT_SUCCESS(Status))
                    return Status;
                break;

            default:
                return STATUS_ILLEGAL_INSTRUCTION;
        }
    }

    return STATUS_SUCCESS;
}

static
VOID
NTAPI
VidSchSwThread(
    _In_ PVOID Parameter)
{
    PVIDSCH_SWENGINE Engine = Parameter;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Notify;
    VIDSCH_SWJOB Job;
    NTSTATUS Status;
    KIRQL OldIrql;

    for (;;)
    {
        KeWaitForSingleObject(&Engine->WorkEvent, Executive, KernelMode, FALSE, NULL);

        for (;;)
        {
            KeAcquireSpinLock(&Engine->Lock, &OldIrql);
            if (!Engine->Count || Engine->Halted || Engine->Resetting)
            {
                KeReleaseSpinLock(&Engine->Lock, OldIrql);
                break;
            }
            Job = Engine->Job[Engine->First];
            Engine->Busy = TRUE;
            KeReleaseSpinLock(&Engine->Lock, OldIrql);

            Status = VidSchSwExecute(Engine, &Job.Buffer);

            KeAcquireSpinLock(&Engine->Lock, &OldIrql);
            Engine->Busy = FALSE;
            if (Engine->Resetting)
            {
                /* The reset threw the packet away, it never completes */
                KeSetEvent(&Engine->ResetDoneEvent, IO_NO_INCREMENT, FALSE);
                KeReleaseSpinLock(&Engine->Lock, OldIrql);
                break;
            }
            Engine->First = (Engine->First + 1) % VIDSCH_SW_SLOTS;
            Engine->Count--;
            if (NT_SUCCESS(Status))
                InterlockedExchange(&Engine->CompletedFence, (LONG)Job.FenceId);
            else
                Engine->Halted = TRUE;
            KeReleaseSpinLock(&Engine->Lock, OldIrql);

            /* What an interrupt handler of a real engine would report */
            RtlZeroMemory(&Notify, sizeof(Notify));
            if (NT_SUCCESS(Status))
            {
                Notify.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
                Notify.DmaCompleted.SubmissionFenceId = Job.FenceId;
                Notify.DmaCompleted.NodeOrdinal = 0;
            }
            else
            {
                DPRINT1("VIDSCH: software engine faulted on fence %u: 0x%lx\n", Job.FenceId, Status);
                Notify.InterruptType = DXGK_INTERRUPT_DMA_FAULTED;
                Notify.DmaFaulted.FaultedFenceId = Job.FenceId;
                Notify.DmaFaulted.Status = Status;
                Notify.DmaFaulted.NodeOrdinal = 0;
            }

            VidSchNotifyInterrupt(Engine->Scheduler, &Notify);
            VidSchQueueDpc(Engine->Scheduler);
        }
    }
}

/* DRIVER SIDE ****************************************************************/

static
NTSTATUS
NTAPI
VidSchSwSubmitCommand(
    _In_ PVOID AdapterContext,
    _In_ const RXGK_SUBMIT_COMMAND *Submit)
{
    PVIDSCH_SWENGINE Engine = AdapterContext;
    PVIDSCH_SWJOB Job;

    if (Submit->NodeOrdinal != 0 || !Submit->DmaBuffer.CpuAddress)
        return STATUS_INVALID_PARAMETER;

    /* DISPATCH_LEVEL, the scheduler lock is held */
    KeAcquireSpinLockAtDpcLevel(&Engine->Lock);
    if (Engine->Count == VIDSCH_SW_SLOTS)
    {
        KeReleaseSpinLockFromDpcLevel(&Engine->Lock);
        return STATUS_DEVICE_BUSY;
    }

    Job = &Engine->Job[(Engine->First + Engine->Count) % VIDSCH_SW_SLOTS];
    Job->FenceId = Submit->SubmissionFenceId;
    Job->Buffer = Submit->DmaBuffer;
    Engine->Count++;
    KeReleaseSpinLockFromDpcLevel(&Engine->Lock);

    KeSetEvent(&Engine->WorkEvent, IO_NO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
VidSchSwResetEngine(
    _In_ PVOID AdapterContext,
    _In_ UINT NodeOrdinal)
{
    PVIDSCH_SWENGINE Engine = AdapterContext;
    LARGE_INTEGER Timeout;
    BOOLEAN Busy;
    KIRQL OldIrql;
    NTSTATUS Status = STATUS_SUCCESS;

    if (NodeOrdinal != 0)
        return STATUS_INVALID_PARAMETER;

    KeAcquireSpinLock(&Engine->Lock, &OldIrql);
    Engine->Resetting = TRUE;
    InterlockedExchange(&Engine->Abort, 1);
    Busy = Engine->Busy;
    KeClearEvent(&Engine->ResetDoneEvent);
    KeReleaseSpinLock(&Engine->Lock, OldIrql);

    if (Busy)
    {
        /* The thread looks at Abort between commands and slices of a busy wait */
        Timeout.QuadPart = -10000000LL;
        if (KeWaitForSingleObject(&Engine->ResetDoneEvent, Executive, KernelMode, FALSE,
                                  &Timeout) == STATUS_TIMEOUT)
        {
            Status = STATUS_DEVICE_HARDWARE_ERROR;
        }
    }

    KeAcquireSpinLock(&Engine->Lock, &OldIrql);
    Engine->First = 0;
    Engine->Count = 0;
    Engine->Halted = FALSE;
    Engine->Resetting = FALSE;
    InterlockedExchange(&Engine->Abort, 0);
    KeReleaseSpinLock(&Engine->Lock, OldIrql);

    return Status;
}

static
UINT
NTAPI
VidSchSwQueryCurrentFence(
    _In_ PVOID AdapterContext,
    _In_ UINT NodeOrdinal)
{
    PVIDSCH_SWENGINE Engine = AdapterContext;

    UNREFERENCED_PARAMETER(NodeOrdinal);
    return (UINT)Engine->CompletedFence;
}

NTSTATUS
VidSchSwInitialize(VOID)
{
    PVIDSCH_SWENGINE Engine = &VidSchSw;
    RXGK_KMD_FUNCTIONS Kmd;
    LARGE_INTEGER Frequency;
    HANDLE Thread;
    NTSTATUS Status;

    RtlZeroMemory(Engine, sizeof(*Engine));
    KeInitializeSpinLock(&Engine->Lock);
    KeInitializeEvent(&Engine->WorkEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Engine->ResetDoneEvent, NotificationEvent, FALSE);
    KeQueryPerformanceCounter(&Frequency);
    Engine->QpcFrequency = Frequency.QuadPart;

    RtlZeroMemory(&Kmd, sizeof(Kmd));
    Kmd.Size = sizeof(Kmd);
    Kmd.Version = RXGK_KMD_INTERFACE_VERSION;
    Kmd.AdapterContext = Engine;
    Kmd.NodeCount = 1;
    Kmd.Nodes[0].Type = RxgkNodeSoftware;
    /* One at a time: what waits stays in the scheduler, where priorities apply */
    Kmd.Nodes[0].MaxInFlight = 1;
    RtlStringCbCopyW(Kmd.Nodes[0].Name, sizeof(Kmd.Nodes[0].Name), L"Software");
    RtlStringCbCopyW(Kmd.Description, sizeof(Kmd.Description), L"NocturnalOS software engine");
    Kmd.SubmitCommand = VidSchSwSubmitCommand;
    Kmd.ResetEngine = VidSchSwResetEngine;
    Kmd.QueryCurrentFence = VidSchSwQueryCurrentFence;

    Status = VidSchCreateAdapter(&Kmd, &Engine->Scheduler);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL,
                                  VidSchSwThread, Engine);
    if (!NT_SUCCESS(Status))
    {
        VidSchCloseAdapter(Engine->Scheduler);
        Engine->Scheduler = NULL;
        return Status;
    }

    ZwClose(Thread);
    VidSchSoftwareAdapter = Engine->Scheduler;
    return STATUS_SUCCESS;
}
