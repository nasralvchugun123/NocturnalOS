/*
 * PROJECT:     NocturnalOS UXEngine
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Native render backend: theme packages applied through user32 and win32k
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "uxehost.h"

#define NATIVE_ID_PREFIX    L"native."
#define NATIVE_MANIFEST     L"theme.ini"
#define NATIVE_MAX_TOKENS   32
#define NATIVE_MAX_FONTS    4

#define STOCK_VALUE         L"Stock"
#define STOCK_VERSION       1

/*
 * A package is a folder under %SystemRoot%\Resources\UXEngine\Themes with a
 * theme.ini and whatever it draws with. The ini names colour tokens once and
 * builds the system colours, metrics and fonts out of them; see GKDefault for
 * a complete one.
 *
 * Nothing goes to the registry settings of user32: the theme lives in memory
 * and the host puts it back at every logon. What the user had before the
 * first theme is kept under UXEngine\Stock, so going back to stock works even
 * after the host was restarted in between.
 */

typedef struct _NATIVE_TOKEN
{
    WCHAR szName[32];
    COLORREF cr;
} NATIVE_TOKEN, *PNATIVE_TOKEN;

typedef struct _NATIVE_THEME
{
    ULONG cTokens;
    NATIVE_TOKEN aTokens[NATIVE_MAX_TOKENS];
    ULONG flColors;                     /* bit n: system colour n is set */
    COLORREF acrColors[COLOR_MENUBAR + 1];
    NONCLIENTMETRICSW ncm;
    SHELL_FRAME_STYLE Frame;
} NATIVE_THEME, *PNATIVE_THEME;

typedef struct _STOCK_SNAPSHOT
{
    ULONG Version;
    COLORREF acrColors[COLOR_MENUBAR + 1];
    NONCLIENTMETRICSW ncm;
} STOCK_SNAPSHOT, *PSTOCK_SNAPSHOT;

/* The names theme.ini uses for the system colours, in COLOR_* order */
static const PCWSTR gapszSysColor[COLOR_MENUBAR + 1] =
{
    L"Scrollbar", L"Desktop", L"ActiveCaption", L"InactiveCaption", L"Menu",
    L"Window", L"WindowFrame", L"MenuText", L"WindowText", L"CaptionText",
    L"ActiveBorder", L"InactiveBorder", L"AppWorkspace", L"Highlight", L"HighlightText",
    L"ButtonFace", L"ButtonShadow", L"GrayText", L"ButtonText", L"InactiveCaptionText",
    L"ButtonHighlight", L"ButtonDarkShadow", L"ButtonLight", L"InfoText", L"InfoWindow",
    L"ButtonAlternateFace", L"HotTrackingColor", L"GradientActiveCaption",
    L"GradientInactiveCaption", L"MenuHilight", L"MenuBar"
};

/* Parsing */

static
BOOL
NativeParseHex(
    _In_ PCWSTR psz,
    _Out_ COLORREF *pcr)
{
    ULONG ul = 0;
    int i;

    while (*psz == L' ' || *psz == L'\t')
        psz++;
    if (*psz != L'#')
        return FALSE;
    psz++;

    for (i = 0; i < 6; i++)
    {
        WCHAR c = psz[i];
        ULONG d;

        if (c >= L'0' && c <= L'9')
            d = c - L'0';
        else if (c >= L'a' && c <= L'f')
            d = c - L'a' + 10;
        else if (c >= L'A' && c <= L'F')
            d = c - L'A' + 10;
        else
            return FALSE;
        ul = (ul << 4) | d;
    }

    *pcr = RGB((ul >> 16) & 0xFF, (ul >> 8) & 0xFF, ul & 0xFF);
    return TRUE;
}

