/*
 * PROJECT:     NocturnalOS Kernel Security Support Provider Interface Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The kernel mode CNG primitives drivers take from ksecdd: random numbers
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "ksecdd.h"

#define NDEBUG
#include <debug.h>

/*
 * Only the random number generators are provided. An algorithm handle is a
 * small block that records which one was opened; BCryptGenRandom takes a
 * NULL handle with BCRYPT_USE_SYSTEM_PREFERRED_RNG as Windows does.
 */

#define KSEC_TAG_BCRYPT                     'gCsK'
#define KSEC_BCRYPT_ALG_MAGIC               0x47414C47  /* 'GLAG' */
#define KSEC_BCRYPT_USE_SYSTEM_PREFERRED_RNG 0x00000002

typedef struct _KSEC_BCRYPT_ALGORITHM
{
    ULONG Magic;
    ULONG Flags;
} KSEC_BCRYPT_ALGORITHM, *PKSEC_BCRYPT_ALGORITHM;

static const PCWSTR KsecRngAlgorithms[] =
{
    L"RNG",
    L"FIPS186DSARNG",
    L"DUALECRNG",
};

static
BOOLEAN
KsecIsRngAlgorithm(
    _In_ PCWSTR AlgId)
{
    UNICODE_STRING Wanted, Known;
    ULONG i;

    RtlInitUnicodeString(&Wanted, AlgId);
    for (i = 0; i < RTL_NUMBER_OF(KsecRngAlgorithms); i++)
    {
        RtlInitUnicodeString(&Known, KsecRngAlgorithms[i]);
        if (RtlEqualUnicodeString(&Wanted, &Known, TRUE))
            return TRUE;
    }

    return FALSE;
}

NTSTATUS
NTAPI
BCryptOpenAlgorithmProvider(
    _Out_ PVOID *phAlgorithm,
    _In_ PCWSTR pszAlgId,
    _In_opt_ PCWSTR pszImplementation,
    _In_ ULONG dwFlags)
{
    PKSEC_BCRYPT_ALGORITHM Algorithm;

    UNREFERENCED_PARAMETER(pszImplementation);

    if (!phAlgorithm || !pszAlgId)
        return STATUS_INVALID_PARAMETER;

    *phAlgorithm = NULL;

    if (!KsecIsRngAlgorithm(pszAlgId))
    {
        DPRINT1("KSEC: no provider for the algorithm %S\n", pszAlgId);
        return STATUS_NOT_FOUND;
    }

    Algorithm = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Algorithm), KSEC_TAG_BCRYPT);
    if (!Algorithm)
        return STATUS_NO_MEMORY;

    Algorithm->Magic = KSEC_BCRYPT_ALG_MAGIC;
    Algorithm->Flags = dwFlags;
    *phAlgorithm = Algorithm;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
BCryptCloseAlgorithmProvider(
    _Inout_ PVOID hAlgorithm,
    _In_ ULONG dwFlags)
{
    PKSEC_BCRYPT_ALGORITHM Algorithm = hAlgorithm;

    UNREFERENCED_PARAMETER(dwFlags);

    if (!Algorithm || Algorithm->Magic != KSEC_BCRYPT_ALG_MAGIC)
        return STATUS_INVALID_HANDLE;

    Algorithm->Magic = 0;
    ExFreePoolWithTag(Algorithm, KSEC_TAG_BCRYPT);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
BCryptGenRandom(
    _In_opt_ PVOID hAlgorithm,
    _Out_writes_bytes_(cbBuffer) PUCHAR pbBuffer,
    _In_ ULONG cbBuffer,
    _In_ ULONG dwFlags)
{
    PKSEC_BCRYPT_ALGORITHM Algorithm = hAlgorithm;

    if (!Algorithm)
    {
        if (!(dwFlags & KSEC_BCRYPT_USE_SYSTEM_PREFERRED_RNG))
            return STATUS_INVALID_HANDLE;
    }
    else if (Algorithm->Magic != KSEC_BCRYPT_ALG_MAGIC)
    {
        return STATUS_INVALID_HANDLE;
    }

    if (!cbBuffer)
        return STATUS_SUCCESS;
    if (!pbBuffer)
        return STATUS_INVALID_PARAMETER;

    return KsecGenRandom(pbBuffer, cbBuffer);
}
