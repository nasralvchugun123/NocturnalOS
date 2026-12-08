/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     AMD64 PTE encoding, decoding and TB maintenance
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

//
// Protection codes stored in the 5-bit software protection field
//
#define MM_ZERO_ACCESS                      0
#define MM_READONLY                         1
#define MM_EXECUTE                          2
#define MM_EXECUTE_READ                     3
#define MM_READWRITE                        4
#define MM_WRITECOPY                        5
#define MM_EXECUTE_READWRITE                6
#define MM_EXECUTE_WRITECOPY                7
#define MM_NOCACHE                          0x08
#define MM_GUARD_PAGE                       0x10
#define MM_WRITECOMBINE                     0x18
#define MM_DECOMMIT                         0x10
#define MM_NOACCESS                         0x18
#define MM_PROTECT_ACCESS                   0x07
#define MM_PROTECT_SPECIAL                  0x18
#define MM_INVALID_PROTECTION               ((ULONG)-1)

#define MM_PROTECTION_COPY_MASK             1
#define MM_PROTECTION_EXECUTE_MASK          2
#define MM_PROTECTION_WRITE_MASK            4

#define MI_IS_PROTECTION_WRITABLE(P)        (((P) & MM_PROTECTION_WRITE_MASK) != 0)
#define MI_IS_PROTECTION_COPY_ON_WRITE(P)   (((P) & (MM_PROTECTION_WRITE_MASK | MM_PROTECTION_COPY_MASK)) == \
                                             (MM_PROTECTION_WRITE_MASK | MM_PROTECTION_COPY_MASK))
#define MI_IS_PROTECTION_EXECUTABLE(P)      (((P) & MM_PROTECTION_EXECUTE_MASK) != 0)
#define MI_IS_PROTECTION_NOACCESS(P)        (((P) & MM_PROTECT_ACCESS) == MM_ZERO_ACCESS)
#define MI_IS_PROTECTION_GUARD(P)           ((((P) & MM_PROTECT_SPECIAL) == MM_GUARD_PAGE) && !MI_IS_PROTECTION_NOACCESS(P))
#define MI_IS_PROTECTION_NOCACHE(P)         ((((P) & MM_PROTECT_SPECIAL) == MM_NOCACHE) && !MI_IS_PROTECTION_NOACCESS(P))
#define MI_IS_PROTECTION_WRITECOMBINE(P)    ((((P) & MM_PROTECT_SPECIAL) == MM_WRITECOMBINE) && !MI_IS_PROTECTION_NOACCESS(P))
#define MI_IS_PROTECTION_DECOMMIT(P)        ((P) == MM_DECOMMIT)

//
// The copy bit only means copy-on-write next to the write bit: on its own it
// is part of MM_READONLY / MM_EXECUTE_READ and must stay
//
#define MI_MAKE_PROTECTION_NOT_COPY(P)      (MI_IS_PROTECTION_COPY_ON_WRITE(P) ? \
                                             ((P) & ~MM_PROTECTION_COPY_MASK) : (P))
#define MI_MAKE_PROTECTION_COPY(P)          (MI_IS_PROTECTION_WRITABLE(P) ? \
                                             ((P) | MM_PROTECTION_COPY_MASK) : (P))

//
// Software PTE markers
//
#define MI_PTE_LOOKUP_NEEDED                0xFFFFFFFFULL
#define MI_PAGEFILE_INDEX_NONE              0
#define MI_MAXIMUM_PAGEFILE_INDEX           15

//
// Per-PTE flag bits reused by the system PTE allocator for free-run headers
//
#define MI_SYSPTE_FREE_MARKER               0x0000000000000800ULL

extern const ULONG64 MmProtectToPteMask[32];
extern const ULONG MmProtectToValue[32];
extern ULONG64 MiPteNoExecuteMask;
extern BOOLEAN MiPatSupported;

/* PTE classification *******************************************************/

FORCEINLINE BOOLEAN MI_IS_PTE_VALID(_In_ MMPTE Pte) { return (Pte.u.Long & MM_PTE_VALID_MASK) != 0; }