/* "#RRGGBB", a token, or "Token / Other / 12": Token laid over Other at 12 % */
static
BOOL
NativeResolveColor(
    _In_ const NATIVE_THEME *pTheme,
    _In_ PCWSTR pszValue,
    _Out_ COLORREF *pcr)
{
    WCHAR szTop[32], szUnder[32];
    COLORREF crTop, crUnder;
    int iPercent;
    ULONG i;

    if (NativeParseHex(pszValue, pcr))
        return TRUE;

    if (swscanf(pszValue, L" %31[^ /] / %31[^ /] / %d", szTop, szUnder, &iPercent) == 3)
    {
        if (!NativeResolveColor(pTheme, szTop, &crTop) || !NativeResolveColor(pTheme, szUnder, &crUnder))
            return FALSE;

        iPercent = max(0, min(iPercent, 100));
        *pcr = RGB((GetRValue(crTop) * iPercent + GetRValue(crUnder) * (100 - iPercent) + 50) / 100,
                   (GetGValue(crTop) * iPercent + GetGValue(crUnder) * (100 - iPercent) + 50) / 100,
                   (GetBValue(crTop) * iPercent + GetBValue(crUnder) * (100 - iPercent) + 50) / 100);
        return TRUE;
    }

    if (swscanf(pszValue, L" %31s", szTop) != 1)
        return FALSE;
    for (i = 0; i < pTheme->cTokens; i++)
    {
        if (lstrcmpiW(pTheme->aTokens[i].szName, szTop) == 0)
        {
            *pcr = pTheme->aTokens[i].cr;
            return TRUE;
        }
    }
    return FALSE;
}

static
VOID
NativeLoadTokens(
    _Inout_ PNATIVE_THEME pTheme,
    _In_ PCWSTR pszManifest)
{
    static WCHAR szSection[4096];
    PCWSTR psz;

    if (!GetPrivateProfileSectionW(L"Colors", szSection, ARRAYSIZE(szSection), pszManifest))
        return;

    /* Name=#RRGGBB lines, one after the other, each NUL ended */
    for (psz = szSection; *psz && pTheme->cTokens < NATIVE_MAX_TOKENS; psz += lstrlenW(psz) + 1)
    {
        PCWSTR pszEq = wcschr(psz, L'=');
        PNATIVE_TOKEN pt = &pTheme->aTokens[pTheme->cTokens];
        size_t cch;

        if (!pszEq || pszEq == psz)
            continue;
        cch = min((size_t)(pszEq - psz), ARRAYSIZE(pt->szName) - 1);
        CopyMemory(pt->szName, psz, cch * sizeof(WCHAR));
        pt->szName[cch] = UNICODE_NULL;
        while (cch && pt->szName[cch - 1] == L' ')
            pt->szName[--cch] = UNICODE_NULL;

        if (NativeParseHex(pszEq + 1, &pt->cr))
            pTheme->cTokens++;
    }
}

static
VOID
NativeLoadSysColors(
    _Inout_ PNATIVE_THEME pTheme,
    _In_ PCWSTR pszManifest)
{
    WCHAR szValue[96];
    ULONG i;

    for (i = 0; i <= COLOR_MENUBAR; i++)
    {
        if (!GetPrivateProfileStringW(L"SystemColors", gapszSysColor[i], L"", szValue,
                                      ARRAYSIZE(szValue), pszManifest))
        {
            continue;
        }
        if (NativeResolveColor(pTheme, szValue, &pTheme->acrColors[i]))
            pTheme->flColors |= 1UL << i;
    }
}

/* Asks the font mapper rather than enumerating families: a typographic
 * family such as "Inter" is never listed under that name, but GDI selects it
 * and then reports the requested face back */
