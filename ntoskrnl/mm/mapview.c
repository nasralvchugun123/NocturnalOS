/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Mapping and unmapping views of sections in processes
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * A view is a long VAD pointing at the prototype PTEs of its segment. No
 * PTE is written when the view is mapped; every page arrives through a
 * fault that finds its prototype through the VAD.
 */

/* GLOBALS *******************************************************************/

#define MI_VIEW_GRANULARITY                 _64K

/* HELPERS *******************************************************************/

static
VOID
MiReferenceViewControlArea(
    _In_ PCONTROL_AREA ControlArea)
{
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();
    ControlArea->NumberOfMappedViews++;
    ControlArea->NumberOfUserReferences++;
    MiReleasePfnLock(OldIrql);
}

static
VOID
MiDereferenceViewControlArea(
    _In_ PCONTROL_AREA ControlArea)
{
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();
    ASSERT(ControlArea->NumberOfMappedViews != 0);
    ControlArea->NumberOfMappedViews--;
    if (ControlArea->NumberOfUserReferences) ControlArea->NumberOfUserReferences--;
    MiCheckControlArea(ControlArea, OldIrql);
}

/* PHYSICAL MEMORY VIEWS *****************************************************/

static
NTSTATUS
MiMapViewOfPhysicalSection(
    _In_ PEPROCESS Process,
    _Inout_ PVOID *BaseAddress,
    _In_ ULONG_PTR ZeroBits,
    _Inout_ PLARGE_INTEGER SectionOffset,
    _Inout_ PSIZE_T ViewSize,
    _In_ ULONG AllocationType,
    _In_ ULONG ProtectionMask)
{
    PETHREAD Thread = PsGetCurrentThread();
    ULONG64 Offset;
    PFN_NUMBER PageFrameIndex, Pages, i;
    PMMVAD Vad;
    PVOID Base;
    PMMPTE PointerPte;
    MMPTE TempPte;
    SIZE_T Size;
    NTSTATUS Status;

    if (!*ViewSize) return STATUS_INVALID_VIEW_SIZE;
    if (MI_IS_PROTECTION_COPY_ON_WRITE(ProtectionMask)) return STATUS_INVALID_PAGE_PROTECTION;

    Offset = ALIGN_DOWN_BY(SectionOffset->QuadPart, PAGE_SIZE);
    Size = ROUND_TO_PAGES(*ViewSize + (SectionOffset->QuadPart - Offset));
    Pages = Size >> PAGE_SHIFT;

    Vad = MiAllocateVad(TRUE);
    if (!Vad) return STATUS_INSUFFICIENT_RESOURCES;

    Vad->u.VadFlags.PrivateMemory = 1;
    Vad->u.VadFlags.VadType = VadDevicePhysicalMemory;
    Vad->u.VadFlags.Protection = ProtectionMask;
    Vad->u.VadFlags.NoChange = 1;

    Base = *BaseAddress ? PAGE_ALIGN(*BaseAddress) : NULL;

    MiLockProcessAddressSpace(Process);
    Status = MiInsertVadAtAddress(Process, Vad, &Base, Size, ZeroBits, MI_VIEW_GRANULARITY, AllocationType);
    if (!NT_SUCCESS(Status))
    {
        MiUnlockProcessAddressSpace(Process);
        MiFreeVad(Vad);
        return Status;
    }

    //
    // Device memory is mapped up front and never paged
    //
    MiLockProcessWorkingSet(Process, Thread);
    PageFrameIndex = (PFN_NUMBER)(Offset >> PAGE_SHIFT);
    for (i = 0; i < Pages; i++)
    {
        PVOID Va = (PVOID)((ULONG_PTR)Base + (i << PAGE_SHIFT));

        Status = MiMakePageTablesExist(Va, Process);
        if (!NT_SUCCESS(Status)) break;

        PointerPte = MiGetPteAddress(Va);
        MI_MAKE_VALID_PTE(&TempPte, PageFrameIndex + i, ProtectionMask, TRUE);
        if (MiIsPfnRam(PageFrameIndex + i) && !MI_IS_PROTECTION_NOCACHE(ProtectionMask) &&
            !MI_IS_PROTECTION_WRITECOMBINE(ProtectionMask))
        {
            TempPte.u.Long &= ~(MM_PTE_CACHE_DISABLE_MASK | MM_PTE_WRITE_THROUGH_MASK);
        }
        MiIncrementPageTableReferences(Va);
        MI_WRITE_VALID_PTE(PointerPte, TempPte);
    }
    MiUnlockProcessWorkingSet(Process, Thread);
    MiUnlockProcessAddressSpace(Process);

    *BaseAddress = (PVOID)((ULONG_PTR)Base + (ULONG_PTR)(SectionOffset->QuadPart - Offset));
    *ViewSize = Size;
    SectionOffset->QuadPart = Offset;
    return Status;
}

