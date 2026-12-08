/*
 * PROJECT:     NocturnalOS Task Manager
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     GPU usage from the engine statistics of dxgkrnl
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* Not in the precompiled header: d3dkmthk.h wants the NT status codes */

#include <stdarg.h>
#include <stdlib.h>
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <d3dkmthk.h>
#include <strsafe.h>

#include "gpudata.h"

#ifndef NT_SUCCESS
#define NT_SUCCESS(Status)  (((NTSTATUS)(Status)) >= 0)
#endif

/*
 * Like the Windows task manager: D3DKMTQueryStatistics gives how long each
 * engine (node) had work on it; the share of the wall time between two
 * samples is its usage, the busiest engine is the GPU usage. The name is the
 * chip type dxgkrnl reports, the driver behind the present.
 */

#define GPU_MAX_NODES       8
#define GPU_NAME_EVERY      5       /* refreshes between two looks at the name */

typedef NTSTATUS (APIENTRY *PFN_OPEN)(D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME *);
typedef NTSTATUS (APIENTRY *PFN_CLOSE)(const D3DKMT_CLOSEADAPTER *);
typedef NTSTATUS (APIENTRY *PFN_STATS)(const D3DKMT_QUERYSTATISTICS *);
typedef NTSTATUS (APIENTRY *PFN_INFO)(const D3DKMT_QUERYADAPTERINFO *);

static HMODULE hGdiVista;
static PFN_OPEN pfnOpen;
static PFN_CLOSE pfnClose;
static PFN_STATS pfnStats;
static PFN_INFO pfnInfo;
static BOOL bTried;

static D3DKMT_HANDLE hAdapter;
static LUID AdapterLuid;
static ULONG EngineCount;
static ULONG Usage;
static ULONG NameTicks;
static WCHAR szName[128];

static LONGLONG LastRunning[GPU_MAX_NODES];
static LONGLONG LastWall;
static BOOL bHaveSample;

static BOOL GpuOpen(void)
{
    D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME Open;
    DISPLAY_DEVICEW dd;

    if (hAdapter)
        return TRUE;
    if (bTried && !pfnOpen)
        return FALSE;

    if (!bTried)
    {
        bTried = TRUE;
        hGdiVista = LoadLibraryW(L"gdi32_vista.dll");
        if (!hGdiVista)
            return FALSE;
        pfnOpen = (PFN_OPEN)GetProcAddress(hGdiVista, "D3DKMTOpenAdapterFromGdiDisplayName");
        pfnClose = (PFN_CLOSE)GetProcAddress(hGdiVista, "D3DKMTCloseAdapter");
        pfnStats = (PFN_STATS)GetProcAddress(hGdiVista, "D3DKMTQueryStatistics");
        pfnInfo = (PFN_INFO)GetProcAddress(hGdiVista, "D3DKMTQueryAdapterInfo");
        if (!pfnOpen || !pfnStats)
        {
            pfnOpen = NULL;
            return FALSE;
        }
    }

    ZeroMemory(&dd, sizeof(dd));
    dd.cb = sizeof(dd);
    if (!EnumDisplayDevicesW(NULL, 0, &dd, 0))
        StringCchCopyW(dd.DeviceName, _countof(dd.DeviceName), L"\\\\.\\DISPLAY1");

    ZeroMemory(&Open, sizeof(Open));
    StringCchCopyW(Open.DeviceName, _countof(Open.DeviceName), dd.DeviceName);
    if (!NT_SUCCESS(pfnOpen(&Open)))
        return FALSE;

    hAdapter = Open.hAdapter;
    AdapterLuid = Open.AdapterLuid;
    return TRUE;
}

static void GpuRefreshName(void)
{
    D3DKMT_ADAPTERREGISTRYINFO Info;
    D3DKMT_QUERYADAPTERINFO Query;

    if (!pfnInfo)
        return;

    ZeroMemory(&Info, sizeof(Info));
    ZeroMemory(&Query, sizeof(Query));
    Query.hAdapter = hAdapter;
    Query.Type = KMTQAITYPE_ADAPTERREGISTRYINFO;
    Query.pPrivateDriverData = &Info;
    Query.PrivateDriverDataSize = sizeof(Info);

    if (NT_SUCCESS(pfnInfo(&Query)) && Info.ChipType[0])
        StringCchCopyW(szName, _countof(szName), Info.ChipType);
}

static LONGLONG GpuNow100ns(void)
{
    LARGE_INTEGER Now, Frequency;

    QueryPerformanceCounter(&Now);
    QueryPerformanceFrequency(&Frequency);
    return (Now.QuadPart / Frequency.QuadPart) * 10000000 +
           ((Now.QuadPart % Frequency.QuadPart) * 10000000) / Frequency.QuadPart;
}

void GpuDataRefresh(void)
{
    D3DKMT_QUERYSTATISTICS Stats;
    LONGLONG Running[GPU_MAX_NODES], Wall;
    ULONG Nodes, i, Best = 0;

    if (!GpuOpen())
        return;

    if (NameTicks++ % GPU_NAME_EVERY == 0)
        GpuRefreshName();

    ZeroMemory(&Stats, sizeof(Stats));
    Stats.Type = D3DKMT_QUERYSTATISTICS_ADAPTER;
    Stats.AdapterLuid = AdapterLuid;
    if (!NT_SUCCESS(pfnStats(&Stats)))
    {
        EngineCount = 0;
        Usage = 0;
        bHaveSample = FALSE;
        return;
    }

    Nodes = min(Stats.QueryResult.AdapterInformation.NodeCount, GPU_MAX_NODES);
    if (Nodes != EngineCount)
    {
        /* A driver came or went: the old times mean nothing */
        EngineCount = Nodes;
        bHaveSample = FALSE;
        GpuRefreshName();
    }

    Wall = GpuNow100ns();
    for (i = 0; i < Nodes; i++)
    {
        ZeroMemory(&Stats, sizeof(Stats));
        Stats.Type = D3DKMT_QUERYSTATISTICS_NODE;
        Stats.AdapterLuid = AdapterLuid;
        Stats.QueryNode.NodeId = i;
        Running[i] = NT_SUCCESS(pfnStats(&Stats)) ?
                     Stats.QueryResult.NodeInformation.GlobalInformation.RunningTime.QuadPart : 0;
    }

    if (bHaveSample && Wall > LastWall)
    {
        for (i = 0; i < Nodes; i++)
        {
            LONGLONG Delta = Running[i] - LastRunning[i];
            ULONG Percent;

            if (Delta < 0)
                Delta = 0;
            Percent = (ULONG)((Delta * 100 + (Wall - LastWall) / 2) / (Wall - LastWall));
            Best = max(Best, min(Percent, 100));
        }
        Usage = Best;
    }

    for (i = 0; i < Nodes; i++)
        LastRunning[i] = Running[i];
    LastWall = Wall;
    bHaveSample = TRUE;
}

ULONG GpuDataGetUsage(void)
{
    return EngineCount ? Usage : 0;
}

ULONG GpuDataGetEngineCount(void)
{
    return EngineCount;
}

LPCWSTR GpuDataGetName(void)
{
    return szName;
}

void GpuDataTerminate(void)
{
    if (hAdapter && pfnClose)
    {
        D3DKMT_CLOSEADAPTER Close;

        Close.hAdapter = hAdapter;
        pfnClose(&Close);
    }
    hAdapter = 0;

    if (hGdiVista)
        FreeLibrary(hGdiVista);
    hGdiVista = NULL;
}
