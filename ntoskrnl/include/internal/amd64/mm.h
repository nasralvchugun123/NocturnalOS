/*
 * PROJECT:     NocturnalOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     AMD64 virtual address layout and page table addressing
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

#include <internal/x86x64/mm.h>

#ifndef _1KB
#define _1KB                                (1024ULL)
#define _1MB                                (1024ULL * _1KB)
#define _1GB                                (1024ULL * _1MB)
#endif
#ifndef _64K
#define _64K                                (64ULL * _1KB)
#endif

#define SESSION_POOL_LOOKASIDES             21

#define _MI_PAGING_LEVELS                   4
#define _MI_HAS_NO_EXECUTE                  1

//
// Physical address width supported by the PFN database (52 bits of PA)
//
#define MI_PHYSICAL_ADDRESS_BITS            52
#define MI_PFN_BITS                         (MI_PHYSICAL_ADDRESS_BITS - PAGE_SHIFT)
#define MI_MAXIMUM_PFN                      ((1ULL << MI_PFN_BITS) - 1)

//
// User address space (8 TB, compatible with 8-byte SLIST headers)
//
#define MI_LOWEST_USER_ADDRESS              ((PVOID)0x0000000000010000ULL)
#define MI_USER_PROBE_ADDRESS               ((PVOID)0x000007FFFFFF0000ULL)
#define MI_HIGHEST_VAD_ADDRESS              ((PVOID)0x000007FFFFFEFFFFULL)
#define MI_DEFAULT_SYSTEM_RANGE_START       ((PVOID)0xFFFF080000000000ULL)

//
// Limits reported to 32-bit code (KUSER_SHARED_DATA)
//
#define MM_HIGHEST_USER_ADDRESS_WOW64       0x7FFEFFFF
#define MM_SYSTEM_RANGE_START_WOW64         0x80000000

//
// Kernel address space (all regions are 512 GB / PXE aligned unless noted)
//
#define MI_PAGE_TABLE_BASE                  0xFFFFF68000000000ULL // PTE_BASE
#define MI_PAGE_TABLE_END                   0xFFFFF6FFFFFFFFFFULL
#define MI_HYPER_SPACE_START                0xFFFFF70000000000ULL // per-process
#define MI_HYPER_SPACE_END                  0xFFFFF77FFFFFFFFFULL
#define MI_SHARED_SYSTEM_PAGE               0xFFFFF78000000000ULL // KI_USER_SHARED_DATA
#define MI_SYSTEM_CACHE_WS_START            0xFFFFF78000001000ULL
#define MI_SYSTEM_CACHE_WS_END              0xFFFFF7FFFFFFFFFFULL
#define MI_KSEG0_START                      0xFFFFF80000000000ULL // loader mappings
#define MI_KSEG0_END                        0xFFFFF87FFFFFFFFFULL
#define MI_SYSTEM_PTE_START                 0xFFFFF88000000000ULL // 128 GB
#define MI_SYSTEM_PTE_END                   0xFFFFF89FFFFFFFFFULL
#define MI_PAGED_POOL_START                 0xFFFFF8A000000000ULL // 128 GB
#define MI_PAGED_POOL_END                   0xFFFFF8BFFFFFFFFFULL
#define MI_SESSION_SPACE_START              0xFFFFF90000000000ULL // 512 GB
#define MI_SESSION_SPACE_END                0xFFFFF98000000000ULL
#define MI_DYNAMIC_VA_START                 0xFFFFF98000000000ULL // 1 TB
#define MI_DYNAMIC_VA_END                   0xFFFFFA7FFFFFFFFFULL
#define MI_PFN_DATABASE_START               0xFFFFFA8000000000ULL
#define MI_NONPAGED_POOL_END                0xFFFFFFFFFFBFFFFFULL
#define MI_HAL_VA_START                     0xFFFFFFFFFFC00000ULL
#define MI_HIGHEST_SYSTEM_ADDRESS           0xFFFFFFFFFFFFFFFFULL

//
// Per-process hyperspace layout
//
#define MI_HYPERSPACE_PTES                  512
#define MI_HYPERSPACE_SLOTS_PER_CPU         8
#define MI_MAPPING_RANGE_START              MI_HYPER_SPACE_START
#define MI_MAPPING_RANGE_END                (MI_MAPPING_RANGE_START + MI_HYPERSPACE_PTES * PAGE_SIZE)
#define MI_WORKING_SET_LIST                 (MI_HYPER_SPACE_START + 0x1000000ULL)
#define MI_WORKING_SET_LIST_END             (MI_HYPER_SPACE_START + 0x7F00000000ULL)

//
// Region sizes and tuning constants
//
#define PDE_MAPPED_VA                       (PTE_PER_PAGE * PAGE_SIZE)
#define PPE_MAPPED_VA                       (PDE_PER_PAGE * PDE_MAPPED_VA)
#define PXE_MAPPED_VA                       (PPE_PER_PAGE * PPE_MAPPED_VA)
#define MI_LARGE_PAGE_SIZE                  PDE_MAPPED_VA
#define MI_LARGE_PAGE_SHIFT                 PDI_SHIFT

#define MI_SYSTEM_VIEW_SIZE                 (512ULL * _1MB)
#define MI_SESSION_VIEW_SIZE                (512ULL * _1MB)
#define MI_SESSION_POOL_SIZE                (64ULL * _1MB)
#define MI_SESSION_IMAGE_SIZE               (16ULL * _1MB)
#define MI_SESSION_WORKING_SET_SIZE         (16ULL * _1MB)

#define MI_MAX_NONPAGED_POOL_SIZE           (128ULL * _1GB)
#define MI_MAX_PAGED_POOL_SIZE              (MI_PAGED_POOL_END - MI_PAGED_POOL_START + 1)
#define MI_MIN_INIT_PAGED_POOLSIZE          (32ULL * _1MB)
#define MI_NUMBER_SYSTEM_PTES_MAX           ((MI_SYSTEM_PTE_END - MI_SYSTEM_PTE_START + 1) >> PAGE_SHIFT)

#define MI_SECONDARY_COLORS_DEFAULT         64
#define MI_SECONDARY_COLORS_MIN             8
#define MI_SECONDARY_COLORS_MAX             1024

#define MM_PTE_SOFTWARE_PROTECTION_BITS     5

#define MM_EMPTY_LIST                       ((ULONG_PTR)-1)
#define MM_EMPTY_PTE_LIST                   ((ULONG)0xFFFFFFFF)

//
// Hardware PTE bits
//
#define MM_PTE_VALID_MASK                   0x0000000000000001ULL
#define MM_PTE_WRITE_MASK                   0x0000000000000002ULL
#define MM_PTE_OWNER_MASK                   0x0000000000000004ULL
#define MM_PTE_WRITE_THROUGH_MASK           0x0000000000000008ULL
#define MM_PTE_CACHE_DISABLE_MASK           0x0000000000000010ULL
#define MM_PTE_ACCESS_MASK                  0x0000000000000020ULL
#define MM_PTE_DIRTY_MASK                   0x0000000000000040ULL
#define MM_PTE_LARGE_PAGE_MASK              0x0000000000000080ULL
#define MM_PTE_PAT_MASK                     0x0000000000000080ULL
#define MM_PTE_GLOBAL_MASK                  0x0000000000000100ULL
#define MM_PTE_COPY_ON_WRITE_MASK           0x0000000000000200ULL
#define MM_PTE_PROTOTYPE_MASK               0x0000000000000400ULL
#define MM_PTE_TRANSITION_MASK              0x0000000000000800ULL
#define MM_PTE_NO_EXECUTE_MASK              0x8000000000000000ULL
#define MM_PTE_FRAME_MASK                   0x000FFFFFFFFFF000ULL
#define MM_PTE_PROTECTION_SHIFT             5
#define MM_PTE_PROTECTION_MASK              (0x1FULL << MM_PTE_PROTECTION_SHIFT)
#define MM_PTE_PAGEFILE_LOW_SHIFT           1
#define MM_PTE_PAGEFILE_LOW_MASK            (0xFULL << MM_PTE_PAGEFILE_LOW_SHIFT)
#define MM_PTE_PAGEFILE_HIGH_SHIFT          32
#define MM_PTE_PROTO_PROTECTION_SHIFT       11
#define MM_PTE_PROTO_ADDRESS_SHIFT          16

//
// Page fault error code bits
//
#define MI_FAULT_PRESENT                    0x00000001
#define MI_FAULT_WRITE                      0x00000002
#define MI_FAULT_USER                       0x00000004
#define MI_FAULT_RESERVED_BIT               0x00000008
#define MI_FAULT_INSTRUCTION                0x00000010
#define MI_FAULT_PROTECTION_KEY             0x00000020
#define MI_FAULT_SHADOW_STACK               0x00000040

#define MI_IS_NOT_PRESENT_FAULT(FaultCode)  (((FaultCode) & MI_FAULT_PRESENT) == 0)
#define MI_IS_WRITE_ACCESS(FaultCode)       (((FaultCode) & MI_FAULT_WRITE) != 0)
#define MI_IS_INSTRUCTION_FETCH(FaultCode)  (((FaultCode) & MI_FAULT_INSTRUCTION) != 0)

//
// Self-map translation: virtual address -> paging structure entry
//
FORCEINLINE
PMMPTE
MiGetPteAddress(_In_ PVOID Va)
{
    return (PMMPTE)(PTE_BASE + ((((ULONG64)Va) >> (PTI_SHIFT - 3)) & (0xFFFFFFFFFULL << 3)));
}

FORCEINLINE
PMMPTE
MiGetPdeAddress(_In_ PVOID Va)
{
    return (PMMPTE)(PDE_BASE + ((((ULONG64)Va) >> (PDI_SHIFT - 3)) & (0x7FFFFFFULL << 3)));
}

FORCEINLINE
PMMPTE
MiGetPpeAddress(_In_ PVOID Va)
{
    return (PMMPTE)(PPE_BASE + ((((ULONG64)Va) >> (PPI_SHIFT - 3)) & (0x3FFFFULL << 3)));
}

FORCEINLINE
PMMPTE
MiGetPxeAddress(_In_ PVOID Va)
{
    return (PMMPTE)(PXE_BASE + ((((ULONG64)Va) >> (PXI_SHIFT - 3)) & (0x1FFULL << 3)));
}

FORCEINLINE ULONG MiGetPteOffset(_In_ PVOID Va) { return (ULONG)((((ULONG64)Va) >> PTI_SHIFT) & 0x1FF); }
FORCEINLINE ULONG MiGetPdeOffset(_In_ PVOID Va) { return (ULONG)((((ULONG64)Va) >> PDI_SHIFT) & 0x1FF); }
FORCEINLINE ULONG MiGetPpeOffset(_In_ PVOID Va) { return (ULONG)((((ULONG64)Va) >> PPI_SHIFT) & 0x1FF); }
FORCEINLINE ULONG MiGetPxeOffset(_In_ PVOID Va) { return (ULONG)((((ULONG64)Va) >> PXI_SHIFT) & 0x1FF); }

//
// Self-map translation: paging structure entry -> virtual address it maps
// (signed shifts restore the canonical sign extension)
//
FORCEINLINE PVOID MiGetVirtualAddressMappedByPte(_In_ PMMPTE Pte) { return (PVOID)(((LONG64)Pte << 25) >> 16); }
FORCEINLINE PVOID MiGetVirtualAddressMappedByPde(_In_ PMMPTE Pde) { return (PVOID)(((LONG64)Pde << 34) >> 16); }
FORCEINLINE PVOID MiGetVirtualAddressMappedByPpe(_In_ PMMPTE Ppe) { return (PVOID)(((LONG64)Ppe << 43) >> 16); }
FORCEINLINE PVOID MiGetVirtualAddressMappedByPxe(_In_ PMMPTE Pxe) { return (PVOID)(((LONG64)Pxe << 52) >> 16); }

//
// Walk upward from one paging level to the next
//
#define MiGetPdeForPte(Pte)                 MiGetPteAddress(Pte)
#define MiGetPpeForPte(Pte)                 MiGetPdeAddress(Pte)
#define MiGetPxeForPte(Pte)                 MiGetPpeAddress(Pte)
#define MiGetPpeForPde(Pde)                 MiGetPteAddress(Pde)
#define MiGetPxeForPde(Pde)                 MiGetPdeAddress(Pde)
#define MiGetPxeForPpe(Ppe)                 MiGetPteAddress(Ppe)

#define MiIsPteOnPdeBoundary(Pte)           ((((ULONG_PTR)(Pte)) & (PAGE_SIZE - 1)) == 0)
#define MiIsPteOnPpeBoundary(Pte)           ((((ULONG_PTR)(Pte)) & (PDE_PER_PAGE * PAGE_SIZE - 1)) == 0)
#define MiIsPteOnPxeBoundary(Pte)           ((((ULONG_PTR)(Pte)) & (PPE_PER_PAGE * PDE_PER_PAGE * PAGE_SIZE - 1)) == 0)

//
// Compatibility spellings used by code outside of Mm
//
#define MiAddressToPte(Va)                  MiGetPteAddress((PVOID)(Va))
#define MiAddressToPde(Va)                  MiGetPdeAddress((PVOID)(Va))
#define MiAddressToPpe(Va)                  MiGetPpeAddress((PVOID)(Va))
#define MiAddressToPxe(Va)                  MiGetPxeAddress((PVOID)(Va))
#define MiPteToAddress(Pte)                 MiGetVirtualAddressMappedByPte(Pte)

FORCEINLINE
BOOLEAN
MiIsPdeForAddressValid(_In_ PVOID Va)
{
    return ((MiGetPxeAddress(Va)->u.Long & MM_PTE_VALID_MASK) &&
            (MiGetPpeAddress(Va)->u.Long & MM_PTE_VALID_MASK) &&
            (MiGetPdeAddress(Va)->u.Long & MM_PTE_VALID_MASK));
}

//
// PTE atomic updates
//
#define InterlockedCompareExchangePte(PointerPte, Exchange, Comperand) \
    InterlockedCompareExchange64((PLONG64)(PointerPte), (LONG64)(Exchange), (LONG64)(Comperand))

#define InterlockedExchangePte(PointerPte, Value) \
    InterlockedExchange64((PLONG64)(PointerPte), (LONG64)(Value))