FORCEINLINE
BOOLEAN
MI_IS_PTE_PROTOTYPE(_In_ MMPTE Pte)
{
    return ((Pte.u.Long & (MM_PTE_VALID_MASK | MM_PTE_PROTOTYPE_MASK)) == MM_PTE_PROTOTYPE_MASK);
}

FORCEINLINE
BOOLEAN
MI_IS_PTE_TRANSITION(_In_ MMPTE Pte)
{
    return ((Pte.u.Long & (MM_PTE_VALID_MASK | MM_PTE_PROTOTYPE_MASK | MM_PTE_TRANSITION_MASK)) ==
            MM_PTE_TRANSITION_MASK);
}

FORCEINLINE
BOOLEAN
MI_IS_PTE_SOFTWARE(_In_ MMPTE Pte)
{
    return ((Pte.u.Long & (MM_PTE_VALID_MASK | MM_PTE_PROTOTYPE_MASK | MM_PTE_TRANSITION_MASK)) == 0);
}

FORCEINLINE BOOLEAN MI_IS_PTE_ZERO(_In_ MMPTE Pte) { return (Pte.u.Long == 0); }

FORCEINLINE ULONG MI_GET_PAGEFILE_INDEX(_In_ MMPTE Pte)
{
    return (ULONG)((Pte.u.Long & MM_PTE_PAGEFILE_LOW_MASK) >> MM_PTE_PAGEFILE_LOW_SHIFT);
}

FORCEINLINE ULONG MI_GET_PAGEFILE_OFFSET(_In_ MMPTE Pte)
{
    return (ULONG)(Pte.u.Long >> MM_PTE_PAGEFILE_HIGH_SHIFT);
}

FORCEINLINE
BOOLEAN
MI_IS_PTE_DEMAND_ZERO(_In_ MMPTE Pte)
{
    return MI_IS_PTE_SOFTWARE(Pte) &&
           (MI_GET_PAGEFILE_OFFSET(Pte) == 0) &&
           (MI_GET_PAGEFILE_INDEX(Pte) == 0);
}

FORCEINLINE
BOOLEAN
MI_IS_PTE_IN_PAGEFILE(_In_ MMPTE Pte)
{
    return MI_IS_PTE_SOFTWARE(Pte) && (MI_GET_PAGEFILE_OFFSET(Pte) != 0);
}

FORCEINLINE
BOOLEAN
MI_IS_PTE_LOOKUP_NEEDED(_In_ MMPTE Pte)
{
    return MI_IS_PTE_PROTOTYPE(Pte) && ((Pte.u.Long >> 32) == MI_PTE_LOOKUP_NEEDED);
}

/* PTE field extraction *****************************************************/

FORCEINLINE PFN_NUMBER MI_GET_PAGE_FRAME_FROM_PTE(_In_ PMMPTE Pte)
{
    return (PFN_NUMBER)((Pte->u.Long & MM_PTE_FRAME_MASK) >> PAGE_SHIFT);
}

FORCEINLINE PFN_NUMBER MI_GET_PAGE_FRAME_FROM_TRANSITION_PTE(_In_ PMMPTE Pte)
{
    return (PFN_NUMBER)((Pte->u.Long & MM_PTE_FRAME_MASK) >> PAGE_SHIFT);
}

FORCEINLINE ULONG MI_GET_PROTECTION_FROM_SOFT_PTE(_In_ PMMPTE Pte)
{
    return (ULONG)((Pte->u.Long & MM_PTE_PROTECTION_MASK) >> MM_PTE_PROTECTION_SHIFT);
}

#define MI_GET_PROTECTION_FROM_TRANSITION_PTE(Pte) MI_GET_PROTECTION_FROM_SOFT_PTE(Pte)

FORCEINLINE ULONG MI_GET_PROTECTION_FROM_PROTO_PTE(_In_ PMMPTE Pte)
{
    return (ULONG)((Pte->u.Long >> MM_PTE_PROTO_PROTECTION_SHIFT) & 0x1F);
}

FORCEINLINE PMMPTE MI_GET_PROTO_ADDRESS(_In_ PMMPTE Pte)
{
    return (PMMPTE)(((LONG64)Pte->u.Long) >> MM_PTE_PROTO_ADDRESS_SHIFT);
}