/* SECTION VIEWS *************************************************************/

static
NTSTATUS
MiMapViewOfImageSection(
    _In_ PCONTROL_AREA ControlArea,
    _In_ PEPROCESS Process,
    _Inout_ PVOID *BaseAddress,
    _In_ ULONG_PTR ZeroBits,
    _Inout_ PSIZE_T ViewSize,
    _In_ ULONG AllocationType)
{
    PSEGMENT Segment = ControlArea->Segment;
    PMMVAD Vad;
    PVOID Base;
    SIZE_T Size;
    NTSTATUS Status, MapStatus = STATUS_SUCCESS;

    Size = (SIZE_T)Segment->SizeOfSegment;

    Vad = MiAllocateVad(TRUE);
    if (!Vad) return STATUS_INSUFFICIENT_RESOURCES;

    Vad->u.VadFlags.PrivateMemory = 0;
    Vad->u.VadFlags.VadType = VadImageMap;
    Vad->u.VadFlags.Protection = MM_EXECUTE_WRITECOPY;
    Vad->u.VadFlags.CommitCharge = Segment->u1.ImageCommitment;
    Vad->u2.VadFlags2.CopyOnWrite = 1;
    Vad->ControlArea = ControlArea;
    Vad->FirstPrototypePte = Segment->PrototypePte;
    Vad->LastContiguousPte = Segment->PrototypePte + Segment->TotalNumberOfPtes - 1;

    //
    // Private copies of writable image pages need commitment
    //
    Status = MiChargeProcessCommitment(Process, Segment->u1.ImageCommitment, MmCommitPrivate);
    if (!NT_SUCCESS(Status))
    {
        MiFreeVad(Vad);
        return Status;
    }

    MiReferenceViewControlArea(ControlArea);

    MiLockProcessAddressSpace(Process);

    if (Process->VmDeleted)
    {
        Status = STATUS_PROCESS_IS_TERMINATING;
    }
    else
    {
        Base = *BaseAddress ? *BaseAddress : Segment->BasedAddress;
        Status = MiInsertVadAtAddress(Process, Vad, &Base, Size, ZeroBits, MI_VIEW_GRANULARITY, AllocationType);

        if ((Status == STATUS_CONFLICTING_ADDRESSES || Status == STATUS_INVALID_PARAMETER) && !*BaseAddress)
        {
            //
            // Preferred base taken: anywhere will do, the loader relocates
            //
            Base = NULL;
            Status = MiInsertVadAtAddress(Process, Vad, &Base, Size, ZeroBits, MI_VIEW_GRANULARITY, AllocationType);
            if (NT_SUCCESS(Status)) MapStatus = STATUS_IMAGE_NOT_AT_BASE;
        }
        else if (NT_SUCCESS(Status) && (Base != Segment->BasedAddress))
        {
            MapStatus = STATUS_IMAGE_NOT_AT_BASE;
        }
    }

    MiUnlockProcessAddressSpace(Process);

    if (!NT_SUCCESS(Status))
    {
        MiReturnProcessCommitment(Process, Segment->u1.ImageCommitment, MmCommitPrivate);
        MiDereferenceViewControlArea(ControlArea);
        MiFreeVad(Vad);
        return Status;
    }

    *BaseAddress = Base;
    *ViewSize = Size;
    return MapStatus;
}

