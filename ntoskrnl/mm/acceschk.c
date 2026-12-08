/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Page protection translation and access checks
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* PROTECTION TRANSLATION ****************************************************/

ULONG
NTAPI
MiMakeProtectionMask(
    _In_ ULONG Win32Protect)
{
    ULONG Base, Modifier, Mask;

    Base = Win32Protect & 0xFF;
    Modifier = Win32Protect & ~0xFFUL;

    switch (Base)
    {
        case PAGE_NOACCESS:          Mask = MM_ZERO_ACCESS; break;
        case PAGE_READONLY:          Mask = MM_READONLY; break;
        case PAGE_READWRITE:         Mask = MM_READWRITE; break;
        case PAGE_WRITECOPY:         Mask = MM_WRITECOPY; break;
        case PAGE_EXECUTE:           Mask = MM_EXECUTE; break;
        case PAGE_EXECUTE_READ:      Mask = MM_EXECUTE_READ; break;
        case PAGE_EXECUTE_READWRITE: Mask = MM_EXECUTE_READWRITE; break;
        case PAGE_EXECUTE_WRITECOPY: Mask = MM_EXECUTE_WRITECOPY; break;
        default:                     return MM_INVALID_PROTECTION;
    }

    //
    // No access takes no modifier; the special bits exclude each other
    //
    if (Mask == MM_ZERO_ACCESS)
    {
        return Modifier ? MM_INVALID_PROTECTION : MM_NOACCESS;
    }

    switch (Modifier)
    {
        case 0:                      break;
        case PAGE_GUARD:             Mask |= MM_GUARD_PAGE; break;
        case PAGE_NOCACHE:           Mask |= MM_NOCACHE; break;
        case PAGE_WRITECOMBINE:      Mask |= MM_WRITECOMBINE; break;
        default:                     return MM_INVALID_PROTECTION;
    }

    return Mask;
}

ULONG
NTAPI
MiProtectionToWin32(
    _In_ ULONG ProtectionMask)
{
    return MmProtectToValue[ProtectionMask & 0x1F];
}

//
// Whether a view (or a protection change) may use NewSectionPageProtection on
// a section created with SectionPageProtection
//
BOOLEAN
NTAPI
MiIsProtectionCompatible(
    _In_ ULONG SectionPageProtection,
    _In_ ULONG NewSectionPageProtection)
{
    ULONG Allowed;

    switch (SectionPageProtection & 0xFF)
    {
        case PAGE_READONLY:
            Allowed = PAGE_NOACCESS | PAGE_READONLY | PAGE_WRITECOPY;
            break;

        case PAGE_READWRITE:
            Allowed = PAGE_NOACCESS | PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY;
            break;

        case PAGE_WRITECOPY:
            Allowed = PAGE_NOACCESS | PAGE_READONLY | PAGE_WRITECOPY;
            break;

        case PAGE_EXECUTE:
            Allowed = PAGE_NOACCESS | PAGE_EXECUTE;
            break;

        case PAGE_EXECUTE_READ:
            Allowed = PAGE_NOACCESS | PAGE_READONLY | PAGE_WRITECOPY |
                      PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_WRITECOPY;
            break;

        case PAGE_EXECUTE_READWRITE:
            Allowed = PAGE_NOACCESS | PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                      PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                      PAGE_EXECUTE_WRITECOPY;
            break;

        case PAGE_EXECUTE_WRITECOPY:
            Allowed = PAGE_NOACCESS | PAGE_READONLY | PAGE_WRITECOPY |
                      PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_WRITECOPY;
            break;

        default:
            Allowed = PAGE_NOACCESS;
            break;
    }

    return ((NewSectionPageProtection & 0xFF & ~Allowed) == 0);
}

/* ACCESS CHECKS *************************************************************/

