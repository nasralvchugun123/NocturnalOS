/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Virtual memory queries
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* PAGE STATE ****************************************************************/

//
// State and protection of one page of a VAD; working set lock held
//
ULONG
NTAPI
MiQueryAddressState(
    _In_ PVOID Va,
    _In_ PMMVAD Vad,
    _In_ PEPROCESS TargetProcess,
    _Out_ PULONG ReturnedProtect,
    _Out_ PVOID *NextVa)
{
    PMMPTE PointerPte, ProtoPte;
    MMPTE TempPte;
    ULONG Protection;

    UNREFERENCED_PARAMETER(TargetProcess);

    *NextVa = (PVOID)((ULONG_PTR)PAGE_ALIGN(Va) + PAGE_SIZE);

    if (!MiIsPdeForAddressValid(Va))
    {
        //
        // The whole page table range has the VAD's state
        //
        *NextVa = (PVOID)min(ALIGN_DOWN_BY((ULONG_PTR)Va, PDE_MAPPED_VA) + PDE_MAPPED_VA,
                             (ULONG_PTR)MI_VAD_END_VA(Vad) + 1);
        TempPte.u.Long = 0;
    }
    else
    {
        PointerPte = MiGetPteAddress(Va);
        TempPte = *PointerPte;
    }

    if (TempPte.u.Long == MmDecommittedPte.u.Long)
    {
        *ReturnedProtect = 0;
        return MEM_RESERVE;
    }

    if (TempPte.u.Long)
    {
        Protection = MiGetPageProtection(MiGetPteAddress(Va));
        *ReturnedProtect = MiProtectionToWin32(Protection);
        return MEM_COMMIT;
    }

    if (Vad->u.VadFlags.PrivateMemory)
    {
        if (Vad->u.VadFlags.MemCommit || (Vad->u.VadFlags.VadType == VadDevicePhysicalMemory))
        {
            *ReturnedProtect = MiProtectionToWin32(MI_GET_VAD_PROTECTION(Vad));
            return MEM_COMMIT;
        }

        *ReturnedProtect = 0;
        return MEM_RESERVE;
    }

    //
    // View of a section: committed when the prototype is
    //
    *NextVa = (PVOID)((ULONG_PTR)PAGE_ALIGN(Va) + PAGE_SIZE);
    ProtoPte = MiGetProtoPteAddress(Vad, (ULONG_PTR)Va >> PAGE_SHIFT);
    if (!ProtoPte || (ProtoPte->u.Long == 0))
    {
        *ReturnedProtect = 0;
        return MEM_RESERVE;
    }

    if (Vad->u.VadFlags.VadType == VadImageMap)
    {
        if (MI_IS_PTE_VALID(*ProtoPte))
        {
            PMMPFN Pfn1 = MiGetPfnEntry(MI_GET_PAGE_FRAME_FROM_PTE(ProtoPte));
            Protection = Pfn1 ? MI_GET_PROTECTION_FROM_SOFT_PTE(&Pfn1->OriginalPte) : MM_READONLY;
        }
        else
        {
            Protection = MI_GET_PROTECTION_FROM_SOFT_PTE(ProtoPte);
        }
    }
    else
    {
        Protection = MI_GET_VAD_PROTECTION(Vad);
    }

    *ReturnedProtect = MiProtectionToWin32(Protection);
    return MEM_COMMIT;
}

/* QUERIES *******************************************************************/