static
BOOL
NativeFontInstalled(
    _In_ PCWSTR pszFace)
{
    WCHAR szSelected[LF_FACESIZE];
    LOGFONTW lf;
    HFONT hFont;
    HGDIOBJ hOld;
    HDC hdc;
    BOOL bFound = FALSE;

    ZeroMemory(&lf, sizeof(lf));
    lf.lfHeight = -13;
    lf.lfCharSet = DEFAULT_CHARSET;
    StringCchCopyW(lf.lfFaceName, ARRAYSIZE(lf.lfFaceName), pszFace);

    hFont = CreateFontIndirectW(&lf);
    if (!hFont)
        return FALSE;

    hdc = CreateCompatibleDC(NULL);
    if (hdc)
    {
        hOld = SelectObject(hdc, hFont);
        if (GetTextFaceW(hdc, ARRAYSIZE(szSelected), szSelected))
            bFound = (lstrcmpiW(szSelected, pszFace) == 0);
        SelectObject(hdc, hOld);
        DeleteDC(hdc);
    }
    DeleteObject(hFont);
    return bFound;
}

/* "Inter, Source Sans Pro": the first face this system has */
static
BOOL
NativePickFace(
    _In_ PCWSTR pszList,
    _Out_writes_(LF_FACESIZE) PWSTR pszFace)
{
    WCHAR szList[256];
    PWSTR pszTok = szList;

    if (FAILED(StringCchCopyW(szList, ARRAYSIZE(szList), pszList)))
        return FALSE;

    while (pszTok)
    {
        PWSTR pszComma = wcschr(pszTok, L',');
        size_t cch;

        if (pszComma)
            *pszComma = UNICODE_NULL;

        while (*pszTok == L' ')
            pszTok++;
        cch = wcslen(pszTok);
        while (cch && pszTok[cch - 1] == L' ')
            pszTok[--cch] = UNICODE_NULL;

        if (cch && cch < LF_FACESIZE && NativeFontInstalled(pszTok))
        {
            StringCchCopyW(pszFace, LF_FACESIZE, pszTok);
            return TRUE;
        }

        pszTok = pszComma ? pszComma + 1 : NULL;
    }
    return FALSE;
}

/* "14, 600" or "14, 600, Inter 18pt SemiBold": pixel height, weight and,
 * for families that keep each weight under its own name, the face of that
 * weight. The face must be installed, or Face from [Fonts] is used */
static
VOID
NativeLoadFont(
    _Inout_ LOGFONTW *plf,
    _In_ PCWSTR pszFace,
    _In_ PCWSTR pszKey,
    _In_ PCWSTR pszManifest)
{
    WCHAR szValue[96], szOwnFace[LF_FACESIZE] = L"";
    int iHeight = 0, iWeight = 0;

    if (pszFace[0])
        StringCchCopyW(plf->lfFaceName, ARRAYSIZE(plf->lfFaceName), pszFace);

    if (GetPrivateProfileStringW(L"Fonts", pszKey, L"", szValue, ARRAYSIZE(szValue), pszManifest) &&
        swscanf(szValue, L" %d , %d , %31[^\n]", &iHeight, &iWeight, szOwnFace) >= 1)
    {
        size_t cch = wcslen(szOwnFace);

        while (cch && szOwnFace[cch - 1] == L' ')
            szOwnFace[--cch] = UNICODE_NULL;
        if (cch && NativeFontInstalled(szOwnFace))
            StringCchCopyW(plf->lfFaceName, ARRAYSIZE(plf->lfFaceName), szOwnFace);

        if (iHeight > 4 && iHeight < 72)
            plf->lfHeight = -iHeight;
        if (iWeight >= 100 && iWeight <= 900)
            plf->lfWeight = iWeight;
    }
    plf->lfItalic = FALSE;
    plf->lfQuality = ANTIALIASED_QUALITY;
}

