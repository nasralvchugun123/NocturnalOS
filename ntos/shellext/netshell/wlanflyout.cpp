/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Wi-Fi panel
 * FILE:        dll/shellext/netshell/wlanflyout.cpp
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#ifndef WLANFLY_TEST
#include "precomp.h"

#include <winioctl.h>
#include <ntddndis.h>
#include <drivers/ndisuio/nuiouser.h>
#include <nocwlan.h>
#else
#include "wlanfly_test.h"
#endif

#define FLY_W           360
#define FLY_H           470
#define ROW_H           44
#define IDC_FLY_LIST    100
#define IDC_FLY_PASS    101
#define IDC_FLY_CONNECT 102
#define IDC_FLY_REFRESH 103
#define IDC_FLY_SHOW    104
#define FLY_TIMER       1

typedef struct _FLY_NET
{
    NOCWLAN_BSS Bss;
    BOOL Current;
} FLY_NET;

typedef struct _FLY
{
    HWND hwnd, hList, hPassLabel, hPass, hShow, hConnect, hRefresh, hHint;
    HANDLE hDev;
    HFONT hFont, hBold, hTitle;
    NOCWLAN_STATUS Status;
    FLY_NET Nets[NOCWLAN_MAX_BSS];
    int NumNets;
    BYTE SelBssid[6];
    BOOL HaveSel;
    BOOL Russian;
    DWORD OpenTick;
} FLY;

static FLY *g_Fly;

/* ---------------------------------------------------------------- strings */

enum
{
    S_TITLE, S_SEARCHING, S_NOT_CONNECTED, S_CONNECTED_TO, S_CONNECTING, S_HANDSHAKE, S_FAILED,
    S_SECURED, S_OPEN, S_UNSUPPORTED, S_PASSWORD, S_CONNECT, S_DISCONNECT, S_REFRESH, S_SHOW,
    S_HINT_PICK, S_HINT_PASS, S_HINT_OPEN, S_HINT_UNSUPPORTED, S_HINT_SHORT, S_NO_ADAPTER, S_HINT_CONNECTED,
    S_COUNT
};

static const WCHAR *const StrEn[S_COUNT] =
{
    L"Wi-Fi", L"Searching for networks\x2026", L"Not connected", L"Connected to %s", L"Connecting to %s\x2026",
    L"Checking the password for %s\x2026", L"Could not connect: %s",
    L"Secured (WPA2)", L"Open, no password", L"Security not supported yet", L"Password", L"Connect",
    L"Disconnect", L"Refresh", L"Show",
    L"Pick a network from the list.",
    L"Type the network password and press Connect.",
    L"Open network, no password needed.",
    L"This network needs WPA3, Enterprise or WEP. The driver only does WPA2 so far.",
    L"The password is 8 to 63 characters long.",
    L"The Wi-Fi adapter does not answer.",
    L"You are online through this network.",
};

