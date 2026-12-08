/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Commitment accounting and pool quota limits
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * Every page that may need backing store is charged against the commit
 * limit (available RAM plus paging file space) before it is handed out.
 * Charges are lock free; a charge that would cross the limit first tries to
 * grow a paging file.
 */

/* GLOBALS *******************************************************************/

//
// Pool quota pools are raised in steps while plenty of the backing resource
// remains
//
#define MI_NONPAGED_QUOTA_INCREASE          (64 * _1KB)
#define MI_NONPAGED_QUOTA_CHECK             (256 * _1KB)
#define MI_PAGED_QUOTA_INCREASE             (512 * _1KB)
#define MI_PAGED_QUOTA_CHECK                (_1MB)

#define InterlockedCompareExchangeSizeT(Destination, Exchange, Comparand) \
    ((SIZE_T)InterlockedCompareExchange64((volatile LONG64 *)(Destination), (LONG64)(Exchange), (LONG64)(Comparand)))

SIZE_T MmTotalNonPagedPoolQuota;
SIZE_T MmTotalPagedPoolQuota;

//
// Number of failed charges, for diagnostics
//
static ULONG MiCommitFailures;

/* COMMIT CHARGE TRACKING ****************************************************/

VOID
NTAPI
MiTrackCommit(
    _In_ MI_COMMIT_CHARGE_TYPE Type,
    _In_ SSIZE_T Pages)
{
    ASSERT(Type < MmCommitMaximum);
    InterlockedExchangeAddSizeT(&MmCommitChargeByType[Type], (SIZE_T)Pages);
}

FORCEINLINE
VOID
MiUpdatePeakCommitment(
    _In_ SIZE_T NewTotal)
{
    SIZE_T Peak = MmPeakCommitment;

    while (NewTotal > Peak)
    {
        SIZE_T Seen = (SIZE_T)InterlockedCompareExchangeSizeT(&MmPeakCommitment, NewTotal, Peak);
        if (Seen == Peak) break;
        Peak = Seen;
    }
}

//
// Charge if the total stays within Limit
//
static
BOOLEAN
MiTryChargeCommitment(
    _In_ SIZE_T QuotaCharge,
    _In_ SIZE_T Limit)
{
    SIZE_T Current, NewTotal, Seen;

    Current = MmTotalCommittedPages;
    for (;;)
    {
        NewTotal = Current + QuotaCharge;
        if ((NewTotal < Current) || (NewTotal > Limit)) return FALSE;

        Seen = (SIZE_T)InterlockedCompareExchangeSizeT(&MmTotalCommittedPages, NewTotal, Current);
        if (Seen == Current) break;
        Current = Seen;
    }

    MiUpdatePeakCommitment(NewTotal);
    return TRUE;
}

static
VOID
MiForceChargeCommitment(
    _In_ SIZE_T QuotaCharge)
{
    SIZE_T NewTotal;

    NewTotal = InterlockedExchangeAddSizeT(&MmTotalCommittedPages, QuotaCharge) + QuotaCharge;
    MiUpdatePeakCommitment(NewTotal);
}

/* SYSTEM COMMITMENT *********************************************************/

BOOLEAN
NTAPI
MiChargeCommitmentCantExpand(
    _In_ SIZE_T QuotaCharge,
    _In_ BOOLEAN MustSucceed)
{
    SIZE_T Limit;

    //
    // Before phase 1 computes the limit everything is allowed
    //
    Limit = MmTotalCommitLimit;
    if (!Limit || MustSucceed)
    {
        MiForceChargeCommitment(QuotaCharge);
        return TRUE;
    }

    if (MiTryChargeCommitment(QuotaCharge, Limit)) return TRUE;

    InterlockedIncrement((PLONG)&MiCommitFailures);
    return FALSE;
}

BOOLEAN
NTAPI
MiChargeCommitment(
    _In_ SIZE_T QuotaCharge,
    _In_opt_ PEPROCESS Process)
{
    SIZE_T Limit, Reserve;
    ULONG Attempt;
    LARGE_INTEGER Delay;

    if (!MmTotalCommitLimit)
    {
        MiForceChargeCommitment(QuotaCharge);
        return TRUE;
    }

    //
    // Processes cannot dip into the reserve kept for the system
    //
    Reserve = Process ? MmSystemCommitReserve : 0;

    for (Attempt = 0; Attempt < 3; Attempt++)
    {
        Limit = MmTotalCommitLimit;
        if (Limit > Reserve)
        {
            if (MiTryChargeCommitment(QuotaCharge, Limit - Reserve)) return TRUE;
        }

        //
        // Growing a paging file needs I/O: only from passive level
        //
        if (KeGetCurrentIrql() != PASSIVE_LEVEL) break;

        if (MiPagingFilesExtensible &&
            MiExtendPagingFiles(QuotaCharge + Reserve + MmSystemCommitReserve))
        {
            continue;
        }

        //
        // Let the modified writer and trimmer return some memory, then retry
        //
        Delay.QuadPart = -10 * 1000 * 10;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }

    InterlockedIncrement((PLONG)&MiCommitFailures);
    return FALSE;
}