FORCEINLINE PVOID MI_GET_SUBSECTION_ADDRESS(_In_ PMMPTE Pte)
{
    return (PVOID)(((LONG64)Pte->u.Long) >> MM_PTE_PROTO_ADDRESS_SHIFT);
}

/* PTE construction *********************************************************/

FORCEINLINE
VOID
MI_MAKE_DEMAND_ZERO_PTE(_Out_ PMMPTE NewPte, _In_ ULONG Protection)
{
    NewPte->u.Long = ((ULONG64)Protection << MM_PTE_PROTECTION_SHIFT);
}

FORCEINLINE
VOID
MI_MAKE_PAGEFILE_PTE(_Out_ PMMPTE NewPte,
                     _In_ ULONG PageFileIndex,
                     _In_ ULONG PageFileOffset,
                     _In_ ULONG Protection)
{
    NewPte->u.Long = ((ULONG64)PageFileOffset << MM_PTE_PAGEFILE_HIGH_SHIFT) |
                     ((ULONG64)PageFileIndex << MM_PTE_PAGEFILE_LOW_SHIFT) |
                     ((ULONG64)Protection << MM_PTE_PROTECTION_SHIFT);
}

FORCEINLINE
VOID
MI_MAKE_TRANSITION_PTE(_Out_ PMMPTE NewPte, _In_ PFN_NUMBER PageFrameIndex, _In_ ULONG Protection)
{
    NewPte->u.Long = ((ULONG64)PageFrameIndex << PAGE_SHIFT) |
                     ((ULONG64)Protection << MM_PTE_PROTECTION_SHIFT) |
                     MM_PTE_TRANSITION_MASK;
}

FORCEINLINE
VOID
MI_MAKE_PROTOTYPE_PTE(_Out_ PMMPTE NewPte, _In_ PMMPTE ProtoPte, _In_ ULONG Protection)
{
    NewPte->u.Long = ((ULONG64)ProtoPte << MM_PTE_PROTO_ADDRESS_SHIFT) |
                     ((ULONG64)(Protection & 0x1F) << MM_PTE_PROTO_PROTECTION_SHIFT) |
                     MM_PTE_PROTOTYPE_MASK;
}

FORCEINLINE
VOID
MI_MAKE_SUBSECTION_PTE(_Out_ PMMPTE NewPte, _In_ PVOID Subsection, _In_ ULONG Protection)
{
    NewPte->u.Long = ((ULONG64)Subsection << MM_PTE_PROTO_ADDRESS_SHIFT) |
                     ((ULONG64)Protection << MM_PTE_PROTECTION_SHIFT) |
                     MM_PTE_PROTOTYPE_MASK;
}

FORCEINLINE
VOID
MI_MAKE_LOOKUP_NEEDED_PTE(_Out_ PMMPTE NewPte, _In_ ULONG Protection)
{
    NewPte->u.Long = (MI_PTE_LOOKUP_NEEDED << 32) |
                     ((ULONG64)(Protection & 0x1F) << MM_PTE_PROTO_PROTECTION_SHIFT) |
                     MM_PTE_PROTOTYPE_MASK;
}

//
// Build a valid PTE. Kernel writable pages are pre-dirtied so the CPU never
// has to perform a locked dirty-bit update on them.
//
FORCEINLINE
VOID
MI_MAKE_VALID_PTE(_Out_ PMMPTE NewPte,
                  _In_ PFN_NUMBER PageFrameIndex,
                  _In_ ULONG Protection,
                  _In_ BOOLEAN UserPage)
{
    ULONG64 Value;

    Value = MmProtectToPteMask[Protection & 0x1F] | ((ULONG64)PageFrameIndex << PAGE_SHIFT) | MM_PTE_VALID_MASK;
    if (UserPage)
    {
        Value |= MM_PTE_OWNER_MASK;
    }
    else
    {
        Value |= MM_PTE_ACCESS_MASK;
        if (Value & MM_PTE_WRITE_MASK) Value |= MM_PTE_DIRTY_MASK;
    }

    NewPte->u.Long = Value;
}