static
NTSTATUS
MiMapViewOfDataSection(
    _In_ PSECTION Section,
    _In_ PEPROCESS Process,
    _Inout_ PVOID *BaseAddress,
    _In_ ULONG_PTR ZeroBits,
    _In_ SIZE_T CommitSize,
    _Inout_ PLARGE_INTEGER SectionOffset,
    _Inout_ PSIZE_T ViewSize,
    _In_ SECTION_INHERIT InheritDisposition,
    _In_ ULONG AllocationType,
    _In_ ULONG ProtectionMask)
{
    PCONTROL_AREA ControlArea = Section->Segment->ControlArea;
    PSEGMENT Segment = Section->Segment;
    ULONG64 Offset, SectionSize;
    PMMPTE FirstPte, LastPte;
    PSUBSECTION Subsection;
    SIZE_T Size, CommitPages = 0;
    PMMVAD Vad;
    PVOID Base;
    NTSTATUS Status;

    SectionSize = (ULONG64)Section->SizeOfSection.QuadPart;

    Offset = ALIGN_DOWN_BY(SectionOffset->QuadPart, MI_VIEW_GRANULARITY);
    if (Offset >= SectionSize) return STATUS_INVALID_VIEW_SIZE;

    if (!*ViewSize)
    {
        Size = (SIZE_T)(SectionSize - Offset);
    }
    else
    {
        Size = *ViewSize + (SIZE_T)(SectionOffset->QuadPart - Offset);
        if (Offset + Size > ROUND_TO_PAGES(SectionSize)) return STATUS_INVALID_VIEW_SIZE;
    }
    Size = ROUND_TO_PAGES(Size);

    FirstPte = MiGetProtoPteForOffset(ControlArea, Offset >> PAGE_SHIFT, &Subsection);
    if (!FirstPte) return STATUS_INVALID_VIEW_SIZE;

    //
    // The contiguous part of the view ends with its subsection
    //
    LastPte = FirstPte + (Size >> PAGE_SHIFT) - 1;
    if (Subsection && (LastPte >= Subsection->SubsectionBase + Subsection->PtesInSubsection))
    {
        LastPte = Subsection->SubsectionBase + Subsection->PtesInSubsection - 1;
    }

    Vad = MiAllocateVad(TRUE);
    if (!Vad) return STATUS_INSUFFICIENT_RESOURCES;

    Vad->u.VadFlags.PrivateMemory = 0;
    Vad->u.VadFlags.Protection = ProtectionMask;
    Vad->u2.VadFlags2.FileOffset = (ULONG)(Offset >> 16);
    Vad->u2.VadFlags2.Inherit = (InheritDisposition == ViewShare);
    Vad->u2.VadFlags2.CopyOnWrite = MI_IS_PROTECTION_COPY_ON_WRITE(ProtectionMask);
    Vad->ControlArea = ControlArea;
    Vad->FirstPrototypePte = FirstPte;
    Vad->LastContiguousPte = LastPte;

    if (MI_IS_PROTECTION_COPY_ON_WRITE(ProtectionMask))
    {
        CommitPages = Size >> PAGE_SHIFT;
        Status = MiChargeProcessCommitment(Process, CommitPages, MmCommitPrivate);
        if (!NT_SUCCESS(Status))
        {
            MiFreeVad(Vad);
            return Status;
        }
        Vad->u.VadFlags.CommitCharge = CommitPages;
    }

    MiReferenceViewControlArea(ControlArea);

    MiLockProcessAddressSpace(Process);

    if (Process->VmDeleted)
    {
        Status = STATUS_PROCESS_IS_TERMINATING;
    }
    else
    {
        if (Section->u.Flags.Based)
        {
            Base = (PVOID)(Section->Address.StartingVpn << PAGE_SHIFT);
            Base = (PVOID)((ULONG_PTR)Base + (ULONG_PTR)Offset);
        }
        else
        {
            Base = *BaseAddress ? (PVOID)ALIGN_DOWN_BY((ULONG_PTR)*BaseAddress, MI_VIEW_GRANULARITY) : NULL;
        }

        Status = MiInsertVadAtAddress(Process, Vad, &Base, Size, ZeroBits, MI_VIEW_GRANULARITY, AllocationType);
    }

    MiUnlockProcessAddressSpace(Process);

    if (!NT_SUCCESS(Status))
    {
        if (CommitPages) MiReturnProcessCommitment(Process, CommitPages, MmCommitPrivate);
        MiDereferenceViewControlArea(ControlArea);
        MiFreeVad(Vad);
        return Status;
    }

    //
    // Paging file backed reservations: commit what the caller asked for
    //
    if (CommitSize && !ControlArea->FilePointer && Section->u.Flags.Reserve)
    {
        SIZE_T Region = CommitSize;
        PVOID CommitBase = Base;
        (VOID)MiAllocateVirtualMemory(Process, &CommitBase, 0, &Region, MEM_COMMIT,
                                      MiProtectionToWin32(ProtectionMask));
    }

    UNREFERENCED_PARAMETER(Segment);
    *BaseAddress = Base;
    *ViewSize = Size;
    SectionOffset->QuadPart = Offset;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MiMapViewOfSection(
    _In_ PSECTION Section,
    _In_ PEPROCESS Process,
    _Inout_ PVOID *BaseAddress,
    _In_ ULONG_PTR ZeroBits,
    _In_ SIZE_T CommitSize,
    _Inout_opt_ PLARGE_INTEGER SectionOffset,
    _Inout_ PSIZE_T ViewSize,
    _In_ SECTION_INHERIT InheritDisposition,
    _In_ ULONG AllocationType,
    _In_ ULONG Protect)
{
    PCONTROL_AREA ControlArea = Section->Segment->ControlArea;
    LARGE_INTEGER Offset;
    ULONG ProtectionMask;

    if (!SectionOffset)
    {
        Offset.QuadPart = 0;
        SectionOffset = &Offset;
    }

    if (ControlArea->u.Flags.Image)
    {
        if (SectionOffset->QuadPart) return STATUS_INVALID_PARAMETER;
        return MiMapViewOfImageSection(ControlArea, Process, BaseAddress, ZeroBits, ViewSize, AllocationType);
    }

    ProtectionMask = MiMakeProtectionMask(Protect);
    if (ProtectionMask == MM_INVALID_PROTECTION) return STATUS_INVALID_PAGE_PROTECTION;

    if (!MiIsProtectionCompatible(Section->InitialPageProtection, Protect))
    {
        return STATUS_SECTION_PROTECTION;
    }

    if (ControlArea->u.Flags.PhysicalMemory)
    {
        return MiMapViewOfPhysicalSection(Process, BaseAddress, ZeroBits, SectionOffset,
                                          ViewSize, AllocationType, ProtectionMask);
    }

    return MiMapViewOfDataSection(Section, Process, BaseAddress, ZeroBits, CommitSize, SectionOffset,
                                  ViewSize, InheritDisposition, AllocationType, ProtectionMask);
}

NTSTATUS
NTAPI
MmMapViewOfSection(
    _In_ PVOID SectionObject,
    _In_ PEPROCESS Process,
    _Inout_ PVOID *BaseAddress,
    _In_ ULONG_PTR ZeroBits,
    _In_ SIZE_T CommitSize,
    _Inout_opt_ PLARGE_INTEGER SectionOffset,
    _Inout_ PSIZE_T ViewSize,
    _In_ SECTION_INHERIT InheritDisposition,
    _In_ ULONG AllocationType,
    _In_ ULONG Protect)
{
    KAPC_STATE ApcState;
    BOOLEAN Attached = FALSE;
    NTSTATUS Status;

    if (Process != PsGetCurrentProcess())
    {
        KeStackAttachProcess(&Process->Pcb, &ApcState);
        Attached = TRUE;
    }

    Status = MiMapViewOfSection((PSECTION)SectionObject, Process, BaseAddress, ZeroBits, CommitSize,
                                SectionOffset, ViewSize, InheritDisposition, AllocationType, Protect);

    if (Attached) KeUnstackDetachProcess(&ApcState);
    return Status;
}

/* UNMAPPING *****************************************************************/

VOID
NTAPI
MiRemoveMappedView(
    _In_ PEPROCESS CurrentProcess,
    _In_ PMMVAD Vad)
{
    PETHREAD Thread = PsGetCurrentThread();
    PCONTROL_AREA ControlArea = Vad->ControlArea;
    SIZE_T CommitCharge;

    MiRemoveVad(Vad, CurrentProcess);

    MiLockProcessWorkingSet(CurrentProcess, Thread);
    MiDeleteVirtualAddresses((ULONG_PTR)MI_VAD_START_VA(Vad), (ULONG_PTR)MI_VAD_END_VA(Vad), Vad);
    MiUnlockProcessWorkingSet(CurrentProcess, Thread);

    CommitCharge = Vad->u.VadFlags.CommitCharge;
    if (CommitCharge) MiReturnProcessCommitment(CurrentProcess, CommitCharge, MmCommitPrivate);

    if (ControlArea) MiDereferenceViewControlArea(ControlArea);
    MiFreeVad(Vad);
}

NTSTATUS
NTAPI
MiUnmapViewOfSection(
    _In_ PEPROCESS Process,
    _In_ PVOID BaseAddress,
    _In_ ULONG Flags)
{
    PMMVAD Vad;
    PVOID ImageBase = NULL;
    NTSTATUS Status = STATUS_SUCCESS;

    UNREFERENCED_PARAMETER(Flags);

    MiLockProcessAddressSpace(Process);

    if (Process->VmDeleted)
    {
        MiUnlockProcessAddressSpace(Process);
        return STATUS_PROCESS_IS_TERMINATING;
    }

    Vad = MiLocateVad(Process, BaseAddress);
    if (!Vad || (Vad->u.VadFlags.PrivateMemory && (Vad->u.VadFlags.VadType != VadDevicePhysicalMemory)))
    {
        Status = STATUS_NOT_MAPPED_VIEW;
    }
    else if (Vad->u.VadFlags.VadType == VadDevicePhysicalMemory)
    {
        if (Vad->u.VadFlags.NoChange && (MI_VAD_START_VA(Vad) == (PVOID)0x7FFE0000))
        {
            Status = STATUS_NOT_MAPPED_VIEW;
        }
        else
        {
            PETHREAD Thread = PsGetCurrentThread();
            MiRemoveVad(Vad, Process);
            MiLockProcessWorkingSet(Process, Thread);
            MiDeleteVirtualAddresses((ULONG_PTR)MI_VAD_START_VA(Vad), (ULONG_PTR)MI_VAD_END_VA(Vad), Vad);
            MiUnlockProcessWorkingSet(Process, Thread);
            MiFreeVad(Vad);
        }
    }
    else
    {
        if (Vad->u.VadFlags.VadType == VadImageMap) ImageBase = MI_VAD_START_VA(Vad);
        MiRemoveMappedView(Process, Vad);
    }

    MiUnlockProcessAddressSpace(Process);

    if (ImageBase && (Process == PsGetCurrentProcess())) DbgkUnMapViewOfSection(ImageBase);
    return Status;
}

NTSTATUS
NTAPI
MmUnmapViewOfSection(
    _In_ PEPROCESS Process,
    _In_ PVOID BaseAddress)
{
    KAPC_STATE ApcState;
    BOOLEAN Attached = FALSE;
    NTSTATUS Status;

    if (Process != PsGetCurrentProcess())
    {
        KeStackAttachProcess(&Process->Pcb, &ApcState);
        Attached = TRUE;
    }

    Status = MiUnmapViewOfSection(Process, BaseAddress, 0);

    if (Attached) KeUnstackDetachProcess(&ApcState);
    return Status;
}

//
// Banked video memory belongs to 16-bit display hardware
//
NTSTATUS
NTAPI
MmSetBankedSection(
    _In_ HANDLE ProcessHandle,
    _In_ PVOID VirtualAddress,
    _In_ ULONG BankLength,
    _In_ BOOLEAN ReadWriteBank,
    _In_ PVOID BankRoutine,
    _In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(ProcessHandle);
    UNREFERENCED_PARAMETER(VirtualAddress);
    UNREFERENCED_PARAMETER(BankLength);
    UNREFERENCED_PARAMETER(ReadWriteBank);
    UNREFERENCED_PARAMETER(BankRoutine);
    UNREFERENCED_PARAMETER(Context);
    return STATUS_NOT_IMPLEMENTED;
}

/* SYSTEM SERVICES ***********************************************************/

NTSTATUS
NTAPI
NtMapViewOfSection(
    _In_ HANDLE SectionHandle,
    _In_ HANDLE ProcessHandle,
    _Inout_ PVOID *BaseAddress,
    _In_ ULONG_PTR ZeroBits,
    _In_ SIZE_T CommitSize,
    _Inout_opt_ PLARGE_INTEGER SectionOffset,
    _Inout_ PSIZE_T ViewSize,
    _In_ SECTION_INHERIT InheritDisposition,
    _In_ ULONG AllocationType,
    _In_ ULONG Win32Protect)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    LARGE_INTEGER SafeSectionOffset;
    PVOID SafeBaseAddress;
    SIZE_T SafeViewSize;
    PSECTION Section;
    PEPROCESS Process;
    ACCESS_MASK DesiredAccess;
    ULONG ProtectionMask;
    NTSTATUS Status;

    if ((InheritDisposition != ViewShare) && (InheritDisposition != ViewUnmap)) return STATUS_INVALID_PARAMETER_8;
    if (AllocationType & ~(MEM_TOP_DOWN | MEM_LARGE_PAGES | MEM_DOS_LIM | SEC_NO_CHANGE | MEM_RESERVE))
    {
        return STATUS_INVALID_PARAMETER_9;
    }
    if ((ZeroBits > 21) && (ZeroBits < 32)) return STATUS_INVALID_PARAMETER_4;

    ProtectionMask = MiMakeProtectionMask(Win32Protect);
    if (ProtectionMask == MM_INVALID_PROTECTION) return STATUS_INVALID_PAGE_PROTECTION;

    SafeSectionOffset.QuadPart = 0;

    _SEH2_TRY
    {
        if (PreviousMode != KernelMode)
        {
            ProbeForWritePointer(BaseAddress);
            ProbeForWriteSize_t(ViewSize);
            if (SectionOffset) ProbeForWriteLargeInteger(SectionOffset);
        }
        SafeBaseAddress = *BaseAddress;
        SafeViewSize = *ViewSize;
        if (SectionOffset) SafeSectionOffset = *SectionOffset;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    if ((ULONG_PTR)SafeBaseAddress > (ULONG_PTR)MI_HIGHEST_VAD_ADDRESS) return STATUS_INVALID_PARAMETER_3;
    if (SafeViewSize > ((ULONG_PTR)MI_HIGHEST_VAD_ADDRESS - (ULONG_PTR)SafeBaseAddress)) return STATUS_INVALID_PARAMETER_3;

    if (SafeBaseAddress && (((ULONG_PTR)SafeBaseAddress & (MI_VIEW_GRANULARITY - 1)) !=
                            ((ULONG_PTR)SafeSectionOffset.LowPart & (MI_VIEW_GRANULARITY - 1))))
    {
        return STATUS_MAPPED_ALIGNMENT;
    }

    //
    // The section access needed follows the view protection
    //
    switch (ProtectionMask & MM_PROTECT_ACCESS)
    {
        case MM_EXECUTE:            DesiredAccess = SECTION_MAP_EXECUTE; break;
        case MM_EXECUTE_READ:
        case MM_EXECUTE_WRITECOPY:  DesiredAccess = SECTION_MAP_EXECUTE | SECTION_MAP_READ; break;
        case MM_EXECUTE_READWRITE:  DesiredAccess = SECTION_MAP_EXECUTE | SECTION_MAP_READ | SECTION_MAP_WRITE; break;
        case MM_READWRITE:          DesiredAccess = SECTION_MAP_READ | SECTION_MAP_WRITE; break;
        default:                    DesiredAccess = SECTION_MAP_READ; break;
    }

    Status = ObReferenceObjectByHandle(ProcessHandle,
                                       PROCESS_VM_OPERATION,
                                       PsProcessType,
                                       PreviousMode,
                                       (PVOID *)&Process,
                                       NULL);
    if (!NT_SUCCESS(Status)) return Status;

    Status = ObReferenceObjectByHandle(SectionHandle,
                                       DesiredAccess,
                                       MmSectionObjectType,
                                       PreviousMode,
                                       (PVOID *)&Section,
                                       NULL);
    if (!NT_SUCCESS(Status))
    {
        ObDereferenceObject(Process);
        return Status;
    }

    Status = MmMapViewOfSection(Section,
                                Process,
                                &SafeBaseAddress,
                                ZeroBits,
                                CommitSize,
                                &SafeSectionOffset,
                                &SafeViewSize,
                                InheritDisposition,
                                AllocationType,
                                Win32Protect);

    if (NT_SUCCESS(Status))
    {
        if (Section->u.Flags.Image && (Process == PsGetCurrentProcess()) &&
            (Status != STATUS_IMAGE_NOT_AT_BASE))
        {
            DbgkMapViewOfSection(Section, SafeBaseAddress, SafeSectionOffset.LowPart, SafeViewSize);
        }

        _SEH2_TRY
        {
            *BaseAddress = SafeBaseAddress;
            *ViewSize = SafeViewSize;
            if (SectionOffset) *SectionOffset = SafeSectionOffset;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
        }
        _SEH2_END;
    }

    ObDereferenceObject(Section);
    ObDereferenceObject(Process);
    return Status;
}

NTSTATUS
NTAPI
NtUnmapViewOfSection(
    _In_ HANDLE ProcessHandle,
    _In_ PVOID BaseAddress)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    PEPROCESS Process;
    NTSTATUS Status;

    Status = ObReferenceObjectByHandle(ProcessHandle,
                                       PROCESS_VM_OPERATION,
                                       PsProcessType,
                                       PreviousMode,
                                       (PVOID *)&Process,
                                       NULL);
    if (!NT_SUCCESS(Status)) return Status;

    Status = MmUnmapViewOfSection(Process, BaseAddress);
    ObDereferenceObject(Process);
    return Status;
}

/* EOF */
