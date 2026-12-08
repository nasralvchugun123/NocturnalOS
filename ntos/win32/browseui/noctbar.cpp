/*
 * PROJECT:     NocturnalOS browseui
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Nocturnal Explorer chrome navigation on glass and a command bar
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "precomp.h"
#include "noctbar.h"

//# Must match DWM_FRAME_KEY in win32ss/gdi/eng/dwm.h
#define NB_GLASS        RGB(22, 28, 44)
#define NB_BAR          RGB(20, 22, 29)
#define NB_EDGE         RGB(38, 42, 54)
#define NB_FIELD        RGB(14, 17, 26)
#define NB_FIELDEDGE    RGB(58, 66, 88)
#define NB_HOT          RGB(48, 56, 78)
#define NB_ON           RGB(42, 58, 92)
#define NB_TEXT         RGB(222, 226, 236)
#define NB_DIM          RGB(118, 126, 142)
#define NB_ACCENT       RGB(127, 176, 255)

#define NB_MAXCRUMBS    4

enum NB_HIT
{
    NBH_NONE = 0, NBH_BACK, NBH_FORWARD, NBH_UP, NBH_ADDRESS, NBH_SEARCH,
    NBH_ORGANIZE, NBH_FOLDERS, NBH_COPY, NBH_DELETE, NBH_VIEW,
    NBH_CRUMB0 = 100
};

struct NOCTBAR
{
    CComPtr<IUnknown> site;
    HWND hwnd;
    HWND hwndSearch;
    BOOL bBack, bForward;
    INT iHot, iDown;
    RECT rcBack, rcForward, rcUp, rcAddress, rcSearch;
    RECT rcOrganize, rcFolders, rcCopy, rcDelete, rcView;
    INT cCrumbs;
    RECT rcCrumb[NB_MAXCRUMBS];
    PIDLIST_ABSOLUTE apidl[NB_MAXCRUMBS];
    WCHAR szCrumb[NB_MAXCRUMBS][MAX_PATH];
    HICON hIcon;
    HFONT hFont, hFontBold;
};

static const WCHAR szNoctBarClass[] = L"NocturnalExplorerBar";

//# Labels: Russian or English by the UI language, no resources needed
enum
{
    IDS_NOCT_ORGANIZE, IDS_NOCT_FOLDERS, IDS_NOCT_SEARCH, IDS_NOCT_CUT, IDS_NOCT_COPY,
    IDS_NOCT_PASTE, IDS_NOCT_SELECTALL, IDS_NOCT_DELETE, IDS_NOCT_RENAME, IDS_NOCT_PROPERTIES,
    IDS_NOCT_VIEWLARGE, IDS_NOCT_VIEWSMALL, IDS_NOCT_VIEWLIST, IDS_NOCT_VIEWDETAILS
};

static const PCWSTR aszNbEn[] =
{
    L"Organize", L"Folders", L"Search", L"Cut", L"Copy", L"Paste", L"Select all", L"Delete",
    L"Rename", L"Properties", L"Large icons", L"Small icons", L"List", L"Details"
};

static const PCWSTR aszNbRu[] =
{
    L"\x0423\x043F\x043E\x0440\x044F\x0434\x043E\x0447\x0438\x0442\x044C",
    L"\x041F\x0430\x043F\x043A\x0438",
    L"\x041F\x043E\x0438\x0441\x043A",
    L"\x0412\x044B\x0440\x0435\x0437\x0430\x0442\x044C",
    L"\x041A\x043E\x043F\x0438\x0440\x043E\x0432\x0430\x0442\x044C",
    L"\x0412\x0441\x0442\x0430\x0432\x0438\x0442\x044C",
    L"\x0412\x044B\x0434\x0435\x043B\x0438\x0442\x044C \x0432\x0441\x0435",
    L"\x0423\x0434\x0430\x043B\x0438\x0442\x044C",
    L"\x041F\x0435\x0440\x0435\x0438\x043C\x0435\x043D\x043E\x0432\x0430\x0442\x044C",
    L"\x0421\x0432\x043E\x0439\x0441\x0442\x0432\x0430",
    L"\x041A\x0440\x0443\x043F\x043D\x044B\x0435 \x0437\x043D\x0430\x0447\x043A\x0438",
    L"\x041C\x0435\x043B\x043A\x0438\x0435 \x0437\x043D\x0430\x0447\x043A\x0438",
    L"\x0421\x043F\x0438\x0441\x043E\x043A",
    L"\x0422\x0430\x0431\x043B\x0438\x0446\x0430"
};

static void NbStr(UINT id, PWSTR psz, INT cch)
{
    BOOL bRu = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN;
    StringCchCopyW(psz, cch, (bRu ? aszNbRu : aszNbEn)[id]);
}

static HFONT NbFont(BOOL bBold)
{
    LOGFONTW lf;
    GetObjectW(GetStockObject(DEFAULT_GUI_FONT), sizeof(lf), &lf);
    lf.lfHeight = -13;
    lf.lfWeight = bBold ? FW_SEMIBOLD : FW_NORMAL;
    lf.lfQuality = CLEARTYPE_QUALITY;
    return CreateFontIndirectW(&lf);
}

static void NbRound(HDC hdc, const RECT *prc, int r, COLORREF crFill, COLORREF crEdge)
{
    HBRUSH hbr = CreateSolidBrush(crFill);
    HPEN hpen = CreatePen(PS_SOLID, 1, crEdge);
    HGDIOBJ ob = SelectObject(hdc, hbr), op = SelectObject(hdc, hpen);
    RoundRect(hdc, prc->left, prc->top, prc->right, prc->bottom, r, r);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(hbr);
    DeleteObject(hpen);
}

static void NbLine(HDC hdc, int x1, int y1, int x2, int y2)
{
    MoveToEx(hdc, x1, y1, NULL);
    LineTo(hdc, x2, y2);
}

//# Arrows and small glyphs, 2px strokes centred on the rect
static void NbGlyph(HDC hdc, const RECT *prc, INT iHit, COLORREF cr)
{
    HPEN hpen = CreatePen(PS_SOLID, 2, cr);
    HGDIOBJ op = SelectObject(hdc, hpen);
    HGDIOBJ ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    int cx = (prc->left + prc->right) / 2, cy = (prc->top + prc->bottom) / 2;

    switch (iHit)
    {
        case NBH_BACK:
            NbLine(hdc, cx + 6, cy, cx - 6, cy);
            NbLine(hdc, cx - 6, cy, cx - 1, cy - 5);
            NbLine(hdc, cx - 6, cy, cx - 1, cy + 5);
            break;
        case NBH_FORWARD:
            NbLine(hdc, cx - 6, cy, cx + 6, cy);
            NbLine(hdc, cx + 6, cy, cx + 1, cy - 5);
            NbLine(hdc, cx + 6, cy, cx + 1, cy + 5);
            break;
        case NBH_UP:
            NbLine(hdc, cx, cy + 6, cx, cy - 6);
            NbLine(hdc, cx, cy - 6, cx - 5, cy - 1);
            NbLine(hdc, cx, cy - 6, cx + 5, cy - 1);
            break;
        case NBH_SEARCH:
            Ellipse(hdc, cx - 6, cy - 6, cx + 3, cy + 3);
            NbLine(hdc, cx + 2, cy + 2, cx + 6, cy + 6);
            break;
        case NBH_COPY:
            RoundRect(hdc, cx - 6, cy - 3, cx + 3, cy + 7, 3, 3);
            NbLine(hdc, cx - 3, cy - 6, cx + 6, cy - 6);
            NbLine(hdc, cx + 6, cy - 6, cx + 6, cy + 4);
            break;
        case NBH_DELETE:
            NbLine(hdc, cx - 7, cy - 5, cx + 7, cy - 5);
            NbLine(hdc, cx - 2, cy - 7, cx + 2, cy - 7);
            RoundRect(hdc, cx - 5, cy - 4, cx + 6, cy + 7, 3, 3);
            break;
        case NBH_VIEW:
            Rectangle(hdc, cx - 7, cy - 6, cx - 1, cy);
            Rectangle(hdc, cx + 1, cy - 6, cx + 7, cy);
            Rectangle(hdc, cx - 7, cy + 2, cx - 1, cy + 8);
            Rectangle(hdc, cx + 1, cy + 2, cx + 7, cy + 8);
            break;
        case NBH_FOLDERS:
            RoundRect(hdc, cx - 7, cy - 6, cx + 7, cy + 7, 3, 3);
            NbLine(hdc, cx - 2, cy - 5, cx - 2, cy + 6);
            break;
    }
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(hpen);
}

static void NbChevron(HDC hdc, int x, int cy, COLORREF cr, BOOL bDown)
{
    HPEN hpen = CreatePen(PS_SOLID, 1, cr);
    HGDIOBJ op = SelectObject(hdc, hpen);
    if (bDown)
    {
        NbLine(hdc, x - 3, cy - 1, x, cy + 2);
        NbLine(hdc, x, cy + 2, x + 4, cy - 2);
    }
    else
    {
        NbLine(hdc, x - 1, cy - 4, x + 2, cy);
        NbLine(hdc, x + 2, cy, x - 2, cy + 4);
    }
    SelectObject(hdc, op);
    DeleteObject(hpen);
}

static PIDLIST_ABSOLUTE NbCurrentPidl(NOCTBAR *pnb)
{
    CComPtr<IBrowserService> browser;
    PIDLIST_ABSOLUTE pidl = NULL;

    if (FAILED(IUnknown_QueryService(pnb->site, SID_SShellBrowser, IID_PPV_ARG(IBrowserService, &browser))))
        return NULL;
    if (FAILED(browser->GetPidl(&pidl)))
        return NULL;
    return pidl;
}

static void NbFreeCrumbs(NOCTBAR *pnb)
{
    for (INT i = 0; i < pnb->cCrumbs; i++)
        ILFree(pnb->apidl[i]);
    pnb->cCrumbs = 0;
    if (pnb->hIcon)
        DestroyIcon(pnb->hIcon);
    pnb->hIcon = NULL;
}

//# The current folder and up to three parents, the root dropped
static void NbLoadCrumbs(NOCTBAR *pnb)
{
    PIDLIST_ABSOLUTE pidl = NbCurrentPidl(pnb), apidl[NB_MAXCRUMBS];
    INT c = 0;
    SHFILEINFOW sfi;

    NbFreeCrumbs(pnb);
    if (!pidl)
        return;

    if (SHGetFileInfoW((LPCWSTR)pidl, 0, &sfi, sizeof(sfi), SHGFI_PIDL | SHGFI_ICON | SHGFI_SMALLICON))
        pnb->hIcon = sfi.hIcon;

    while (pidl && c < NB_MAXCRUMBS)
    {
        apidl[c++] = pidl;
        if (ILIsEmpty(pidl))
            break;
        pidl = ILClone(pidl);
        if (!pidl || !ILRemoveLastID(pidl) || ILIsEmpty(pidl))
        {
            //# Keep the desktop as the first crumb
            if (pidl && c < NB_MAXCRUMBS)
                apidl[c++] = pidl;
            else if (pidl)
                ILFree(pidl);
            break;
        }
    }

    for (INT i = 0; i < c; i++)
    {
        PIDLIST_ABSOLUTE p = apidl[c - 1 - i];
        SHFILEINFOW sfiName;
        pnb->apidl[i] = p;
        pnb->szCrumb[i][0] = 0;
        if (SHGetFileInfoW((LPCWSTR)p, 0, &sfiName, sizeof(sfiName), SHGFI_PIDL | SHGFI_DISPLAYNAME))
            StringCchCopyW(pnb->szCrumb[i], MAX_PATH, sfiName.szDisplayName);
    }
    pnb->cCrumbs = c;
}

static void NbLayout(NOCTBAR *pnb)
{
    RECT rc;
    int y, h = 28, x;

    GetClientRect(pnb->hwnd, &rc);

    y = (NOCTBAR_NAV_HEIGHT - h) / 2;
    SetRect(&pnb->rcBack, 8, y, 8 + h, y + h);
    SetRect(&pnb->rcForward, pnb->rcBack.right + 4, y, pnb->rcBack.right + 4 + h, y + h);
    SetRect(&pnb->rcUp, pnb->rcForward.right + 4, y, pnb->rcForward.right + 4 + h, y + h);
    SetRect(&pnb->rcSearch, max(rc.right - 8 - 190, pnb->rcUp.right + 120), y, rc.right - 8, y + h);
    SetRect(&pnb->rcAddress, pnb->rcUp.right + 10, y, pnb->rcSearch.left - 8, y + h);

    if (pnb->hwndSearch)
        SetWindowPos(pnb->hwndSearch, NULL, pnb->rcSearch.left + 28, y + 6,
                     pnb->rcSearch.right - pnb->rcSearch.left - 38, h - 12, SWP_NOZORDER | SWP_NOACTIVATE);

    y = NOCTBAR_NAV_HEIGHT + (NOCTBAR_CMD_HEIGHT - 26) / 2;
    x = 10;
    SetRect(&pnb->rcOrganize, x, y, x + 108, y + 26);  x = pnb->rcOrganize.right + 6;
    SetRect(&pnb->rcFolders, x, y, x + 76, y + 26);    x = pnb->rcFolders.right + 6;
    SetRect(&pnb->rcCopy, x, y, x + 30, y + 26);       x = pnb->rcCopy.right + 2;
    SetRect(&pnb->rcDelete, x, y, x + 30, y + 26);
    SetRect(&pnb->rcView, rc.right - 10 - 44, y, rc.right - 10, y + 26);
}

static BOOL NbFoldersShown(NOCTBAR *pnb)
{
    OLECMD cmd = { 0x23, 0 };
    if (FAILED(IUnknown_QueryStatus(pnb->site, CGID_Explorer, 1, &cmd, NULL)))
        return FALSE;
    return !!(cmd.cmdf & OLECMDF_LATCHED);
}

static void NbPaint(NOCTBAR *pnb)
{
    PAINTSTRUCT ps;
    HDC hdcWnd = BeginPaint(pnb->hwnd, &ps), hdc;
    RECT rc, r;
    HBITMAP hbm, hbmOld;
    HBRUSH hbr;
    HGDIOBJ of;
    WCHAR sz[64];

    GetClientRect(pnb->hwnd, &rc);
    hdc = CreateCompatibleDC(hdcWnd);
    hbm = CreateCompatibleBitmap(hdcWnd, rc.right, rc.bottom);
    hbmOld = (HBITMAP)SelectObject(hdc, hbm);
    SetBkMode(hdc, TRANSPARENT);
    of = SelectObject(hdc, pnb->hFont);

    //# Navigation row: glass
    r = rc; r.bottom = NOCTBAR_NAV_HEIGHT;
    hbr = CreateSolidBrush(NB_GLASS);
    FillRect(hdc, &r, hbr);
    DeleteObject(hbr);

    //# Command row: the top of the dark sheet, rounded into the glass
    r = rc; r.top = NOCTBAR_NAV_HEIGHT;
    hbr = CreateSolidBrush(NB_BAR);
    FillRect(hdc, &r, hbr);
    DeleteObject(hbr);
    r.bottom = r.top + 20;
    NbRound(hdc, &r, 14, NB_BAR, NB_EDGE);
    hbr = CreateSolidBrush(NB_BAR);
    r.left += 1; r.right -= 1; r.top += 8; r.bottom = rc.bottom;
    FillRect(hdc, &r, hbr);
    DeleteObject(hbr);
    hbr = CreateSolidBrush(NB_EDGE);
    SetRect(&r, 0, rc.bottom - 1, rc.right, rc.bottom);
    FillRect(hdc, &r, hbr);
    SetRect(&r, 0, NOCTBAR_NAV_HEIGHT + 7, 1, rc.bottom);
    FillRect(hdc, &r, hbr);
    SetRect(&r, rc.right - 1, NOCTBAR_NAV_HEIGHT + 7, rc.right, rc.bottom);
    FillRect(hdc, &r, hbr);
    DeleteObject(hbr);

    //# Round buttons
    if (pnb->bBack)
        NbRound(hdc, &pnb->rcBack, 28, pnb->iHot == NBH_BACK ? NB_HOT : RGB(44, 52, 72), RGB(70, 80, 106));
    else if (pnb->iHot == NBH_BACK)
        NbRound(hdc, &pnb->rcBack, 28, NB_HOT, NB_HOT);
    NbGlyph(hdc, &pnb->rcBack, NBH_BACK, pnb->bBack ? NB_TEXT : NB_DIM);
    if (pnb->iHot == NBH_FORWARD && pnb->bForward)
        NbRound(hdc, &pnb->rcForward, 28, NB_HOT, NB_HOT);
    NbGlyph(hdc, &pnb->rcForward, NBH_FORWARD, pnb->bForward ? NB_TEXT : NB_DIM);
    if (pnb->iHot == NBH_UP)
        NbRound(hdc, &pnb->rcUp, 28, NB_HOT, NB_HOT);
    NbGlyph(hdc, &pnb->rcUp, NBH_UP, NB_TEXT);

    //# Address: the crumbs
    NbRound(hdc, &pnb->rcAddress, 28, NB_FIELD, NB_FIELDEDGE);
    {
        int x = pnb->rcAddress.left + 10;
        int cy = (pnb->rcAddress.top + pnb->rcAddress.bottom) / 2;
        if (pnb->hIcon)
        {
            DrawIconEx(hdc, x, cy - 8, pnb->hIcon, 16, 16, 0, NULL, DI_NORMAL);
            x += 22;
        }
        for (INT i = 0; i < pnb->cCrumbs; i++)
        {
            SIZE size;
            int len = lstrlenW(pnb->szCrumb[i]);
            GetTextExtentPoint32W(hdc, pnb->szCrumb[i], len, &size);
            SetRect(&pnb->rcCrumb[i], x - 4, pnb->rcAddress.top + 3, x + size.cx + 4, pnb->rcAddress.bottom - 3);
            if (pnb->rcCrumb[i].right > pnb->rcAddress.right - 8)
                pnb->rcCrumb[i].right = pnb->rcAddress.right - 8;
            if (pnb->iHot == NBH_CRUMB0 + i)
                NbRound(hdc, &pnb->rcCrumb[i], 10, NB_HOT, NB_HOT);
            SetTextColor(hdc, NB_TEXT);
            r = pnb->rcCrumb[i];
            DrawTextW(hdc, pnb->szCrumb[i], len, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            x = pnb->rcCrumb[i].right + 4;
            if (i + 1 < pnb->cCrumbs)
            {
                NbChevron(hdc, x + 3, cy, NB_DIM, FALSE);
                x += 14;
            }
            if (x > pnb->rcAddress.right - 20)
                break;
        }
    }

    //# Search field: the edit lives on top, the frame and glyph are ours
    NbRound(hdc, &pnb->rcSearch, 28, NB_FIELD, NB_FIELDEDGE);
    r = pnb->rcSearch; r.right = r.left + 28;
    NbGlyph(hdc, &r, NBH_SEARCH, NB_DIM);

    //# Command row
    if (pnb->iHot == NBH_ORGANIZE)
        NbRound(hdc, &pnb->rcOrganize, 26, NB_HOT, NB_HOT);
    SetTextColor(hdc, NB_TEXT);
    r = pnb->rcOrganize; r.right -= 16;
    NbStr(IDS_NOCT_ORGANIZE, sz, _countof(sz));
    DrawTextW(hdc, sz, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    NbChevron(hdc, pnb->rcOrganize.right - 16, (r.top + r.bottom) / 2, NB_TEXT, TRUE);

    if (NbFoldersShown(pnb))
        NbRound(hdc, &pnb->rcFolders, 26, NB_ON, NB_ON);
    else if (pnb->iHot == NBH_FOLDERS)
        NbRound(hdc, &pnb->rcFolders, 26, NB_HOT, NB_HOT);
    r = pnb->rcFolders; r.right = r.left + 26;
    NbGlyph(hdc, &r, NBH_FOLDERS, NB_TEXT);
    r = pnb->rcFolders; r.left += 22;
    SelectObject(hdc, pnb->hFontBold);
    NbStr(IDS_NOCT_FOLDERS, sz, _countof(sz));
    DrawTextW(hdc, sz, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(hdc, pnb->hFont);

    if (pnb->iHot == NBH_COPY)
        NbRound(hdc, &pnb->rcCopy, 26, NB_HOT, NB_HOT);
    NbGlyph(hdc, &pnb->rcCopy, NBH_COPY, NB_TEXT);
    if (pnb->iHot == NBH_DELETE)
        NbRound(hdc, &pnb->rcDelete, 26, NB_HOT, NB_HOT);
    NbGlyph(hdc, &pnb->rcDelete, NBH_DELETE, NB_TEXT);
    if (pnb->iHot == NBH_VIEW)
        NbRound(hdc, &pnb->rcView, 26, NB_HOT, NB_HOT);
    r = pnb->rcView; r.right -= 14;
    NbGlyph(hdc, &r, NBH_VIEW, NB_TEXT);
    NbChevron(hdc, pnb->rcView.right - 12, (r.top + r.bottom) / 2, NB_TEXT, TRUE);

    SelectObject(hdc, of);
    BitBlt(hdcWnd, 0, 0, rc.right, rc.bottom, hdc, 0, 0, SRCCOPY);
    SelectObject(hdc, hbmOld);
    DeleteObject(hbm);
    DeleteDC(hdc);
    EndPaint(pnb->hwnd, &ps);
}

static INT NbHitTest(NOCTBAR *pnb, POINT pt)
{
    if (PtInRect(&pnb->rcBack, pt)) return NBH_BACK;
    if (PtInRect(&pnb->rcForward, pt)) return NBH_FORWARD;
    if (PtInRect(&pnb->rcUp, pt)) return NBH_UP;
    for (INT i = 0; i < pnb->cCrumbs; i++)
        if (PtInRect(&pnb->rcCrumb[i], pt)) return NBH_CRUMB0 + i;
    if (PtInRect(&pnb->rcAddress, pt)) return NBH_ADDRESS;
    if (PtInRect(&pnb->rcOrganize, pt)) return NBH_ORGANIZE;
    if (PtInRect(&pnb->rcFolders, pt)) return NBH_FOLDERS;
    if (PtInRect(&pnb->rcCopy, pt)) return NBH_COPY;
    if (PtInRect(&pnb->rcDelete, pt)) return NBH_DELETE;
    if (PtInRect(&pnb->rcView, pt)) return NBH_VIEW;
    return NBH_NONE;
}

static HWND NbShellViewWindow(NOCTBAR *pnb)
{
    CComPtr<IShellBrowser> browser;
    CComPtr<IShellView> view;
    HWND hwnd = NULL;

    if (SUCCEEDED(IUnknown_QueryService(pnb->site, SID_SShellBrowser, IID_PPV_ARG(IShellBrowser, &browser))) &&
        SUCCEEDED(browser->QueryActiveShellView(&view)))
    {
        view->GetWindow(&hwnd);
    }
    return hwnd;
}

static void NbViewCommand(NOCTBAR *pnb, UINT id)
{
    HWND hwnd = NbShellViewWindow(pnb);
    if (hwnd)
        ::SendMessageW(hwnd, WM_COMMAND, MAKEWPARAM(id, 0), 0);
}

static UINT NbPopup(NOCTBAR *pnb, const RECT *prc, const UINT *aid, const UINT *aids, INT c)
{
    HMENU hMenu = CreatePopupMenu();
    WCHAR sz[64];
    RECT r = *prc;
    UINT uCmd;

    for (INT i = 0; i < c; i++)
    {
        if (!aid[i])
        {
            AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
            continue;
        }
        NbStr(aids[i], sz, _countof(sz));
        AppendMenuW(hMenu, MF_STRING, aid[i], sz);
    }
    MapWindowPoints(pnb->hwnd, NULL, (LPPOINT)&r, 2);
    uCmd = TrackPopupMenuEx(hMenu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD, r.left, r.bottom + 2, pnb->hwnd, NULL);
    DestroyMenu(hMenu);
    return uCmd;
}

static void NbClick(NOCTBAR *pnb, INT iHit)
{
    CComPtr<IWebBrowser> web;
    CComPtr<IShellBrowser> browser;

    switch (iHit)
    {
        case NBH_BACK:
        case NBH_FORWARD:
            if (SUCCEEDED(IUnknown_QueryService(pnb->site, SID_SShellBrowser, IID_PPV_ARG(IWebBrowser, &web))))
            {
                if (iHit == NBH_BACK && pnb->bBack) web->GoBack();
                if (iHit == NBH_FORWARD && pnb->bForward) web->GoForward();
            }
            break;
        case NBH_UP:
            IUnknown_Exec(pnb->site, CGID_ShellBrowser, IDM_GOTO_UPONELEVEL, 0, NULL, NULL);
            break;
        case NBH_FOLDERS:
            IUnknown_Exec(pnb->site, CGID_Explorer, 0x23, 0, NULL, NULL);
            InvalidateRect(pnb->hwnd, NULL, FALSE);
            break;
        case NBH_COPY:
            NbViewCommand(pnb, FCIDM_SHVIEW_COPY);
            break;
        case NBH_DELETE:
            NbViewCommand(pnb, FCIDM_SHVIEW_DELETE);
            break;
        case NBH_ORGANIZE:
        {
            static const UINT aid[] = { FCIDM_SHVIEW_CUT, FCIDM_SHVIEW_COPY, FCIDM_SHVIEW_INSERT, 0,
                                        FCIDM_SHVIEW_SELECTALL, 0, FCIDM_SHVIEW_DELETE, FCIDM_SHVIEW_RENAME, 0,
                                        FCIDM_SHVIEW_PROPERTIES };
            static const UINT aids[] = { IDS_NOCT_CUT, IDS_NOCT_COPY, IDS_NOCT_PASTE, 0,
                                         IDS_NOCT_SELECTALL, 0, IDS_NOCT_DELETE, IDS_NOCT_RENAME, 0,
                                         IDS_NOCT_PROPERTIES };
            UINT id = NbPopup(pnb, &pnb->rcOrganize, aid, aids, _countof(aid));
            if (id)
                NbViewCommand(pnb, id);
            break;
        }
        case NBH_VIEW:
        {
            static const UINT aid[] = { FCIDM_SHVIEW_BIGICON, FCIDM_SHVIEW_SMALLICON,
                                        FCIDM_SHVIEW_LISTVIEW, FCIDM_SHVIEW_REPORTVIEW };
            static const UINT aids[] = { IDS_NOCT_VIEWLARGE, IDS_NOCT_VIEWSMALL,
                                         IDS_NOCT_VIEWLIST, IDS_NOCT_VIEWDETAILS };
            UINT id = NbPopup(pnb, &pnb->rcView, aid, aids, _countof(aid));
            if (id)
                NbViewCommand(pnb, id);
            break;
        }
        default:
            if (iHit >= NBH_CRUMB0 && iHit < NBH_CRUMB0 + pnb->cCrumbs &&
                iHit != NBH_CRUMB0 + pnb->cCrumbs - 1 &&
                SUCCEEDED(IUnknown_QueryService(pnb->site, SID_SShellBrowser, IID_PPV_ARG(IShellBrowser, &browser))))
            {
                browser->BrowseObject(pnb->apidl[iHit - NBH_CRUMB0], SBSP_SAMEBROWSER | SBSP_ABSOLUTE);
            }
            break;
    }
}

static LRESULT CALLBACK NbSearchProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    WNDPROC pfnOld = (WNDPROC)GetPropW(hwnd, L"NbOld");
    if (msg == WM_KEYDOWN && wParam == VK_RETURN)
    {
        NOCTBAR *pnb = (NOCTBAR *)GetWindowLongPtrW(GetParent(hwnd), GWLP_USERDATA);
        //# Opens the search pane with what was typed
        if (pnb)
            IUnknown_Exec(pnb->site, CGID_Explorer, 0x1c, 1, NULL, NULL);
        return 0;
    }
    if (msg == WM_CHAR && wParam == VK_RETURN)
        return 0;
    return CallWindowProcW(pfnOld, hwnd, msg, wParam, lParam);
}

static LRESULT CALLBACK NbWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    NOCTBAR *pnb = (NOCTBAR *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg)
    {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (pnb) NbPaint(pnb);
            return 0;
        case WM_SIZE:
            if (pnb)
            {
                NbLayout(pnb);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_MOUSEMOVE:
            if (pnb)
            {
                POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                INT iHot = NbHitTest(pnb, pt);
                if (iHot != pnb->iHot)
                {
                    TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
                    TrackMouseEvent(&tme);
                    pnb->iHot = iHot;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            return 0;
        case WM_MOUSELEAVE:
            if (pnb && pnb->iHot)
            {
                pnb->iHot = NBH_NONE;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN:
            if (pnb)
            {
                POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                pnb->iDown = NbHitTest(pnb, pt);
                if (pnb->iDown == NBH_ORGANIZE || pnb->iDown == NBH_VIEW)
                {
                    NbClick(pnb, pnb->iDown);
                    pnb->iDown = NBH_NONE;
                }
                else if (pnb->iDown)
                    SetCapture(hwnd);
            }
            return 0;
        case WM_LBUTTONUP:
            if (pnb && pnb->iDown)
            {
                POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                INT iDown = pnb->iDown;
                pnb->iDown = NBH_NONE;
                ReleaseCapture();
                if (NbHitTest(pnb, pt) == iDown)
                    NbClick(pnb, iDown);
            }
            return 0;
        case WM_CTLCOLOREDIT:
        {
            static HBRUSH hbrField;
            if (!hbrField) hbrField = CreateSolidBrush(NB_FIELD);
            SetTextColor((HDC)wParam, NB_TEXT);
            SetBkColor((HDC)wParam, NB_FIELD);
            return (LRESULT)hbrField;
        }
        case WM_NCDESTROY:
            if (pnb)
            {
                NbFreeCrumbs(pnb);
                DeleteObject(pnb->hFont);
                DeleteObject(pnb->hFontBold);
                delete pnb;
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

HWND NoctBar_Create(HWND hwndParent, IUnknown *pSite)
{
    WNDCLASSW wc = { 0 };
    NOCTBAR *pnb;
    WCHAR sz[64];

    wc.lpfnWndProc = NbWndProc;
    wc.hInstance = _AtlBaseModule.GetModuleInstance();
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = szNoctBarClass;
    RegisterClassW(&wc);

    pnb = new NOCTBAR();
    if (!pnb)
        return NULL;
    pnb->site = pSite;
    pnb->hFont = NbFont(FALSE);
    pnb->hFontBold = NbFont(TRUE);

    pnb->hwnd = CreateWindowExW(0, szNoctBarClass, NULL, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                                0, 0, 100, NOCTBAR_HEIGHT, hwndParent, NULL, wc.hInstance, NULL);
    if (!pnb->hwnd)
    {
        delete pnb;
        return NULL;
    }
    SetWindowLongPtrW(pnb->hwnd, GWLP_USERDATA, (LONG_PTR)pnb);

    pnb->hwndSearch = CreateWindowExW(0, WC_EDITW, NULL, WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                      0, 0, 10, 10, pnb->hwnd, NULL, wc.hInstance, NULL);
    if (pnb->hwndSearch)
    {
        SendMessageW(pnb->hwndSearch, WM_SETFONT, (WPARAM)pnb->hFont, FALSE);
        NbStr(IDS_NOCT_SEARCH, sz, _countof(sz));
        SendMessageW(pnb->hwndSearch, EM_SETCUEBANNER, TRUE, (LPARAM)sz);
        SetPropW(pnb->hwndSearch, L"NbOld",
                 (HANDLE)SetWindowLongPtrW(pnb->hwndSearch, GWLP_WNDPROC, (LONG_PTR)NbSearchProc));
    }

    NbLoadCrumbs(pnb);
    NbLayout(pnb);
    return pnb->hwnd;
}

VOID NoctBar_Navigated(HWND hwnd)
{
    NOCTBAR *pnb = (NOCTBAR *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!pnb)
        return;
    NbLoadCrumbs(pnb);
    InvalidateRect(hwnd, NULL, FALSE);
}

VOID NoctBar_SetNavState(HWND hwnd, BOOL bForwardButton, BOOL bEnabled)
{
    NOCTBAR *pnb = (NOCTBAR *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!pnb)
        return;
    if (bForwardButton)
        pnb->bForward = bEnabled;
    else
        pnb->bBack = bEnabled;
    InvalidateRect(hwnd, NULL, FALSE);
}
