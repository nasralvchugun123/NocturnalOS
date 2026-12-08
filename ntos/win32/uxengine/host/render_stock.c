/*
 * PROJECT:     NocturnalOS UXEngine
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Stock render backend: the look user32 and win32k draw by themselves
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "uxehost.h"

#define STOCK_ID_CLASSIC    L"stock.classic"

/*
 * There are no visual styles any more, so the stock look is simply what the
 * system draws when nobody draws over it. Choosing it means switching every
 * other backend off; there is nothing of its own to turn on.
 */

static
BOOL
StockInitialize(VOID)
{
    return TRUE;
}

static
VOID
StockShutdown(VOID)
{
}

static
VOID
StockEnumerate(
    _In_ PFN_UXE_ADD pfnAdd,
    _In_ PVOID pvContext)
{
    UXE_ENTRY Entry;

    ZeroMemory(&Entry, sizeof(Entry));
    Entry.Info.cbSize = sizeof(Entry.Info);
    Entry.Info.Kind = UXE_KIND_CLASSIC;
    Entry.Info.Flags = UXE_TF_STOCK | UXE_TF_AVAILABLE;
    Entry.pBackend = &gStockBackend;
    StringCchCopyW(Entry.Info.szId, ARRAYSIZE(Entry.Info.szId), STOCK_ID_CLASSIC);
    StringCchCopyW(Entry.Info.szName, ARRAYSIZE(Entry.Info.szName), L"Classic");
    StringCchCopyW(Entry.Info.szAuthor, ARRAYSIZE(Entry.Info.szAuthor), L"NocturnalOS");
    StringCchCopyW(Entry.Info.szDescription, ARRAYSIZE(Entry.Info.szDescription),
                   L"The look the system draws by itself");
    pfnAdd(&Entry, pvContext);
}

static
BOOL
StockIsActive(
    _In_ const UXE_ENTRY *pEntry)
{
    UNREFERENCED_PARAMETER(pEntry);

    /* The catalog asks the other backends first; whatever is left is stock */
    return TRUE;
}

static
HRESULT
StockApply(
    _In_ const UXE_ENTRY *pEntry)
{
    HRESULT hr;

    UNREFERENCED_PARAMETER(pEntry);

    hr = NativeRestoreStock();
    return FAILED(hr) ? hr : S_OK;
}

const UXE_BACKEND gStockBackend =
{
    L"stock",
    UXE_BACKEND_STOCK,
    StockInitialize,
    StockShutdown,
    StockEnumerate,
    StockIsActive,
    StockApply
};
