/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     AMD64 Application Processor (AP) spinup setup
 * COPYRIGHT:   Copyright 2023 Justin Miller <justin.miller@reactos.org>
 */

#include <asm.inc>
#include <ksamd64.inc>

#define ZERO_OFFSET(f) (f - HalpAPEntry16)

PUBLIC HalpAPEntry16
PUBLIC HalpAPEntry16End
PUBLIC HalpAPEntry32
PUBLIC HalpAPEntry64Low
PUBLIC HalpAPEntry64
PUBLIC HalpAPJump32
PUBLIC HalpAPJump64
PUBLIC HalpAPGdt
PUBLIC HalpAPGdtrBase
PUBLIC HalpAPPageTable
PUBLIC HalpAPState
PUBLIC HalpAPHighEntry

/* Copied below 1 MB. Runs from the SIPI vector, nothing else is set up */
.code16
HalpAPEntry16:
    cli
    cld

    /* Flat address of this page */
    mov ebp, cs
    shl ebp, 4

    data32 lgdt cs:[ZERO_OFFSET(HalpAPGdtr)]

    mov eax, cr0
    or eax, CR0_PE
    mov cr0, eax

    /* Far jump, offset patched by the HAL */
    .byte HEX(66)
    .byte HEX(EA)
HalpAPJump32:
    .long 0
    .short HEX(08)

    .align 8
HalpAPGdt:
    .long 0, 0
    .long HEX(0000FFFF), HEX(00CF9A00)  /* 0x08: 32-bit code */
    .long HEX(0000FFFF), HEX(00CF9200)  /* 0x10: data */
    .long HEX(0000FFFF), HEX(00AF9A00)  /* 0x18: 64-bit code */
HalpAPGdtr:
    .short 31
HalpAPGdtrBase:
    .long 0

.code32
HalpAPEntry32:
    mov ax, HEX(10)
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov fs, ax
    mov gs, ax

    mov eax, cr4
    or eax, CR4_PAE
    mov cr4, eax

    mov eax, [ebp + ZERO_OFFSET(HalpAPPageTable)]
    mov cr3, eax

    mov ecx, MSR_EFER
    rdmsr
    or eax, (MSR_LME or MSR_NXE)
    wrmsr

    /* Caches are off after INIT */
    mov eax, cr0
    and eax, NOT (CR0_CD or CR0_NW)
    or eax, (CR0_PG or CR0_WP or CR0_NE)
    mov cr0, eax

    .byte HEX(EA)
HalpAPJump64:
    .long 0
    .short HEX(18)

.code64
HalpAPEntry64Low:
    mov rcx, [rip + HalpAPState]
    jmp qword ptr [rip + HalpAPHighEntry]

HalpAPPageTable:
    .long 0
HalpAPState:
    .long 0, 0
HalpAPHighEntry:
    .long 0, 0
HalpAPEntry16End:

/* Runs in place. rcx: KPROCESSOR_STATE. On the temporary page tables */
HalpAPEntry64:
    lgdt [rcx + PsGdtr + 6]
    lidt [rcx + PsIdtr + 6]

    mov rax, [rcx + PsCr3]
    mov cr3, rax
    mov rax, [rcx + PsCr4]
    mov cr4, rax
    mov rax, [rcx + PsCr0]
    mov cr0, rax

    mov rsp, [rcx + PsContextFrame + CxRsp]

    mov ax, KGDT64_R0_DATA
    mov ss, ax
    mov ax, (KGDT64_R3_DATA or RPL_MASK)
    mov ds, ax
    mov es, ax
    mov ax, (KGDT64_R3_CMTEB or RPL_MASK)
    mov fs, ax
    mov ax, KGDT64_SYS_TSS
    ltr ax

    /* The far return reloads CS from the new GDT */
    lea rax, [rip + HalpAPEntry64Reload]
    push KGDT64_R0_CODE
    push rax
    .byte HEX(48), HEX(CB)
HalpAPEntry64Reload:

    mov rax, [rcx + PsContextFrame + CxRip]
    mov rcx, [rcx + PsContextFrame + CxRcx]
    xor ebp, ebp
    jmp rax

END