NTSTATUS
NTAPI
MiAccessCheck(
    _In_ PMMPTE PointerPte,
    _In_ BOOLEAN WriteOperation,
    _In_ KPROCESSOR_MODE PreviousMode,
    _In_ ULONG Protection,
    _In_ BOOLEAN ExecuteOperation)
{
    MMPTE TempPte;
    PMMPFN Pfn1;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(PreviousMode);

    if (MI_IS_PROTECTION_NOACCESS(Protection) || MI_IS_PROTECTION_DECOMMIT(Protection))
    {
        return STATUS_ACCESS_VIOLATION;
    }

    if (WriteOperation && !MI_IS_PROTECTION_WRITABLE(Protection))
    {
        return STATUS_ACCESS_VIOLATION;
    }

    if (ExecuteOperation && MiNoExecuteSupported && !MI_IS_PROTECTION_EXECUTABLE(Protection))
    {
        return STATUS_ACCESS_VIOLATION;
    }

    if (MI_IS_PROTECTION_GUARD(Protection))
    {
        //
        // A guard page fires once: drop the guard and tell the caller
        //
        if (PointerPte)
        {
            TempPte = *PointerPte;
            ASSERT(!MI_IS_PTE_VALID(TempPte));

            if (MI_IS_PTE_PROTOTYPE(TempPte))
            {
                TempPte.u.Long &= ~((ULONG64)MM_GUARD_PAGE << MM_PTE_PROTO_PROTECTION_SHIFT);
                MI_WRITE_INVALID_PTE(PointerPte, TempPte);
            }
            else if (MI_IS_PTE_TRANSITION(TempPte))
            {
                //
                // The frame remembers the protection for the next time the
                // page leaves the working set: the guard must go there too,
                // or it would fire again after a trim
                //
                OldIrql = MiAcquirePfnLock();

                //
                // The frame may have been taken from standby meanwhile; the
                // PTE then holds its backing store, same protection field
                //
                TempPte = *PointerPte;
                if (MI_IS_PTE_TRANSITION(TempPte))
                {
                    Pfn1 = MI_PFN_ELEMENT(MI_GET_PAGE_FRAME_FROM_TRANSITION_PTE(&TempPte));
                    Pfn1->OriginalPte.u.Long &= ~((ULONG64)MM_GUARD_PAGE << MM_PTE_PROTECTION_SHIFT);
                }

                TempPte.u.Long &= ~((ULONG64)MM_GUARD_PAGE << MM_PTE_PROTECTION_SHIFT);
                MI_WRITE_INVALID_PTE(PointerPte, TempPte);
                MiReleasePfnLock(OldIrql);
            }
            else
            {
                TempPte.u.Long &= ~((ULONG64)MM_GUARD_PAGE << MM_PTE_PROTECTION_SHIFT);
                MI_WRITE_INVALID_PTE(PointerPte, TempPte);
            }
        }

        return STATUS_GUARD_PAGE_VIOLATION;
    }

    return STATUS_SUCCESS;
}

//
// A guard page was touched: if it is the guard of the current thread's stack
// move the guard one page down
//
NTSTATUS
NTAPI
MiCheckForUserStackOverflow(
    _In_ PVOID FaultingAddress)
{
    //
    // In kernel mode GS points at the processor block, not at the TEB
    //
    PTEB Teb = (PTEB)KeGetCurrentThread()->Teb;
    PVOID DeallocationStack, StackBase, NewGuard, Base;
    SIZE_T Size;
    ULONG OldProtect;
    NTSTATUS Status;

    if (!Teb) return STATUS_GUARD_PAGE_VIOLATION;

    _SEH2_TRY
    {
        DeallocationStack = Teb->DeallocationStack;
        StackBase = Teb->NtTib.StackBase;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return STATUS_GUARD_PAGE_VIOLATION);
    }
    _SEH2_END;

    if (((ULONG_PTR)FaultingAddress < (ULONG_PTR)DeallocationStack) ||
        ((ULONG_PTR)FaultingAddress >= (ULONG_PTR)StackBase))
    {
        return STATUS_GUARD_PAGE_VIOLATION;
    }

    //
    // Keep one page between the new guard and the end of the reservation so
    // the overflow can still be handled
    //
    NewGuard = (PVOID)((ULONG_PTR)PAGE_ALIGN(FaultingAddress) - PAGE_SIZE);
    if ((ULONG_PTR)NewGuard < (ULONG_PTR)DeallocationStack + PAGE_SIZE)
    {
        _SEH2_TRY
        {
            Teb->NtTib.StackLimit = PAGE_ALIGN(FaultingAddress);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
        }
        _SEH2_END;

        return STATUS_STACK_OVERFLOW;
    }

    //
    // The next page down is only reserved: commit it as the new guard
    //
    Base = NewGuard;
    Size = PAGE_SIZE;
    Status = MiAllocateVirtualMemory(PsGetCurrentProcess(),
                                     &Base,
                                     0,
                                     &Size,
                                     MEM_COMMIT,
                                     PAGE_READWRITE | PAGE_GUARD);
    if (!NT_SUCCESS(Status))
    {
        //
        // Already committed (stack memory given up front): just re-arm
        //
        Base = NewGuard;
        Size = PAGE_SIZE;
        Status = MiProtectVirtualMemory(PsGetCurrentProcess(), &Base, &Size,
                                        PAGE_READWRITE | PAGE_GUARD, &OldProtect);
        if (!NT_SUCCESS(Status)) return STATUS_STACK_OVERFLOW;
    }

    _SEH2_TRY
    {
        Teb->NtTib.StackLimit = PAGE_ALIGN(FaultingAddress);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
    }
    _SEH2_END;

    return STATUS_PAGE_FAULT_GUARD_PAGE;
}