static const WCHAR *const StrRu[S_COUNT] =
{
    L"Wi-Fi", L"\x0418\x0449\x0443 \x0441\x0435\x0442\x0438\x2026", L"\x041D\x0435 \x043F\x043E\x0434\x043A\x043B\x044E\x0447\x0435\x043D\x043E",
    L"\x041F\x043E\x0434\x043A\x043B\x044E\x0447\x0435\x043D\x043E \x043A %s",
    L"\x041F\x043E\x0434\x043A\x043B\x044E\x0447\x0430\x044E\x0441\x044C \x043A %s\x2026",
    L"\x041F\x0440\x043E\x0432\x0435\x0440\x044F\x044E \x043F\x0430\x0440\x043E\x043B\x044C \x0434\x043B\x044F %s\x2026",
    L"\x041D\x0435 \x0443\x0434\x0430\x043B\x043E\x0441\x044C \x043F\x043E\x0434\x043A\x043B\x044E\x0447\x0438\x0442\x044C\x0441\x044F: %s",
    L"\x0417\x0430\x0449\x0438\x0449\x0435\x043D\x0430 (WPA2)", L"\x041E\x0442\x043A\x0440\x044B\x0442\x0430\x044F, \x0431\x0435\x0437 \x043F\x0430\x0440\x043E\x043B\x044F",
    L"\x0417\x0430\x0449\x0438\x0442\x0430 \x043F\x043E\x043A\x0430 \x043D\x0435 \x043F\x043E\x0434\x0434\x0435\x0440\x0436\x0438\x0432\x0430\x0435\x0442\x0441\x044F",
    L"\x041F\x0430\x0440\x043E\x043B\x044C", L"\x041F\x043E\x0434\x043A\x043B\x044E\x0447\x0438\x0442\x044C\x0441\x044F",
    L"\x041E\x0442\x043A\x043B\x044E\x0447\x0438\x0442\x044C\x0441\x044F", L"\x041E\x0431\x043D\x043E\x0432\x0438\x0442\x044C",
    L"\x041F\x043E\x043A\x0430\x0437\x0430\x0442\x044C",
    L"\x0412\x044B\x0431\x0435\x0440\x0438\x0442\x0435 \x0441\x0435\x0442\x044C \x0432 \x0441\x043F\x0438\x0441\x043A\x0435.",
    L"\x0412\x0432\x0435\x0434\x0438\x0442\x0435 \x043F\x0430\x0440\x043E\x043B\x044C \x0441\x0435\x0442\x0438 \x0438 \x043D\x0430\x0436\x043C\x0438\x0442\x0435 \x00AB\x041F\x043E\x0434\x043A\x043B\x044E\x0447\x0438\x0442\x044C\x0441\x044F\x00BB.",
    L"\x041E\x0442\x043A\x0440\x044B\x0442\x0430\x044F \x0441\x0435\x0442\x044C, \x043F\x0430\x0440\x043E\x043B\x044C \x043D\x0435 \x043D\x0443\x0436\x0435\x043D.",
    L"\x042D\x0442\x0430 \x0441\x0435\x0442\x044C \x0442\x0440\x0435\x0431\x0443\x0435\x0442 WPA3, Enterprise \x0438\x043B\x0438 WEP. \x0414\x0440\x0430\x0439\x0432\x0435\x0440 \x043F\x043E\x043A\x0430 \x0443\x043C\x0435\x0435\x0442 \x0442\x043E\x043B\x044C\x043A\x043E WPA2.",
    L"\x0412 \x043F\x0430\x0440\x043E\x043B\x0435 \x043E\x0442 8 \x0434\x043E 63 \x0441\x0438\x043C\x0432\x043E\x043B\x043E\x0432.",
    L"Wi-Fi \x0430\x0434\x0430\x043F\x0442\x0435\x0440 \x043D\x0435 \x043E\x0442\x0432\x0435\x0447\x0430\x0435\x0442.",
    L"\x0418\x043D\x0442\x0435\x0440\x043D\x0435\x0442 \x0438\x0434\x0451\x0442 \x0447\x0435\x0440\x0435\x0437 \x044D\x0442\x0443 \x0441\x0435\x0442\x044C.",
};

static const WCHAR *Str(FLY *f, int id)
{
    return (f->Russian ? StrRu : StrEn)[id];
}

/* ---------------------------------------------------------------- NDISUIO */

#ifndef WLANFLY_TEST
static BOOL OidQuery(HANDLE h, ULONG oid, PVOID buf, ULONG len, PULONG got)
{
    ULONG size = FIELD_OFFSET(NDISUIO_QUERY_OID, Data) + len, ret = 0;
    PNDISUIO_QUERY_OID q = (PNDISUIO_QUERY_OID)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
    BOOL ok;

    if (!q)
        return FALSE;
    q->Oid = oid;
    ok = DeviceIoControl(h, IOCTL_NDISUIO_QUERY_OID_VALUE, q, size, q, size, &ret, NULL);
    if (ok) {
        ULONG n = ret > FIELD_OFFSET(NDISUIO_QUERY_OID, Data) ? ret - FIELD_OFFSET(NDISUIO_QUERY_OID, Data) : 0;

        CopyMemory(buf, q->Data, min(n, len));
        if (got)
            *got = min(n, len);
    }
    HeapFree(GetProcessHeap(), 0, q);
    return ok;
}