static
VOID
NativeLoadMetrics(
    _Inout_ PNATIVE_THEME pTheme,
    _In_ PCWSTR pszManifest)
{
    NONCLIENTMETRICSW *pncm = &pTheme->ncm;
    WCHAR szList[256], szFace[LF_FACESIZE] = L"";
    int i;

    pncm->cbSize = sizeof(*pncm);
    if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(*pncm), pncm, 0))
        ZeroMemory(pncm, sizeof(*pncm));
    pncm->cbSize = sizeof(*pncm);

    /* The caption height in the ini is the whole bar; user32 counts one less */
    i = GetPrivateProfileIntW(L"Metrics", L"CaptionHeight", 0, pszManifest);
    if (i > 8)
        pncm->iCaptionHeight = i - 1;
    i = GetPrivateProfileIntW(L"Metrics", L"CaptionButtonWidth", 0, pszManifest);
    if (i > 8)
        pncm->iCaptionWidth = i;
    i = GetPrivateProfileIntW(L"Metrics", L"SmallCaptionHeight", 0, pszManifest);
    if (i > 8)
    {
        pncm->iSmCaptionHeight = i - 1;
        pncm->iSmCaptionWidth = i - 1;
    }
    i = GetPrivateProfileIntW(L"Metrics", L"BorderWidth", -1, pszManifest);
    if (i >= 0)
        pncm->iBorderWidth = i;
    i = GetPrivateProfileIntW(L"Metrics", L"ScrollWidth", 0, pszManifest);
    if (i > 4)
        pncm->iScrollWidth = pncm->iScrollHeight = i;
    i = GetPrivateProfileIntW(L"Metrics", L"MenuHeight", 0, pszManifest);
    if (i > 8)
        pncm->iMenuHeight = pncm->iMenuWidth = i;

    if (GetPrivateProfileStringW(L"Fonts", L"Face", L"", szList, ARRAYSIZE(szList), pszManifest))
        NativePickFace(szList, szFace);

    NativeLoadFont(&pncm->lfCaptionFont, szFace, L"Caption", pszManifest);
    NativeLoadFont(&pncm->lfSmCaptionFont, szFace, L"SmallCaption", pszManifest);
    NativeLoadFont(&pncm->lfMenuFont, szFace, L"Menu", pszManifest);
    NativeLoadFont(&pncm->lfStatusFont, szFace, L"Status", pszManifest);
    NativeLoadFont(&pncm->lfMessageFont, szFace, L"Message", pszManifest);
}

static
BOOL
NativeFrameColor(
    _In_ const NATIVE_THEME *pTheme,
    _In_ PCWSTR pszKey,
    _In_ PCWSTR pszManifest,
    _Out_ COLORREF *pcr)
{
    WCHAR szValue[96];

    return GetPrivateProfileStringW(L"Frame", pszKey, L"", szValue, ARRAYSIZE(szValue), pszManifest) &&
           NativeResolveColor(pTheme, szValue, pcr);
}

/* [Frame]: the window frame win32k draws. Every colour must be there, or the
 * package keeps the classic frame */
