/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Time keeping on the time stamp counter
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

DBG_DEFAULT_CHANNEL(FIRMWARE);

/* GLOBALS ********************************************************************/

static ULONGLONG BlpTscFrequency;
static ULONGLONG BlpTscStart;

/* FUNCTIONS ******************************************************************/

/*
 * Animations and timeouts need a cheap clock. The TSC is invariant on every
 * x64 machine made in the last fifteen years, calibrate it once against the
 * firmware's Stall, which is the only clock UEFI guarantees.
 */
VOID
BlpTimeInitialize(VOID)
{
    ULONGLONG Begin, End;
    int CpuInfo[4];

    /* CPUID 15h: TSC to crystal ratio and the crystal clock, exact when given */
    __cpuid(CpuInfo, 0);
    if ((ULONG)CpuInfo[0] >= 0x15)
    {
        __cpuid(CpuInfo, 0x15);
        if (CpuInfo[0] && CpuInfo[1] && CpuInfo[2])
        {
            BlpTscFrequency = (ULONGLONG)(ULONG)CpuInfo[2] * (ULONG)CpuInfo[1] / (ULONG)CpuInfo[0];
        }
    }

    if (BlpTscFrequency == 0)
    {
        Begin = __rdtsc();
        BlpBootServices->Stall(5000);
        End = __rdtsc();
        BlpTscFrequency = (End - Begin) * 200;
    }

    /* Some hypervisors report nonsense, keep the UI usable anyway */
    if (BlpTscFrequency < 100000000ULL)
        BlpTscFrequency = 1000000000ULL;

    BlpTscStart = __rdtsc();
    TRACE("TSC runs at %I64u kHz\n", BlpTscFrequency / 1000);
}

ULONGLONG
BlTimeQueryMicroseconds(VOID)
{
    ULONGLONG Ticks = __rdtsc() - BlpTscStart;

    /* Split to avoid overflowing after ~5 hours at 1 GHz */
    return (Ticks / BlpTscFrequency) * 1000000ULL +
           ((Ticks % BlpTscFrequency) * 1000000ULL) / BlpTscFrequency;
}

ULONG
BlTimeQueryMilliseconds(VOID)
{
    return (ULONG)(BlTimeQueryMicroseconds() / 1000);
}

ULONGLONG
BlTimeGetTscFrequency(VOID)
{
    return BlpTscFrequency;
}

ULONGLONG
BlTimeGetEntropy(VOID)
{
    EFI_TIME Time;
    ULONGLONG Value = __rdtsc();

    if (!BlpBootServicesExited &&
        !EFI_ERROR(BlpRuntimeServices->GetTime(&Time, NULL)))
    {
        Value ^= ((ULONGLONG)Time.Nanosecond << 32) ^
                 ((ULONGLONG)Time.Second << 24) ^
                 ((ULONGLONG)Time.Minute << 16) ^
                 ((ULONGLONG)Time.Hour << 8) ^
                 Time.Day;
    }

    return Value;
}

/* EOF */