static BOOL OidSet(HANDLE h, ULONG oid, const VOID *buf, ULONG len)
{
    ULONG size = FIELD_OFFSET(NDISUIO_SET_OID, Data) + max(len, sizeof(ULONG)), ret;
    PNDISUIO_SET_OID s = (PNDISUIO_SET_OID)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
    BOOL ok;

    if (!s)
        return FALSE;
    s->Oid = oid;
    if (len)
        CopyMemory(s->Data, buf, len);
    ok = DeviceIoControl(h, IOCTL_NDISUIO_SET_OID_VALUE, s, FIELD_OFFSET(NDISUIO_SET_OID, Data) + len, NULL, 0, &ret, NULL);
    HeapFree(GetProcessHeap(), 0, s);
    return ok;
}

/* opens the NDISUIO binding whose device name carries this GUID and checks it is Wi-Fi */
static HANDLE OpenWlanByGuid(const WCHAR *guid)
{
    ULONG size = sizeof(NDISUIO_QUERY_BINDING) + 1024 * sizeof(WCHAR), ret, index;
    PNDISUIO_QUERY_BINDING b;
    HANDLE h = INVALID_HANDLE_VALUE;

    b = (PNDISUIO_QUERY_BINDING)HeapAlloc(GetProcessHeap(), 0, size);
    if (!b)
        return INVALID_HANDLE_VALUE;

    for (index = 0; index < 16; index++) {
        WCHAR *name;
        ULONG medium = 0;

        h = CreateFileW(NDISUIO_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE)
            break;
        DeviceIoControl(h, IOCTL_NDISUIO_BIND_WAIT, NULL, 0, NULL, 0, &ret, NULL);

        ZeroMemory(b, size);
        b->BindingIndex = index;
        if (!DeviceIoControl(h, IOCTL_NDISUIO_QUERY_BINDING, b, size, b, size, &ret, NULL)) {
            CloseHandle(h);
            h = INVALID_HANDLE_VALUE;
            break;
        }
        name = (WCHAR *)((PUCHAR)b + b->DeviceNameOffset);
        if (StrStrIW(name, guid) &&
            DeviceIoControl(h, IOCTL_NDISUIO_OPEN_DEVICE, name, b->DeviceNameLength, NULL, 0, &ret, NULL) &&
            OidQuery(h, OID_GEN_PHYSICAL_MEDIUM, &medium, sizeof(medium), NULL) &&
            medium == NdisPhysicalMediumWirelessLan)
            break;
        CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
    }
    HeapFree(GetProcessHeap(), 0, b);
    return h;
}
#endif

/* ---------------------------------------------------------------- state */

static int Bars(int rssi)
{
    return rssi >= -55 ? 4 : rssi >= -65 ? 3 : rssi >= -75 ? 2 : rssi >= -85 ? 1 : 0;
}

static void SsidText(const BYTE *ssid, int len, WCHAR *out, int cch)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, (LPCSTR)ssid, len, out, cch - 1);

    if (n <= 0)
        n = MultiByteToWideChar(CP_ACP, 0, (LPCSTR)ssid, len, out, cch - 1);
    out[max(n, 0)] = 0;
}

static FLY_NET *SelectedNet(FLY *f)
{
    int i;

    if (!f->HaveSel)
        return NULL;
    for (i = 0; i < f->NumNets; i++)
        if (!memcmp(f->Nets[i].Bss.Bssid, f->SelBssid, 6))
            return &f->Nets[i];
    return NULL;
}

static int __cdecl NetCmp(const void *a, const void *b)
{
    const FLY_NET *x = (const FLY_NET *)a, *y = (const FLY_NET *)b;

    if (x->Current != y->Current)
        return y->Current - x->Current;
    return y->Bss.Rssi - x->Bss.Rssi;
}