static
VOID
NativeLoadFrame(
    _Inout_ PNATIVE_THEME pTheme,
    _In_ PCWSTR pszManifest)
{
    static const struct
    {
        PCWSTR pszActive;
        PCWSTR pszInactive;
        SIZE_T cbOffset;
    } aPairs[] =
    {
        { L"Caption",   L"InactiveCaption",   FIELD_OFFSET(SHELL_FRAME_STYLE, crCaption) },
        { L"Frame",     L"InactiveFrame",     FIELD_OFFSET(SHELL_FRAME_STYLE, crFrame) },
        { L"Outline",   L"InactiveOutline",   FIELD_OFFSET(SHELL_FRAME_STYLE, crOutline) },
        { L"Separator", L"InactiveSeparator", FIELD_OFFSET(SHELL_FRAME_STYLE, crSeparator) },
        { L"Title",     L"InactiveTitle",     FIELD_OFFSET(SHELL_FRAME_STYLE, crTitle) },
        { L"Glyph",     L"InactiveGlyph",     FIELD_OFFSET(SHELL_FRAME_STYLE, crGlyph) },
    };
    PSHELL_FRAME_STYLE pFrame = &pTheme->Frame;
    ULONG i;

    ZeroMemory(pFrame, sizeof(*pFrame));
    pFrame->cbSize = sizeof(*pFrame);
    pFrame->Version = SHELL_FRAME_STYLE_VERSION;

    for (i = 0; i < ARRAYSIZE(aPairs); i++)
    {
        COLORREF *pcr = (COLORREF *)((PUCHAR)pFrame + aPairs[i].cbOffset);

        if (!NativeFrameColor(pTheme, aPairs[i].pszInactive, pszManifest, &pcr[0]) ||
            !NativeFrameColor(pTheme, aPairs[i].pszActive, pszManifest, &pcr[1]))
        {
            return;
        }
    }
    if (!NativeFrameColor(pTheme, L"DisabledGlyph", pszManifest, &pFrame->crGlyphDisabled) ||
        !NativeFrameColor(pTheme, L"ButtonHot", pszManifest, &pFrame->crButtonHot) ||
        !NativeFrameColor(pTheme, L"ButtonPressed", pszManifest, &pFrame->crButtonPressed))
    {
        return;
    }

    pFrame->cCorner = (UCHAR)min(GetPrivateProfileIntW(L"Frame", L"Corner", 0, pszManifest), 24);
    pFrame->cGlyph = (UCHAR)min(GetPrivateProfileIntW(L"Frame", L"GlyphSize", 10, pszManifest), 16);
    pFrame->cTitlePad = (UCHAR)min(GetPrivateProfileIntW(L"Frame", L"TitlePadding", 12, pszManifest), 64);
    pFrame->cIconGap = (UCHAR)min(GetPrivateProfileIntW(L"Frame", L"IconGap", 8, pszManifest), 32);
    pFrame->Flags = SFS_ENABLED;
}

/* Off: windows go back to the classic frame */
static
BOOL
NativeSetFrame(
    _In_opt_ const SHELL_FRAME_STYLE *pFrame)
{
    SHELL_FRAME_STYLE Off;

    if (!pFrame)
    {
        ZeroMemory(&Off, sizeof(Off));
        Off.cbSize = sizeof(Off);
        Off.Version = SHELL_FRAME_STYLE_VERSION;
        Off.cGlyph = 10;
        pFrame = &Off;
    }
    return SystemParametersInfoW(SPI_SETSHELLFRAMESTYLE, sizeof(*pFrame), (PVOID)pFrame, 0);
}

static
BOOL
NativeLoad(
    _In_ PCWSTR pszFolder,
    _Out_ PNATIVE_THEME pTheme)
{
    WCHAR szManifest[MAX_PATH];

    ZeroMemory(pTheme, sizeof(*pTheme));
    if (FAILED(StringCchPrintfW(szManifest, ARRAYSIZE(szManifest), L"%s\\%s", pszFolder, NATIVE_MANIFEST)) ||
        GetFileAttributesW(szManifest) == INVALID_FILE_ATTRIBUTES)
    {
        return FALSE;
    }

    NativeLoadTokens(pTheme, szManifest);
    NativeLoadSysColors(pTheme, szManifest);
    NativeLoadMetrics(pTheme, szManifest);
    NativeLoadFrame(pTheme, szManifest);
    return TRUE;
}

/* Applying */

static
BOOL
NativeSetColors(
    _In_ ULONG flColors,
    _In_reads_(COLOR_MENUBAR + 1) const COLORREF *acr)
{
    INT aiIndex[COLOR_MENUBAR + 1];
    COLORREF acrSet[COLOR_MENUBAR + 1];
    INT c = 0, i;

    for (i = 0; i <= COLOR_MENUBAR; i++)
    {
        if (flColors & (1UL << i))
        {
            aiIndex[c] = i;
            acrSet[c] = acr[i];
            c++;
        }
    }

    /* SetSysColors changes memory only and tells every window itself */
    return !c || SetSysColors(c, aiIndex, acrSet);
}

