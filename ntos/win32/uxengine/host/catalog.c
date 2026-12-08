/*
 * PROJECT:     NocturnalOS UXEngine
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The theme catalog: built from the backends, published to clients
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "uxehost.h"

static const UXE_BACKEND *const gapBackends[] =
{
    &gStockBackend,
    &gNativeBackend
};

static struct
{
    HANDLE hSection;
    PUXEP_CATALOG pShared;
    ULONG Backends;                     /* those that initialized */
    ULONG ulChange;
    UINT uChangeMsg;
    ULONG cEntries;
    UXE_ENTRY aEntries[UXEP_MAX_THEMES];
} gCat;

typedef struct _BUILD
{
    ULONG cEntries;
    PUXE_ENTRY aEntries;
} BUILD, *PBUILD;

static
BOOL
CatalogAdd(
    _In_ const UXE_ENTRY *pEntry,
    _In_ PVOID pvContext)
{
    PBUILD pBuild = pvContext;
    ULONG i;

    if (pBuild->cEntries >= UXEP_MAX_THEMES)
        return FALSE;

    /* The first backend to claim an id keeps it */
    for (i = 0; i < pBuild->cEntries; i++)
    {
        if (lstrcmpiW(pBuild->aEntries[i].Info.szId, pEntry->Info.szId) == 0)
            return TRUE;
    }

    pBuild->aEntries[pBuild->cEntries] = *pEntry;
    pBuild->aEntries[pBuild->cEntries].Info.Flags &= ~UXE_TF_ACTIVE;
    pBuild->cEntries++;
    return TRUE;
}

static
VOID
CatalogPublish(VOID)
{
    PUXEP_CATALOG pc = gCat.pShared;
    ULONG i;

    if (!pc)
        return;

    InterlockedIncrement(&pc->ulSeq);   /* odd: being written */
    MemoryBarrier();

    pc->Magic = UXEP_MAGIC;
    pc->Version = UXEP_VERSION;
    pc->ulChange = gCat.ulChange;
    pc->Backends = gCat.Backends;
    pc->cThemes = gCat.cEntries;
    pc->szActiveId[0] = UNICODE_NULL;
    for (i = 0; i < gCat.cEntries; i++)
    {
        pc->aThemes[i] = gCat.aEntries[i].Info;
        if (gCat.aEntries[i].Info.Flags & UXE_TF_ACTIVE)
            StringCchCopyW(pc->szActiveId, ARRAYSIZE(pc->szActiveId), gCat.aEntries[i].Info.szId);
    }

    MemoryBarrier();
    InterlockedIncrement(&pc->ulSeq);   /* even: done */
}

VOID
CatalogRebuild(
    _In_ BOOL bNotify)
{
    static UXE_ENTRY aNew[UXEP_MAX_THEMES];
    BUILD Build;
    ULONG i;
    BOOL bActive = FALSE;

    Build.cEntries = 0;
    Build.aEntries = aNew;
    for (i = 0; i < ARRAYSIZE(gapBackends); i++)
        gapBackends[i]->Enumerate(CatalogAdd, &Build);

    /* One theme is active at most. Stock is what shows when no other backend
     * draws, so it only gets the mark when nobody else claimed it */
    for (i = 0; i < Build.cEntries && !bActive; i++)
    {
        if (aNew[i].pBackend != &gStockBackend && aNew[i].pBackend->IsActive(&aNew[i]))
        {
            aNew[i].Info.Flags |= UXE_TF_ACTIVE;
            bActive = TRUE;
        }
    }
    for (i = 0; i < Build.cEntries && !bActive; i++)
    {
        if (aNew[i].pBackend == &gStockBackend && aNew[i].pBackend->IsActive(&aNew[i]))
        {
            aNew[i].Info.Flags |= UXE_TF_ACTIVE;
            bActive = TRUE;
        }
    }

    CopyMemory(gCat.aEntries, aNew, Build.cEntries * sizeof(UXE_ENTRY));
    gCat.cEntries = Build.cEntries;
    gCat.ulChange++;
    CatalogPublish();

    if (bNotify && gCat.uChangeMsg)
        PostMessageW(HWND_BROADCAST, gCat.uChangeMsg, (WPARAM)gCat.ulChange, 0);
}