static void Refresh(FLY *f)
{
    ULONG size = FIELD_OFFSET(NOCWLAN_BSS_LIST, Bss) + NOCWLAN_MAX_BSS * sizeof(NOCWLAN_BSS), got = 0;
    NOCWLAN_BSS_LIST *list = (NOCWLAN_BSS_LIST *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
    BOOL connected;
    int i, j, top;

    if (!list)
        return;
    ZeroMemory(&f->Status, sizeof(f->Status));
    if (!OidQuery(f->hDev, OID_NOCWLAN_STATUS, &f->Status, sizeof(f->Status), NULL))
        f->Status.State = -1;
    connected = f->Status.State == NOCWLAN_STATE_CONNECTED || f->Status.State == NOCWLAN_STATE_HANDSHAKE ||
                f->Status.State == NOCWLAN_STATE_JOINING;

    f->NumNets = 0;
    if (OidQuery(f->hDev, OID_NOCWLAN_BSS_LIST, list, size, &got) && got >= FIELD_OFFSET(NOCWLAN_BSS_LIST, Bss)) {
        for (i = 0; i < (int)list->Count && i < NOCWLAN_MAX_BSS; i++) {
            NOCWLAN_BSS *b = &list->Bss[i];
            BOOL cur = connected && f->Status.SsidLen == b->SsidLen && !memcmp(f->Status.Ssid, b->Ssid, b->SsidLen);

            if (!b->SsidLen || b->Ssid[0] == 0)
                continue;
            /* one row per network name, the strongest access point wins */
            for (j = 0; j < f->NumNets; j++)
                if (f->Nets[j].Bss.SsidLen == b->SsidLen && !memcmp(f->Nets[j].Bss.Ssid, b->Ssid, b->SsidLen))
                    break;
            if (j == f->NumNets) {
                f->Nets[f->NumNets].Bss = *b;
                f->Nets[f->NumNets].Current = cur;
                f->NumNets++;
            } else if (b->Rssi > f->Nets[j].Bss.Rssi) {
                f->Nets[j].Bss = *b;
                f->Nets[j].Current |= cur;
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, list);
    qsort(f->Nets, f->NumNets, sizeof(FLY_NET), NetCmp);

    top = (int)SendMessageW(f->hList, LB_GETTOPINDEX, 0, 0);
    SendMessageW(f->hList, WM_SETREDRAW, FALSE, 0);
    SendMessageW(f->hList, LB_RESETCONTENT, 0, 0);
    for (i = 0; i < f->NumNets; i++) {
        SendMessageW(f->hList, LB_ADDSTRING, 0, (LPARAM)i);
        if (f->HaveSel && !memcmp(f->Nets[i].Bss.Bssid, f->SelBssid, 6))
            SendMessageW(f->hList, LB_SETCURSEL, i, 0);
    }
    SendMessageW(f->hList, LB_SETTOPINDEX, top, 0);
    SendMessageW(f->hList, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(f->hList, NULL, TRUE);
}

static void UpdateControls(FLY *f)
{
    FLY_NET *n = SelectedNet(f);
    BOOL needPass = n && !n->Current && n->Bss.Privacy && n->Bss.Wpa2Psk;
    BOOL unsupported = n && !n->Current && n->Bss.Privacy && !n->Bss.Wpa2Psk;
    const WCHAR *hint;

    ShowWindow(f->hPassLabel, needPass ? SW_SHOW : SW_HIDE);
    ShowWindow(f->hPass, needPass ? SW_SHOW : SW_HIDE);
    ShowWindow(f->hShow, needPass ? SW_SHOW : SW_HIDE);
    SetWindowTextW(f->hConnect, Str(f, n && n->Current ? S_DISCONNECT : S_CONNECT));
    EnableWindow(f->hConnect, n && !unsupported);

    if (!n)
        hint = Str(f, S_HINT_PICK);
    else if (n->Current)
        hint = Str(f, S_HINT_CONNECTED);
    else if (unsupported)
        hint = Str(f, S_HINT_UNSUPPORTED);
    else if (needPass)
        hint = Str(f, S_HINT_PASS);
    else
        hint = Str(f, S_HINT_OPEN);
    SetWindowTextW(f->hHint, hint);
}

static void Connect(FLY *f)
{
    FLY_NET *n = SelectedNet(f);
    NOCWLAN_CONNECT c;

    if (!n)
        return;
    if (n->Current) {
        OidSet(f->hDev, OID_NOCWLAN_DISCONNECT, NULL, 0);
        return;
    }

    ZeroMemory(&c, sizeof(c));
    c.SsidLen = n->Bss.SsidLen;
    CopyMemory(c.Ssid, n->Bss.Ssid, c.SsidLen);
    c.Auth = n->Bss.Privacy ? NOCWLAN_AUTH_WPA2PSK : NOCWLAN_AUTH_OPEN;
    if (c.Auth == NOCWLAN_AUTH_WPA2PSK) {
        WCHAR pass[80];
        int len = GetWindowTextW(f->hPass, pass, ARRAYSIZE(pass));

        WideCharToMultiByte(CP_UTF8, 0, pass, -1, c.Passphrase, sizeof(c.Passphrase), NULL, NULL);
        SecureZeroMemory(pass, sizeof(pass));
        if (len < 8 || strlen(c.Passphrase) > 64) {
            SetWindowTextW(f->hHint, Str(f, S_HINT_SHORT));
            SetFocus(f->hPass);
            return;
        }
    }
    OidSet(f->hDev, OID_NOCWLAN_CONNECT, &c, sizeof(c));
    SecureZeroMemory(&c, sizeof(c));
}

/* ---------------------------------------------------------------- painting */

static void DrawBars(HDC hdc, int x, int y, int bars, COLORREF on, COLORREF off)
{
    int i;

    for (i = 0; i < 4; i++) {
        RECT r = { x + i * 6, y + 14 - (i + 1) * 4, x + i * 6 + 4, y + 14 };
        HBRUSH br = CreateSolidBrush(i < bars ? on : off);

        FillRect(hdc, &r, br);
        DeleteObject(br);
    }
}

static void DrawItem(FLY *f, DRAWITEMSTRUCT *di)
{
    BOOL sel = (di->itemState & ODS_SELECTED) != 0;
    COLORREF bg = sel ? GetSysColor(COLOR_HIGHLIGHT) : GetSysColor(COLOR_WINDOW);
    COLORREF fg = sel ? GetSysColor(COLOR_HIGHLIGHTTEXT) : GetSysColor(COLOR_WINDOWTEXT);
    COLORREF dim = sel ? GetSysColor(COLOR_HIGHLIGHTTEXT) : GetSysColor(COLOR_GRAYTEXT);
    HBRUSH br = CreateSolidBrush(bg);
    WCHAR name[40];
    const WCHAR *sub;
    RECT r = di->rcItem;
    FLY_NET *n;

    FillRect(di->hDC, &r, br);
    DeleteObject(br);
    if (di->itemID == (UINT)-1 || (int)di->itemID >= f->NumNets)
        return;
    n = &f->Nets[di->itemID];

    SetBkMode(di->hDC, TRANSPARENT);
    SsidText(n->Bss.Ssid, n->Bss.SsidLen, name, ARRAYSIZE(name));
    SelectObject(di->hDC, n->Current ? f->hBold : f->hFont);
    SetTextColor(di->hDC, fg);
    r.left += 12;
    r.top += 5;
    r.right -= 44;
    DrawTextW(di->hDC, name, -1, &r, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    sub = n->Current ? (f->Status.State == NOCWLAN_STATE_CONNECTED ? L"\x2713" : L"\x2026") : NULL;
    SelectObject(di->hDC, f->hFont);
    SetTextColor(di->hDC, dim);
    r.top += 18;
    {
        WCHAR line[96];

        StringCchPrintfW(line, ARRAYSIZE(line), L"%s%s%s",
                         sub ? sub : L"", sub ? L"  " : L"",
                         Str(f, !n->Bss.Privacy ? S_OPEN : n->Bss.Wpa2Psk ? S_SECURED : S_UNSUPPORTED));
        DrawTextW(di->hDC, line, -1, &r, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    DrawBars(di->hDC, di->rcItem.right - 36, di->rcItem.top + 14, Bars(n->Bss.Rssi), fg,
             sel ? GetSysColor(COLOR_HIGHLIGHT) ^ 0x404040 : GetSysColor(COLOR_3DLIGHT));
}

/* the driver reports in English, the common cases get a translation */
static void ReasonText(FLY *f, const char *reason, WCHAR *out, int cch)
{
    static const struct { const char *en; const WCHAR *ru; } map[] =
    {
        { "wrong password", L"\x043D\x0435\x0432\x0435\x0440\x043D\x044B\x0439 \x043F\x0430\x0440\x043E\x043B\x044C" },
        { "network not found", L"\x0441\x0435\x0442\x044C \x043D\x0435 \x043D\x0430\x0439\x0434\x0435\x043D\x0430" },
        { "no answer", L"\x0441\x0435\x0442\x044C \x043D\x0435 \x043E\x0442\x0432\x0435\x0447\x0430\x0435\x0442" },
        { "authentication refused", L"\x0441\x0435\x0442\x044C \x043E\x0442\x043A\x0430\x0437\x0430\x043B\x0430" },
        { "association refused", L"\x0441\x0435\x0442\x044C \x043E\x0442\x043A\x0430\x0437\x0430\x043B\x0430" },
        { "went out of range", L"\x0441\x0435\x0442\x044C \x043F\x0440\x043E\x043F\x0430\x043B\x0430" },
        { "lost the beacons", L"\x0441\x0435\x0442\x044C \x043F\x0440\x043E\x043F\x0430\x043B\x0430" },
        { "dropped the connection", L"\x0441\x0435\x0442\x044C \x0440\x0430\x0437\x043E\x0440\x0432\x0430\x043B\x0430 \x0441\x043E\x0435\x0434\x0438\x043D\x0435\x043D\x0438\x0435" },
        { "never started the WPA2", L"\x0441\x0435\x0442\x044C \x043D\x0435 \x043D\x0430\x0447\x0430\x043B\x0430 \x043F\x0440\x043E\x0432\x0435\x0440\x043A\x0443 \x043F\x0430\x0440\x043E\x043B\x044F" },
        { "8 to 63", L"\x043F\x0430\x0440\x043E\x043B\x044C \x0434\x043E\x043B\x0436\x0435\x043D \x0431\x044B\x0442\x044C 8-63 \x0441\x0438\x043C\x0432\x043E\x043B\x0430" },
    };
    int i;

    if (f->Russian) {
        for (i = 0; i < (int)ARRAYSIZE(map); i++) {
            if (strstr(reason, map[i].en)) {
                StringCchCopyW(out, cch, map[i].ru);
                return;
            }
        }
    }
    MultiByteToWideChar(CP_ACP, 0, reason, -1, out, cch);
    out[cch - 1] = 0;
}

static void PaintHeader(FLY *f, HDC hdc)
{
    WCHAR ssid[40], line[160];
    RECT r = { 14, 10, FLY_W - 14, 36 };
    const WCHAR *fmt;

    SetBkMode(hdc, TRANSPARENT);
    SelectObject(hdc, f->hTitle);
    SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
    DrawTextW(hdc, Str(f, S_TITLE), -1, &r, DT_SINGLELINE);

    SsidText(f->Status.Ssid, f->Status.SsidLen, ssid, ARRAYSIZE(ssid));
    switch (f->Status.State)
    {
        case NOCWLAN_STATE_CONNECTED: fmt = Str(f, S_CONNECTED_TO); break;
        case NOCWLAN_STATE_JOINING: fmt = Str(f, S_CONNECTING); break;
        case NOCWLAN_STATE_HANDSHAKE: fmt = Str(f, S_HANDSHAKE); break;
        case NOCWLAN_STATE_FAILED: fmt = Str(f, S_FAILED); break;
        case NOCWLAN_STATE_SCANNING: fmt = Str(f, S_SEARCHING); break;
        case -1: fmt = Str(f, S_NO_ADAPTER); break;
        default: fmt = f->NumNets ? Str(f, S_NOT_CONNECTED) : Str(f, S_SEARCHING); break;
    }
    if (f->Status.State == NOCWLAN_STATE_FAILED) {
        WCHAR reason[80];

        ReasonText(f, f->Status.Reason, reason, ARRAYSIZE(reason));
        StringCchPrintfW(line, ARRAYSIZE(line), fmt, reason);
    } else
        StringCchPrintfW(line, ARRAYSIZE(line), fmt, ssid);

    SelectObject(hdc, f->hFont);
    SetTextColor(hdc, f->Status.State == NOCWLAN_STATE_FAILED ? RGB(200, 40, 40) : GetSysColor(COLOR_GRAYTEXT));
    r.top = 40;
    r.bottom = 74;
    DrawTextW(hdc, line, -1, &r, DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS);
}

/* ---------------------------------------------------------------- window */

static void Place(HWND hwnd)
{
    RECT wa;

    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    SetWindowPos(hwnd, HWND_TOPMOST, wa.right - FLY_W - 8, wa.bottom - FLY_H - 8, FLY_W, FLY_H, SWP_SHOWWINDOW);
}

static LRESULT CALLBACK FlyProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    FLY *f = (FLY *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg)
    {
        case WM_CREATE:
        {
            HINSTANCE hi = netshell_hInstance;
            LOGFONTW lf;

            f = (FLY *)((CREATESTRUCTW *)lParam)->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)f);
            f->hwnd = hwnd;

            SystemParametersInfoW(SPI_GETICONTITLELOGFONT, sizeof(lf), &lf, 0);
            f->hFont = CreateFontIndirectW(&lf);
            lf.lfWeight = FW_BOLD;
            f->hBold = CreateFontIndirectW(&lf);
            lf.lfHeight = lf.lfHeight * 3 / 2;
            f->hTitle = CreateFontIndirectW(&lf);

            f->hList = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", NULL,
                                       WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_OWNERDRAWFIXED | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                                       10, 78, FLY_W - 22, 230, hwnd, (HMENU)IDC_FLY_LIST, hi, NULL);
            f->hHint = CreateWindowExW(0, L"STATIC", NULL, WS_CHILD | WS_VISIBLE, 12, 314, FLY_W - 26, 34,
                                       hwnd, NULL, hi, NULL);
            f->hPassLabel = CreateWindowExW(0, L"STATIC", Str(f, S_PASSWORD), WS_CHILD, 12, 354, 80, 18,
                                            hwnd, NULL, hi, NULL);
            f->hPass = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", NULL, WS_CHILD | WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
                                       12, 372, FLY_W - 110, 24, hwnd, (HMENU)IDC_FLY_PASS, hi, NULL);
            f->hShow = CreateWindowExW(0, L"BUTTON", Str(f, S_SHOW), WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX,
                                       FLY_W - 92, 374, 82, 20, hwnd, (HMENU)IDC_FLY_SHOW, hi, NULL);
            f->hRefresh = CreateWindowExW(0, L"BUTTON", Str(f, S_REFRESH), WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                          10, FLY_H - 48, 110, 30, hwnd, (HMENU)IDC_FLY_REFRESH, hi, NULL);
            f->hConnect = CreateWindowExW(0, L"BUTTON", Str(f, S_CONNECT), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                          FLY_W - 172, FLY_H - 48, 160, 30, hwnd, (HMENU)IDC_FLY_CONNECT, hi, NULL);

            SendMessageW(f->hList, WM_SETFONT, (WPARAM)f->hFont, 0);
            SendMessageW(f->hHint, WM_SETFONT, (WPARAM)f->hFont, 0);
            SendMessageW(f->hPassLabel, WM_SETFONT, (WPARAM)f->hFont, 0);
            SendMessageW(f->hPass, WM_SETFONT, (WPARAM)f->hFont, 0);
            SendMessageW(f->hShow, WM_SETFONT, (WPARAM)f->hFont, 0);
            SendMessageW(f->hRefresh, WM_SETFONT, (WPARAM)f->hFont, 0);
            SendMessageW(f->hConnect, WM_SETFONT, (WPARAM)f->hFont, 0);

            OidSet(f->hDev, OID_NOCWLAN_SCAN, NULL, 0);
            Refresh(f);
            UpdateControls(f);
            SetTimer(hwnd, FLY_TIMER, 1000, NULL);
            f->OpenTick = GetTickCount();
            return 0;
        }

        case WM_MEASUREITEM:
            ((MEASUREITEMSTRUCT *)lParam)->itemHeight = ROW_H;
            return TRUE;

        case WM_DRAWITEM:
            if (wParam == IDC_FLY_LIST)
                DrawItem(f, (DRAWITEMSTRUCT *)lParam);
            return TRUE;

        case WM_PAINT:
        {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);

            PaintHeader(f, hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_CTLCOLORSTATIC:
            SetBkMode((HDC)wParam, TRANSPARENT);
            SetTextColor((HDC)wParam, GetSysColor(COLOR_WINDOWTEXT));
            return (LRESULT)GetSysColorBrush(COLOR_WINDOW);

        case WM_TIMER:
            Refresh(f);
            UpdateControls(f);
            {
                RECT r = { 0, 0, FLY_W, 76 };
                InvalidateRect(hwnd, &r, TRUE);
            }
            /* keep the list fresh while the panel is open */
            if (GetTickCount() - f->OpenTick > 15000 && f->Status.State == NOCWLAN_STATE_IDLE) {
                OidSet(f->hDev, OID_NOCWLAN_SCAN, NULL, 0);
                f->OpenTick = GetTickCount();
            }
            return 0;

        case WM_COMMAND:
            switch (LOWORD(wParam))
            {
                case IDC_FLY_LIST:
                    if (HIWORD(wParam) == LBN_SELCHANGE) {
                        int i = (int)SendMessageW(f->hList, LB_GETCURSEL, 0, 0);

                        f->HaveSel = i >= 0 && i < f->NumNets;
                        if (f->HaveSel)
                            CopyMemory(f->SelBssid, f->Nets[i].Bss.Bssid, 6);
                        SetWindowTextW(f->hPass, L"");
                        UpdateControls(f);
                        if (IsWindowVisible(f->hPass))
                            SetFocus(f->hPass);
                    } else if (HIWORD(wParam) == LBN_DBLCLK) {
                        Connect(f);
                    }
                    break;
                case IDC_FLY_CONNECT:
                    Connect(f);
                    break;
                case IDC_FLY_REFRESH:
                    OidSet(f->hDev, OID_NOCWLAN_SCAN, NULL, 0);
                    f->OpenTick = GetTickCount();
                    break;
                case IDC_FLY_SHOW:
                    SendMessageW(f->hPass, EM_SETPASSWORDCHAR,
                                 SendMessageW(f->hShow, BM_GETCHECK, 0, 0) == BST_CHECKED ? 0 : 0x25CF, 0);
                    InvalidateRect(f->hPass, NULL, TRUE);
                    break;
                case IDOK:
                    Connect(f);
                    break;
                case IDCANCEL:
                    DestroyWindow(hwnd);
                    break;
            }
            return 0;

        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE)
                DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            KillTimer(hwnd, FLY_TIMER);
            DeleteObject(f->hFont);
            DeleteObject(f->hBold);
            DeleteObject(f->hTitle);
            CloseHandle(f->hDev);
            SecureZeroMemory(f, sizeof(*f));
            HeapFree(GetProcessHeap(), 0, f);
            g_Fly = NULL;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* the tray has no dialog manager for this window, so Enter and Esc are caught here */
static LRESULT CALLBACK KeyProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR data)
{
    if (msg == WM_KEYDOWN && wParam == VK_RETURN && g_Fly) {
        Connect(g_Fly);
        return 0;
    }
    if (msg == WM_KEYDOWN && wParam == VK_ESCAPE && g_Fly) {
        DestroyWindow(g_Fly->hwnd);
        return 0;
    }
    if (msg == WM_GETDLGCODE)
        return DefSubclassProc(hwnd, msg, wParam, lParam) | DLGC_WANTALLKEYS;
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

BOOL
ShowWlanFlyout(INetConnection *pNet)
{
    NETCON_PROPERTIES *props;
    WCHAR guid[40];
    WNDCLASSEXW wc;
    HANDLE hDev;
    FLY *f;

    if (g_Fly) {
        SetForegroundWindow(g_Fly->hwnd);
        return TRUE;
    }
    if (!pNet || FAILED(pNet->GetProperties(&props)))
        return FALSE;
    StringFromGUID2(props->guidId, guid, ARRAYSIZE(guid));
    NcFreeNetconProperties(props);

    hDev = OpenWlanByGuid(guid);
    if (hDev == INVALID_HANDLE_VALUE)
        return FALSE;

    f = (FLY *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(FLY));
    if (!f) {
        CloseHandle(hDev);
        return FALSE;
    }
    f->hDev = hDev;
    f->Russian = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN;

    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = FlyProc;
    wc.hInstance = netshell_hInstance;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.lpszClassName = L"NocturnalWlanFlyout";
    wc.style = CS_DROPSHADOW;
    RegisterClassExW(&wc);

    g_Fly = f;
    if (!CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, wc.lpszClassName, L"Wi-Fi",
                         WS_POPUP | WS_BORDER, 0, 0, FLY_W, FLY_H, NULL, NULL, netshell_hInstance, f)) {
        CloseHandle(hDev);
        HeapFree(GetProcessHeap(), 0, f);
        g_Fly = NULL;
        return FALSE;
    }
    SetWindowSubclass(f->hPass, KeyProc, 1, 0);
    SetWindowSubclass(f->hList, KeyProc, 2, 0);
    Place(f->hwnd);
    SetForegroundWindow(f->hwnd);
    SetFocus(f->hList);
    return TRUE;
}