FORCEINLINE
VOID
MI_MAKE_VALID_KERNEL_PTE(_Out_ PMMPTE NewPte, _In_ PFN_NUMBER PageFrameIndex, _In_ ULONG Protection)
{
    MI_MAKE_VALID_PTE(NewPte, PageFrameIndex, Protection, FALSE);
}

//
// Page directory entries are always fully permissive; access control
// happens at the leaf level.
//
FORCEINLINE
VOID
MI_MAKE_VALID_PDE(_Out_ PMMPTE NewPde, _In_ PFN_NUMBER PageFrameIndex, _In_ BOOLEAN UserPage)
{
    NewPde->u.Long = ((ULONG64)PageFrameIndex << PAGE_SHIFT) |
                     MM_PTE_VALID_MASK | MM_PTE_WRITE_MASK | MM_PTE_ACCESS_MASK | MM_PTE_DIRTY_MASK |
                     (UserPage ? MM_PTE_OWNER_MASK : 0);
}

/* PTE writes ***************************************************************/

FORCEINLINE
VOID
MI_WRITE_VALID_PTE(_Out_ PMMPTE PointerPte, _In_ MMPTE NewPte)
{
    ASSERT(MI_IS_PTE_VALID(NewPte));
    *(volatile ULONG64 *)&PointerPte->u.Long = NewPte.u.Long;
}

FORCEINLINE
VOID
MI_WRITE_INVALID_PTE(_Out_ PMMPTE PointerPte, _In_ MMPTE NewPte)
{
    ASSERT(!MI_IS_PTE_VALID(NewPte));
    *(volatile ULONG64 *)&PointerPte->u.Long = NewPte.u.Long;
}

FORCEINLINE
VOID
MI_ERASE_PTE(_Out_ PMMPTE PointerPte)
{
    *(volatile ULONG64 *)&PointerPte->u.Long = 0;
}

//
// Atomically capture and clear a valid PTE so that hardware A/D updates racing
// with us are never lost.
//
FORCEINLINE
MMPTE
MI_CAPTURE_AND_CLEAR_PTE(_Inout_ PMMPTE PointerPte, _In_ MMPTE NewPte)
{
    MMPTE OldPte;

    OldPte.u.Long = (ULONG64)InterlockedExchange64((volatile LONG64 *)&PointerPte->u.Long,
                                                   (LONG64)NewPte.u.Long);
    return OldPte;
}

FORCEINLINE
VOID
MI_UPDATE_VALID_PTE(_Out_ PMMPTE PointerPte, _In_ MMPTE NewPte)
{
    ASSERT(MI_IS_PTE_VALID(NewPte));
    InterlockedExchange64((volatile LONG64 *)&PointerPte->u.Long, (LONG64)NewPte.u.Long);
}

/* TB maintenance ***********************************************************/

FORCEINLINE
VOID
MiFlushTbEntryLocal(_In_ PVOID Va)
{
    __invlpg(Va);
}

FORCEINLINE
VOID
MiFlushTbEntry(_In_ PVOID Va)
{
    KeInvalidateTlbEntry(Va);
}

FORCEINLINE
VOID
MiFlushProcessTb(VOID)
{
    KeFlushProcessTb();
}

FORCEINLINE
VOID
MiFlushEntireTb(VOID)
{
    KeFlushEntireTb(TRUE, TRUE);
}

//
// Flush a run of virtual addresses. Small runs use INVLPG broadcasts, large
// runs fall back to a full flush which is cheaper beyond a few dozen pages.
//
#define MI_FLUSH_RANGE_THRESHOLD            32

FORCEINLINE
VOID
MiFlushTbRange(_In_ PVOID Va, _In_ PFN_NUMBER NumberOfPages, _In_ BOOLEAN UserRange)
{
    PFN_NUMBER i;

    if (NumberOfPages > MI_FLUSH_RANGE_THRESHOLD)
    {
        if (UserRange) MiFlushProcessTb();
        else MiFlushEntireTb();
        return;
    }

    for (i = 0; i < NumberOfPages; i++)
    {
        MiFlushTbEntry((PVOID)((ULONG_PTR)Va + (i << PAGE_SHIFT)));
    }
}