static
BOOL
NativeSetMetrics(
    _In_ const NONCLIENTMETRICSW *pncm)
{
    NONCLIENTMETRICSW ncm = *pncm;

    ncm.cbSize = sizeof(ncm);
    return SystemParametersInfoW(SPI_SETNONCLIENTMETRICS, sizeof(ncm), &ncm, SPIF_SENDCHANGE);
}

/* What the user has now, unless a theme is on already and it was taken before */
static
BOOL
NativeKeepStock(VOID)
{
    STOCK_SNAPSHOT Snap;
    DWORD cb = sizeof(Snap), dwType;
    HKEY hKey;
    LONG lResult;
    int i;

    if (RegCreateKeyExW(HKEY_CURRENT_USER, UXEP_REG_KEY, 0, NULL, 0, KEY_QUERY_VALUE | KEY_SET_VALUE,
                        NULL, &hKey, NULL) != ERROR_SUCCESS)
    {
        return FALSE;
    }

    lResult = RegQueryValueExW(hKey, STOCK_VALUE, NULL, &dwType, (LPBYTE)&Snap, &cb);
    if (lResult == ERROR_SUCCESS && dwType == REG_BINARY && cb == sizeof(Snap) && Snap.Version == STOCK_VERSION)
    {
        RegCloseKey(hKey);
        return TRUE;
    }

    ZeroMemory(&Snap, sizeof(Snap));
    Snap.Version = STOCK_VERSION;
    for (i = 0; i <= COLOR_MENUBAR; i++)
        Snap.acrColors[i] = GetSysColor(i);
    Snap.ncm.cbSize = sizeof(Snap.ncm);
    if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(Snap.ncm), &Snap.ncm, 0))
    {
        RegCloseKey(hKey);
        return FALSE;
    }

    lResult = RegSetValueExW(hKey, STOCK_VALUE, 0, REG_BINARY, (const BYTE *)&Snap, sizeof(Snap));
    RegCloseKey(hKey);
    return lResult == ERROR_SUCCESS;
}

HRESULT
NativeRestoreStock(VOID)
{
    STOCK_SNAPSHOT Snap;
    DWORD cb = sizeof(Snap), dwType;
    HKEY hKey;
    LONG lResult;

    /* The frame is never saved anywhere: switching it off is always right */
    NativeSetFrame(NULL);

    if (RegOpenKeyExW(HKEY_CURRENT_USER, UXEP_REG_KEY, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &hKey) != ERROR_SUCCESS)
        return S_FALSE;

    lResult = RegQueryValueExW(hKey, STOCK_VALUE, NULL, &dwType, (LPBYTE)&Snap, &cb);
    if (lResult != ERROR_SUCCESS || dwType != REG_BINARY || cb != sizeof(Snap) || Snap.Version != STOCK_VERSION)
    {
        /* Never themed, or a snapshot of an older host: nothing to undo */
        RegCloseKey(hKey);
        return S_FALSE;
    }

    if (!NativeSetMetrics(&Snap.ncm) || !NativeSetColors((1UL << (COLOR_MENUBAR + 1)) - 1, Snap.acrColors))
    {
        RegCloseKey(hKey);
        return HRESULT_FROM_WIN32(GetLastError());
    }

    RegDeleteValueW(hKey, STOCK_VALUE);
    RegCloseKey(hKey);
    return S_OK;
}

/* The backend */

static
BOOL
NativeInitialize(VOID)
{
    return TRUE;
}

static
VOID
NativeShutdown(VOID)
{
}