static
NTSTATUS
MiQueryMemoryBasicInformation(
    _In_ PEPROCESS Process,
    _In_ PVOID Address,
    _Out_ PMEMORY_BASIC_INFORMATION Info)
{
    PETHREAD Thread = PsGetCurrentThread();
    PMMADDRESS_NODE Node, Next;
    PMMVAD Vad;
    ULONG_PTR Base, Va, End;
    ULONG State, Protect, NewState, NewProtect;
    PVOID NextVa;

    Base = (ULONG_PTR)PAGE_ALIGN(Address);
    RtlZeroMemory(Info, sizeof(*Info));

    MiLockProcessAddressSpace(Process);

    Vad = MiLocateVad(Process, (PVOID)Base);
    if (!Vad)
    {
        //
        // Free memory up to the next VAD
        //
        End = (ULONG_PTR)MI_HIGHEST_VAD_ADDRESS + 1;
        for (Node = MiGetFirstNode(&Process->VadRoot); Node; Node = Next)
        {
            Next = MiGetNextNode(Node);
            if ((Node->StartingVpn << PAGE_SHIFT) > Base)
            {
                End = Node->StartingVpn << PAGE_SHIFT;
                break;
            }
        }

        MiUnlockProcessAddressSpace(Process);

        Info->BaseAddress = (PVOID)Base;
        Info->AllocationBase = NULL;
        Info->AllocationProtect = 0;
        Info->RegionSize = End - Base;
        Info->State = MEM_FREE;
        Info->Protect = PAGE_NOACCESS;
        Info->Type = 0;
        return STATUS_SUCCESS;
    }

    MiLockProcessWorkingSet(Process, Thread);

    End = (ULONG_PTR)MI_VAD_END_VA(Vad);
    State = MiQueryAddressState((PVOID)Base, Vad, Process, &Protect, &NextVa);
    Va = (ULONG_PTR)NextVa;

    while (Va <= End)
    {
        NewState = MiQueryAddressState((PVOID)Va, Vad, Process, &NewProtect, &NextVa);
        if ((NewState != State) || (NewProtect != Protect)) break;
        Va = (ULONG_PTR)NextVa;
    }

    MiUnlockProcessWorkingSet(Process, Thread);

    Info->BaseAddress = (PVOID)Base;
    Info->AllocationBase = MI_VAD_START_VA(Vad);
    Info->AllocationProtect = MiProtectionToWin32(MI_GET_VAD_PROTECTION(Vad));
    Info->RegionSize = min(Va, End + 1) - Base;
    Info->State = State;
    Info->Protect = (State == MEM_COMMIT) ? Protect : 0;

    if (Vad->u.VadFlags.PrivateMemory) Info->Type = MEM_PRIVATE;
    else if (Vad->u.VadFlags.VadType == VadImageMap) Info->Type = MEM_IMAGE;
    else Info->Type = MEM_MAPPED;

    MiUnlockProcessAddressSpace(Process);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NtQueryVirtualMemory(
    _In_ HANDLE ProcessHandle,
    _In_ PVOID Address,
    _In_ MEMORY_INFORMATION_CLASS VirtualMemoryInformationClass,
    _Out_ PVOID VirtualMemoryInformation,
    _In_ SIZE_T Length,
    _Out_opt_ PSIZE_T ResultLength)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    MEMORY_BASIC_INFORMATION BasicInfo;
    UNICODE_STRING ModuleName;
    PMEMORY_SECTION_NAME SectionName;
    PEPROCESS Process;
    KAPC_STATE ApcState;
    SIZE_T Returned = 0;
    NTSTATUS Status;

    if ((VirtualMemoryInformationClass != MemoryBasicInformation) &&
        (VirtualMemoryInformationClass != MemorySectionName))
    {
        return STATUS_INVALID_INFO_CLASS;
    }

    if ((VirtualMemoryInformationClass == MemoryBasicInformation) &&
        (Length < sizeof(MEMORY_BASIC_INFORMATION)))
    {
        return STATUS_INFO_LENGTH_MISMATCH;
    }

    if (PreviousMode != KernelMode)
    {
        _SEH2_TRY
        {
            ProbeForWrite(VirtualMemoryInformation, Length, sizeof(ULONG_PTR));
            if (ResultLength) ProbeForWriteSize_t(ResultLength);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            _SEH2_YIELD(return _SEH2_GetExceptionCode());
        }
        _SEH2_END;
    }

    if ((ULONG_PTR)Address > (ULONG_PTR)MI_HIGHEST_VAD_ADDRESS)
    {
        if (VirtualMemoryInformationClass != MemoryBasicInformation) return STATUS_INVALID_PARAMETER;

        //
        // System space looks reserved to user callers
        //
        RtlZeroMemory(&BasicInfo, sizeof(BasicInfo));
        BasicInfo.BaseAddress = PAGE_ALIGN(Address);
        BasicInfo.RegionSize = (SIZE_T)(0 - (ULONG_PTR)BasicInfo.BaseAddress);
        BasicInfo.State = MEM_RESERVE;
        BasicInfo.Protect = PAGE_NOACCESS;
        BasicInfo.AllocationProtect = PAGE_NOACCESS;
        BasicInfo.Type = MEM_PRIVATE;

        _SEH2_TRY
        {
            *(PMEMORY_BASIC_INFORMATION)VirtualMemoryInformation = BasicInfo;
            if (ResultLength) *ResultLength = sizeof(BasicInfo);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            _SEH2_YIELD(return _SEH2_GetExceptionCode());
        }
        _SEH2_END;
        return STATUS_SUCCESS;
    }

    if (ProcessHandle == NtCurrentProcess())
    {
        Process = PsGetCurrentProcess();
        ObReferenceObject(Process);
    }
    else
    {
        Status = ObReferenceObjectByHandle(ProcessHandle,
                                           PROCESS_QUERY_INFORMATION,
                                           PsProcessType,
                                           PreviousMode,
                                           (PVOID *)&Process,
                                           NULL);
        if (!NT_SUCCESS(Status)) return Status;
    }

    if (VirtualMemoryInformationClass == MemoryBasicInformation)
    {
        KeStackAttachProcess(&Process->Pcb, &ApcState);
        Status = MiQueryMemoryBasicInformation(Process, Address, &BasicInfo);
        KeUnstackDetachProcess(&ApcState);

        if (NT_SUCCESS(Status))
        {
            _SEH2_TRY
            {
                *(PMEMORY_BASIC_INFORMATION)VirtualMemoryInformation = BasicInfo;
                Returned = sizeof(BasicInfo);
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;
        }
    }
    else
    {
        //
        // Name of the file mapped at Address
        //
        RtlInitEmptyUnicodeString(&ModuleName, NULL, 0);
        KeStackAttachProcess(&Process->Pcb, &ApcState);
        Status = MmGetFileNameForAddress(Address, &ModuleName);
        KeUnstackDetachProcess(&ApcState);

        if (NT_SUCCESS(Status))
        {
            Returned = sizeof(MEMORY_SECTION_NAME) + ModuleName.Length + sizeof(WCHAR);
            if (Length < Returned)
            {
                Status = STATUS_BUFFER_OVERFLOW;
            }
            else
            {
                _SEH2_TRY
                {
                    SectionName = (PMEMORY_SECTION_NAME)VirtualMemoryInformation;
                    SectionName->SectionFileName.Buffer = (PWSTR)(SectionName + 1);
                    SectionName->SectionFileName.Length = ModuleName.Length;
                    SectionName->SectionFileName.MaximumLength = ModuleName.Length + sizeof(WCHAR);
                    RtlCopyMemory(SectionName->SectionFileName.Buffer, ModuleName.Buffer, ModuleName.Length);
                    SectionName->SectionFileName.Buffer[ModuleName.Length / sizeof(WCHAR)] = UNICODE_NULL;
                }
                _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
                {
                    Status = _SEH2_GetExceptionCode();
                }
                _SEH2_END;
            }

            RtlFreeUnicodeString(&ModuleName);
        }
    }

    ObDereferenceObject(Process);

    if (ResultLength)
    {
        _SEH2_TRY
        {
            *ResultLength = Returned;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
        }
        _SEH2_END;
    }

    return Status;
}

/* EOF */