/* VIRTUAL ADDRESS DESCRIPTION ***********************************************/

//
// Protection of a prototype PTE without the PFN lock. Image and section
// protections do not change while the view exists.
//
static
ULONG
MiGetProtoPteProtection(
    _In_ PMMPTE ProtoPte)
{
    MMPTE TempPte = *ProtoPte;
    PMMPFN Pfn1;

    if (MI_IS_PTE_VALID(TempPte))
    {
        Pfn1 = MiGetPfnEntry(MI_GET_PAGE_FRAME_FROM_PTE(&TempPte));
        if (Pfn1) return MI_GET_PROTECTION_FROM_SOFT_PTE(&Pfn1->OriginalPte);
        return MM_READWRITE;
    }

    return MI_GET_PROTECTION_FROM_SOFT_PTE(&TempPte);
}

PMMPTE
NTAPI
MiCheckVirtualAddress(
    _In_ PVOID VirtualAddress,
    _Out_ PULONG ProtectCode,
    _Out_ PMMVAD *ProtoVad)
{
    PMMVAD Vad;
    PMMPTE ProtoPte;
    ULONG_PTR Vpn;

    *ProtoVad = NULL;

    if (!MI_IS_USER_ADDRESS(VirtualAddress))
    {
        *ProtectCode = MM_NOACCESS;
        return NULL;
    }

    Vad = MiLocateAddress(VirtualAddress);
    if (!Vad)
    {
        *ProtectCode = MM_NOACCESS;
        return NULL;
    }

    *ProtoVad = Vad;
    Vpn = (ULONG_PTR)VirtualAddress >> PAGE_SHIFT;

    if (Vad->u.VadFlags.PrivateMemory)
    {
        //
        // Reserved but uncommitted private memory has empty PTEs
        //
        if ((Vad->u.VadFlags.VadType == VadDevicePhysicalMemory) ||
            (Vad->u.VadFlags.VadType == VadAwe) ||
            !Vad->u.VadFlags.MemCommit)
        {
            *ProtectCode = MM_NOACCESS;
            return NULL;
        }

        *ProtectCode = MI_GET_VAD_PROTECTION(Vad);
        return NULL;
    }

    //
    // View of a section
    //
    ProtoPte = MiGetProtoPteAddress(Vad, Vpn);
    if (!ProtoPte)
    {
        *ProtectCode = MM_NOACCESS;
        return NULL;
    }

    if (Vad->u.VadFlags.VadType == VadImageMap)
    {
        *ProtectCode = MiGetProtoPteProtection(ProtoPte);
    }
    else
    {
        *ProtectCode = MI_GET_VAD_PROTECTION(Vad);
    }

    return ProtoPte;
}

/* EOF */