static
VOID
NativeEnumerate(
    _In_ PFN_UXE_ADD pfnAdd,
    _In_ PVOID pvContext)
{
    WCHAR szDir[MAX_PATH], szFind[MAX_PATH], szManifest[MAX_PATH];
    WIN32_FIND_DATAW Find;
    HANDLE hFind;

    if (!ExpandEnvironmentStringsW(L"%SystemRoot%\\Resources\\UXEngine\\Themes", szDir, ARRAYSIZE(szDir)) ||
        lstrlenW(szDir) >= MAX_PATH - 1 ||
        FAILED(StringCchPrintfW(szFind, ARRAYSIZE(szFind), L"%s\\*", szDir)))
    {
        return;
    }

    hFind = FindFirstFileW(szFind, &Find);
    if (hFind == INVALID_HANDLE_VALUE)
        return;

    do
    {
        UXE_ENTRY Entry;

        if (!(Find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || Find.cFileName[0] == L'.')
            continue;

        ZeroMemory(&Entry, sizeof(Entry));
        if (FAILED(StringCchPrintfW(Entry.szPath, ARRAYSIZE(Entry.szPath), L"%s\\%s", szDir, Find.cFileName)) ||
            FAILED(StringCchPrintfW(szManifest, ARRAYSIZE(szManifest), L"%s\\%s", Entry.szPath, NATIVE_MANIFEST)) ||
            FAILED(StringCchPrintfW(Entry.Info.szId, ARRAYSIZE(Entry.Info.szId), L"%s%s", NATIVE_ID_PREFIX, Find.cFileName)) ||
            GetFileAttributesW(szManifest) == INVALID_FILE_ATTRIBUTES)
        {
            continue;
        }

        Entry.Info.cbSize = sizeof(Entry.Info);
        Entry.Info.Kind = UXE_KIND_NATIVE;
        Entry.Info.Flags = UXE_TF_AVAILABLE |
                           (GetPrivateProfileIntW(L"Theme", L"Stock", 0, szManifest) ? UXE_TF_STOCK : 0);
        Entry.pBackend = &gNativeBackend;

        GetPrivateProfileStringW(L"Theme", L"Name", Find.cFileName, Entry.Info.szName,
                                 ARRAYSIZE(Entry.Info.szName), szManifest);
        GetPrivateProfileStringW(L"Theme", L"Author", L"", Entry.Info.szAuthor,
                                 ARRAYSIZE(Entry.Info.szAuthor), szManifest);
        GetPrivateProfileStringW(L"Theme", L"Description", L"", Entry.Info.szDescription,
                                 ARRAYSIZE(Entry.Info.szDescription), szManifest);

        if (!pfnAdd(&Entry, pvContext))
            break;
    } while (FindNextFileW(hFind, &Find));

    FindClose(hFind);
}

static
BOOL
NativeIsActive(
    _In_ const UXE_ENTRY *pEntry)
{
    WCHAR szActive[UXE_MAX_ID];

    return UxeRegReadString(L"ActiveTheme", szActive, ARRAYSIZE(szActive)) &&
           lstrcmpiW(szActive, pEntry->Info.szId) == 0;
}

static
HRESULT
NativeApply(
    _In_ const UXE_ENTRY *pEntry)
{
    static NATIVE_THEME Theme;

    if (!NativeLoad(pEntry->szPath, &Theme))
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);

    if (!NativeKeepStock())
        return HRESULT_FROM_WIN32(ERROR_CANNOT_MAKE);

    /* Metrics first: the frames are laid out again before they are repainted
     * in the new colours, so every window repaints once */
    if (!NativeSetMetrics(&Theme.ncm))
        return HRESULT_FROM_WIN32(GetLastError());
    if (!NativeSetColors(Theme.flColors, Theme.acrColors))
        return HRESULT_FROM_WIN32(GetLastError());
    if (!NativeSetFrame((Theme.Frame.Flags & SFS_ENABLED) ? &Theme.Frame : NULL))
        return HRESULT_FROM_WIN32(GetLastError());
    return S_OK;
}

const UXE_BACKEND gNativeBackend =
{
    L"native",
    UXE_BACKEND_NATIVE,
    NativeInitialize,
    NativeShutdown,
    NativeEnumerate,
    NativeIsActive,
    NativeApply
};
