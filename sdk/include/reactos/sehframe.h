/*
 * PROJECT:     NocturnalOS
 * LICENSE:     MIT
 * PURPOSE:     Frame register handoff between the AMD64 exception dispatcher,
 *              __C_specific_handler and GCC PSEH2 funclets
 *
 * GCC PSEH2 filter / finally funclets run inside the function body but are
 * called by the dispatcher, so the callee-saved registers they see belong to
 * the dispatcher. GCC is free to keep locals in those registers and to emit
 * spills at the funclet entry. The dispatcher therefore records the
 * callee-saved registers of every frame (before unwinding it) next to the
 * DISPATCHER_CONTEXT, __C_specific_handler passes them as the 4th argument,
 * and __seh2_global_filter_func loads them before entering the funclet.
 */

#pragma once

#ifdef _M_AMD64

#define SEH_FRAME_REGS_MAGIC 0x454d415246484553ULL /* "SEHFRAME" */

/* Offsets are hardcoded in pseh2_64.h: keep in sync */
typedef struct _SEH_FRAME_REGS
{
    ULONG64 Magic;  /* 0x00 */
    ULONG64 Rbx;    /* 0x08 */
    ULONG64 Rsi;    /* 0x10 */
    ULONG64 Rdi;    /* 0x18 */
    ULONG64 R12;    /* 0x20 */
    ULONG64 R13;    /* 0x28 */
    ULONG64 R14;    /* 0x30 */
    ULONG64 R15;    /* 0x38 */
} SEH_FRAME_REGS, *PSEH_FRAME_REGS;

typedef struct _DISPATCHER_CONTEXT_SEHEX
{
    DISPATCHER_CONTEXT Base;
    SEH_FRAME_REGS FrameRegs;
} DISPATCHER_CONTEXT_SEHEX, *PDISPATCHER_CONTEXT_SEHEX;

#endif /* _M_AMD64 */
