/*
 * PROJECT:     NocturnalOS OS Loader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Switch to the kernel's address space and enter the kernel
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <asm.inc>

.code64

/*
 * VOID OslpTransferStub(POSL_TRANSFER_BLOCK Block)
 *
 * Runs from a copy in a page mapped at the same address before and after
 * the CR3 switch, so it must not reference anything outside itself. The
 * block (rcx) lives in the same page.
 *
 * Block: +0 CR3, +8 GDTR, +18 IDTR, +32 kernel stack, +40 entry, +48 loader block
 */
PUBLIC OslpTransferStub
OslpTransferStub:
    cli

    /* Everything comes out of the block before the switch */
    mov rdx, [rcx + 40]
    mov r8, [rcx + 48]
    mov rax, [rcx]
    mov cr3, rax

    lgdt [rcx + 8]
    lidt [rcx + 18]

    /* The kernel stack is a KSEG0 address, valid from here on */
    mov rsp, [rcx + 32]

    /* CS from the new GDT through a far return */
#ifdef _USE_ML
    lea rax, [OslpReloadSegments]
#else
    lea rax, OslpReloadSegments[rip]
#endif
    push HEX(10)
    push rax
    .byte HEX(48), HEX(CB)          /* retfq */

OslpReloadSegments:
    mov ax, HEX(18)                 /* KGDT64_R0_DATA */
    mov ss, ax
    mov ax, HEX(2B)                 /* KGDT64_R3_DATA | RPL_MASK */
    mov ds, ax
    mov es, ax
    mov gs, ax
    mov ax, HEX(53)                 /* KGDT64_R3_CMTEB | RPL_MASK */
    mov fs, ax
    mov ax, HEX(40)                 /* KGDT64_SYS_TSS */
    ltr ax

    /* KiSystemStartup(LoaderBlock), with a home area, never returns */
    mov rcx, r8
    xor rbp, rbp
    sub rsp, HEX(20)
    call rdx

OslpTransferHang:
    hlt
    jmp OslpTransferHang

PUBLIC OslpTransferStubEnd
OslpTransferStubEnd:

/*
 * The kernel keeps the loader's debug print routine and calls it early
 * when the processor lacks features: answer nothing.
 */
PUBLIC OslpReturnStub
OslpReturnStub:
    xor eax, eax
    ret

PUBLIC OslpReturnStubEnd
OslpReturnStubEnd:

END