VOID
NTAPI
MiReturnCommitment(
    _In_ SIZE_T QuotaCharge)
{
    SIZE_T Previous;

    Previous = InterlockedExchangeAddSizeT(&MmTotalCommittedPages,
                                           (SIZE_T)(-(SSIZE_T)QuotaCharge));
    if (Previous < QuotaCharge)
    {
        KeBugCheckEx(MEMORY_MANAGEMENT,
                     MI_BUGCHECK_COMMIT_UNDERFLOW,
                     Previous,
                     QuotaCharge,
                     0);
    }
}

/* PROCESS COMMITMENT ********************************************************/

NTSTATUS
NTAPI
MiChargeProcessCommitment(
    _In_ PEPROCESS Process,
    _In_ SIZE_T Pages,
    _In_ MI_COMMIT_CHARGE_TYPE Type)
{
    NTSTATUS Status;
    SIZE_T NewCharge;
    BOOLEAN MustSucceed;

    if (!Pages) return STATUS_SUCCESS;

    //
    // Page tables are charged from the fault path with locks held: they are
    // a few pages and always succeed
    //
    MustSucceed = (Type == MmCommitPageTables);

    if (!MustSucceed && Process->CommitChargeLimit &&
        ((Process->CommitCharge + Pages) > Process->CommitChargeLimit))
    {
        return STATUS_COMMITMENT_LIMIT;
    }

    if (MustSucceed)
    {
        (VOID)MiChargeCommitmentCantExpand(Pages, TRUE);
    }
    else if (!MiChargeCommitment(Pages, Process))
    {
        return STATUS_COMMITMENT_LIMIT;
    }

    if (!MustSucceed)
    {
        Status = PsChargeProcessPageFileQuota(Process, Pages);
        if (!NT_SUCCESS(Status))
        {
            MiReturnCommitment(Pages);
            return Status;
        }
    }

    NewCharge = InterlockedExchangeAddSizeT(&Process->CommitCharge, Pages) + Pages;
    if (NewCharge > Process->CommitChargePeak) Process->CommitChargePeak = NewCharge;

    InterlockedExchangeAddSizeT(&MmProcessCommit, Pages);
    MiTrackCommit(Type, (SSIZE_T)Pages);
    return STATUS_SUCCESS;
}

VOID
NTAPI
MiReturnProcessCommitment(
    _In_ PEPROCESS Process,
    _In_ SIZE_T Pages,
    _In_ MI_COMMIT_CHARGE_TYPE Type)
{
    if (!Pages) return;

    ASSERT(Process->CommitCharge >= Pages);
    InterlockedExchangeAddSizeT(&Process->CommitCharge, (SIZE_T)(-(SSIZE_T)Pages));
    InterlockedExchangeAddSizeT(&MmProcessCommit, (SIZE_T)(-(SSIZE_T)Pages));

    if (Type != MmCommitPageTables) PsReturnProcessPageFileQuota(Process, Pages);

    MiReturnCommitment(Pages);
    MiTrackCommit(Type, -(SSIZE_T)Pages);
}

/* POOL QUOTA ****************************************************************/

BOOLEAN
NTAPI
MmRaisePoolQuota(
    _In_ POOL_TYPE PoolType,
    _In_ SIZE_T CurrentMaxQuota,
    _Out_ PSIZE_T NewMaxQuota)
{
    SIZE_T Free;

    //
    // Called with the process quota spinlock held: never block
    //
    if ((PoolType & BASE_POOL_TYPE_MASK) == NonPagedPool)
    {
        Free = (MmMaximumNonPagedPoolInPages - MmAllocatedNonPagedPoolPages) << PAGE_SHIFT;
        if (Free < MI_NONPAGED_QUOTA_CHECK) return FALSE;

        InterlockedExchangeAddSizeT(&MmTotalNonPagedPoolQuota, MI_NONPAGED_QUOTA_INCREASE);
        *NewMaxQuota = CurrentMaxQuota + MI_NONPAGED_QUOTA_INCREASE;
        return TRUE;
    }

    if (MmTotalCommitLimit && (MmTotalCommittedPages < MmTotalCommitLimit))
    {
        Free = (MmTotalCommitLimit - MmTotalCommittedPages) << PAGE_SHIFT;
    }
    else if (!MmTotalCommitLimit)
    {
        Free = MAXULONG_PTR;
    }
    else
    {
        Free = 0;
    }

    if (Free < MI_PAGED_QUOTA_CHECK) return FALSE;

    InterlockedExchangeAddSizeT(&MmTotalPagedPoolQuota, MI_PAGED_QUOTA_INCREASE);
    *NewMaxQuota = CurrentMaxQuota + MI_PAGED_QUOTA_INCREASE;
    return TRUE;
}

VOID
NTAPI
MmReturnPoolQuota(
    _In_ POOL_TYPE PoolType,
    _In_ SIZE_T QuotaToReturn)
{
    if ((PoolType & BASE_POOL_TYPE_MASK) == NonPagedPool)
    {
        InterlockedExchangeAddSizeT(&MmTotalNonPagedPoolQuota, (SIZE_T)(-(SSIZE_T)QuotaToReturn));
    }
    else
    {
        InterlockedExchangeAddSizeT(&MmTotalPagedPoolQuota, (SIZE_T)(-(SSIZE_T)QuotaToReturn));
    }
}

/* EOF */