static
PUXE_ENTRY
CatalogFind(
    _In_ PCWSTR pszId)
{
    ULONG i;

    for (i = 0; i < gCat.cEntries; i++)
    {
        if (lstrcmpiW(gCat.aEntries[i].Info.szId, pszId) == 0)
            return &gCat.aEntries[i];
    }
    return NULL;
}

HRESULT
CatalogApply(
    _In_ PCWSTR pszId)
{
    PUXE_ENTRY pEntry = CatalogFind(pszId);
    UXE_ENTRY Entry;
    HRESULT hr;

    if (!pEntry)
    {
        /* Maybe installed since the last look */
        CatalogRebuild(FALSE);
        pEntry = CatalogFind(pszId);
        if (!pEntry)
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    if (!(pEntry->Info.Flags & UXE_TF_AVAILABLE))
        return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);

    /* The backend may make windows repaint, and the catalog with them */
    Entry = *pEntry;
    hr = Entry.pBackend->Apply(&Entry);
    if (SUCCEEDED(hr))
        UxeRegWriteString(L"ActiveTheme", Entry.Info.szId);

    CatalogRebuild(TRUE);
    return hr;
}

HRESULT
CatalogRestoreStock(VOID)
{
    return CatalogApply(L"stock.classic");
}

BOOL
CatalogInitialize(VOID)
{
    ULONG i;

    gCat.uChangeMsg = RegisterWindowMessageW(UXEP_CHANGE_MESSAGE);

    gCat.hSection = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
                                       sizeof(UXEP_CATALOG), UXEP_CATALOG_SECTION);
    if (!gCat.hSection)
        return FALSE;

    gCat.pShared = MapViewOfFile(gCat.hSection, FILE_MAP_WRITE, 0, 0, sizeof(UXEP_CATALOG));
    if (!gCat.pShared)
    {
        CloseHandle(gCat.hSection);
        gCat.hSection = NULL;
        return FALSE;
    }

    for (i = 0; i < ARRAYSIZE(gapBackends); i++)
    {
        if (gapBackends[i]->Initialize())
            gCat.Backends |= gapBackends[i]->ulBit;
    }

    CatalogRebuild(FALSE);

    /* Themes live in memory: a new session starts stock, so put back the one
     * the user chose, or on the first logon the one the system ships with.
     * Stock needs nothing done */
    {
        WCHAR szActive[UXE_MAX_ID];
        PUXE_ENTRY pEntry;
        BOOL bChosen = UxeRegReadString(L"ActiveTheme", szActive, ARRAYSIZE(szActive));

        if (!bChosen)
            UxeRegReadDefaultTheme(szActive, ARRAYSIZE(szActive));

        if (szActive[0] &&
            (pEntry = CatalogFind(szActive)) != NULL &&
            pEntry->pBackend != &gStockBackend &&
            FAILED(CatalogApply(szActive)))
        {
            /* Gone or broken since: say stock rather than claim a theme that is not there */
            UxeRegWriteString(L"ActiveTheme", NULL);
            CatalogRebuild(FALSE);
        }
    }
    return TRUE;
}

VOID
CatalogShutdown(VOID)
{
    ULONG i;

    for (i = 0; i < ARRAYSIZE(gapBackends); i++)
    {
        if (gCat.Backends & gapBackends[i]->ulBit)
            gapBackends[i]->Shutdown();
    }
    gCat.Backends = 0;

    if (gCat.pShared)
        UnmapViewOfFile(gCat.pShared);
    if (gCat.hSection)
        CloseHandle(gCat.hSection);
    gCat.pShared = NULL;
    gCat.hSection = NULL;
}
