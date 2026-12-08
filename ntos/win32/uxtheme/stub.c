/*
 * PROJECT:     NocturnalOS uxtheme.dll
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The visual styles API with no visual styles behind it
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "uxtheme_stub.h"

/*
 * Visual styles are gone: the look of the system comes from user32 and
 * win32k, and UXEngine decides it. Applications still link to this API, so
 * every export stays, with the answer a themed app already handles: no theme
 * is active, OpenThemeData gives NULL and the app draws the classic way.
 * Calls that ask for system values get the real ones from user32.
 */

#define NO_THEME    E_NOTIMPL

/* Ordinal exports for the shell and the control panel */

DWORD WINAPI QueryThemeServices(VOID)
{
    /* QTS_AVAILABLE only: the service is there, nothing is running */
    return 0x1;
}

HRESULT WINAPI OpenThemeFile(PCWSTR pszFile, PCWSTR pszColor, PCWSTR pszSize, HANDLE *phFile, DWORD dwUnknown)
{
    UNREFERENCED_PARAMETER(pszFile);
    UNREFERENCED_PARAMETER(pszColor);
    UNREFERENCED_PARAMETER(pszSize);
    UNREFERENCED_PARAMETER(dwUnknown);
    if (phFile)
        *phFile = NULL;
    return NO_THEME;
}

HRESULT WINAPI CloseThemeFile(HANDLE hFile)
{
    UNREFERENCED_PARAMETER(hFile);
    return S_OK;
}

HRESULT WINAPI ApplyTheme(HANDLE hFile, UINT uFlags, HWND hWnd)
{
    UNREFERENCED_PARAMETER(uFlags);
    UNREFERENCED_PARAMETER(hWnd);

    /* Turning styles off is the one change that is always possible */
    return hFile ? NO_THEME : S_OK;
}

HRESULT WINAPI SetSystemVisualStyle(PCWSTR pszFile, PCWSTR pszColor, PCWSTR pszSize, UINT uFlags)
{
    UNREFERENCED_PARAMETER(pszColor);
    UNREFERENCED_PARAMETER(pszSize);
    UNREFERENCED_PARAMETER(uFlags);
    return pszFile ? NO_THEME : S_OK;
}

HRESULT WINAPI GetThemeDefaults(PCWSTR pszFile, PWSTR pszColor, DWORD cchColor, PWSTR pszSize, DWORD cchSize)
{
    UNREFERENCED_PARAMETER(pszFile);
    if (pszColor && cchColor)
        pszColor[0] = UNICODE_NULL;
    if (pszSize && cchSize)
        pszSize[0] = UNICODE_NULL;
    return NO_THEME;
}

HRESULT WINAPI EnumThemes(PCWSTR pszPath, PVOID pfnCallback, PVOID pvData)
{
    UNREFERENCED_PARAMETER(pszPath);
    UNREFERENCED_PARAMETER(pfnCallback);
    UNREFERENCED_PARAMETER(pvData);
    return S_OK;
}

HRESULT WINAPI EnumThemeColors(PWSTR pszFile, PWSTR pszSize, DWORD dwIndex, PVOID pNames)
{
    UNREFERENCED_PARAMETER(pszFile);
    UNREFERENCED_PARAMETER(pszSize);
    UNREFERENCED_PARAMETER(dwIndex);
    UNREFERENCED_PARAMETER(pNames);
    return E_PROP_ID_UNSUPPORTED;
}

HRESULT WINAPI EnumThemeSizes(PWSTR pszFile, PWSTR pszColor, DWORD dwIndex, PVOID pNames)
{
    UNREFERENCED_PARAMETER(pszFile);
    UNREFERENCED_PARAMETER(pszColor);
    UNREFERENCED_PARAMETER(dwIndex);
    UNREFERENCED_PARAMETER(pNames);
    return E_PROP_ID_UNSUPPORTED;
}

HRESULT WINAPI ParseThemeIniFile(PCWSTR pszFile, PWSTR pszUnknown, PVOID pfnCallback, PVOID pvData)
{
    UNREFERENCED_PARAMETER(pszFile);
    UNREFERENCED_PARAMETER(pszUnknown);
    UNREFERENCED_PARAMETER(pfnCallback);
    UNREFERENCED_PARAMETER(pvData);
    return NO_THEME;
}

HRESULT WINAPI DrawNCPreview(HDC hdc, DWORD dwFlags, PRECT prc, PCWSTR pszFile, PCWSTR pszColor,
                             PCWSTR pszSize, PVOID pncm, COLORREF *pcrColors)
{
    UNREFERENCED_PARAMETER(hdc);
    UNREFERENCED_PARAMETER(dwFlags);
    UNREFERENCED_PARAMETER(prc);
    UNREFERENCED_PARAMETER(pszFile);
    UNREFERENCED_PARAMETER(pszColor);
    UNREFERENCED_PARAMETER(pszSize);
    UNREFERENCED_PARAMETER(pncm);
    UNREFERENCED_PARAMETER(pcrColors);
    return NO_THEME;
}

HTHEME WINAPI OpenThemeDataFromFile(HANDLE hFile, HWND hWnd, PCWSTR pszClassList, DWORD dwFlags)
{
    UNREFERENCED_PARAMETER(hFile);
    UNREFERENCED_PARAMETER(hWnd);
    UNREFERENCED_PARAMETER(pszClassList);
    UNREFERENCED_PARAMETER(dwFlags);
    SetLastError(ERROR_NOT_SUPPORTED);
    return NULL;
}

HRESULT WINAPI CheckThemeSignature(PCWSTR pszFile)
{
    UNREFERENCED_PARAMETER(pszFile);
    return NO_THEME;
}

HRESULT WINAPI GetThemeParseErrorInfo(PVOID pInfo)
{
    UNREFERENCED_PARAMETER(pInfo);
    return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

/* No hooks into user32: windows keep the frames win32k draws */

BOOL WINAPI ThemeHooksInstall(VOID)
{
    return FALSE;
}

BOOL WINAPI ThemeHooksRemove(VOID)
{
    return TRUE;
}

BOOL CALLBACK ThemeInitApiHook(INT State, PVOID pHook)
{
    UNREFERENCED_PARAMETER(State);
    UNREFERENCED_PARAMETER(pHook);
    return FALSE;
}

INT WINAPI ClassicGetSystemMetrics(INT nIndex)
{
    return GetSystemMetrics(nIndex);
}

INT WINAPI ClassicSystemParametersInfoW(UINT uAction, UINT uParam, PVOID pvParam, UINT fWinIni)
{
    return SystemParametersInfoW(uAction, uParam, pvParam, fWinIni);
}

INT WINAPI ClassicSystemParametersInfoA(UINT uAction, UINT uParam, PVOID pvParam, UINT fWinIni)
{
    return SystemParametersInfoA(uAction, uParam, pvParam, fWinIni);
}

BOOL WINAPI ClassicAdjustWindowRectEx(PRECT prc, DWORD dwStyle, BOOL bMenu, DWORD dwExStyle)
{
    return AdjustWindowRectEx(prc, dwStyle, bMenu, dwExStyle);
}

/* State */

BOOL WINAPI IsAppThemed(VOID)
{
    return FALSE;
}

BOOL WINAPI IsThemeActive(VOID)
{
    return FALSE;
}

BOOL WINAPI IsCompositionActive(VOID)
{
    return FALSE;
}

HRESULT WINAPI EnableTheming(BOOL bEnable)
{
    return bEnable ? NO_THEME : S_OK;
}

DWORD WINAPI GetThemeAppProperties(VOID)
{
    return 0;
}

VOID WINAPI SetThemeAppProperties(DWORD dwFlags)
{
    UNREFERENCED_PARAMETER(dwFlags);
}

HRESULT WINAPI GetCurrentThemeName(PWSTR pszFile, INT cchFile, PWSTR pszColor, INT cchColor,
                                   PWSTR pszSize, INT cchSize)
{
    if (pszFile && cchFile > 0)
        pszFile[0] = UNICODE_NULL;
    if (pszColor && cchColor > 0)
        pszColor[0] = UNICODE_NULL;
    if (pszSize && cchSize > 0)
        pszSize[0] = UNICODE_NULL;
    return E_PROP_ID_UNSUPPORTED;
}

HRESULT WINAPI GetThemeDocumentationProperty(PCWSTR pszFile, PCWSTR pszName, PWSTR pszValue, INT cchValue)
{
    UNREFERENCED_PARAMETER(pszFile);
    UNREFERENCED_PARAMETER(pszName);
    if (pszValue && cchValue > 0)
        pszValue[0] = UNICODE_NULL;
    return NO_THEME;
}

/* Theme handles: there never is one */

HTHEME WINAPI OpenThemeData(HWND hWnd, PCWSTR pszClassList)
{
    UNREFERENCED_PARAMETER(hWnd);
    UNREFERENCED_PARAMETER(pszClassList);
    SetLastError(ERROR_NOT_SUPPORTED);
    return NULL;
}

HTHEME WINAPI OpenThemeDataEx(HWND hWnd, PCWSTR pszClassList, DWORD dwFlags)
{
    UNREFERENCED_PARAMETER(dwFlags);
    return OpenThemeData(hWnd, pszClassList);
}

HTHEME WINAPI OpenThemeDataForDpi(HWND hWnd, PCWSTR pszClassList, UINT uDpi)
{
    UNREFERENCED_PARAMETER(uDpi);
    return OpenThemeData(hWnd, pszClassList);
}

HRESULT WINAPI CloseThemeData(HTHEME hTheme)
{
    UNREFERENCED_PARAMETER(hTheme);
    return S_OK;
}

HTHEME WINAPI GetWindowTheme(HWND hWnd)
{
    UNREFERENCED_PARAMETER(hWnd);
    return NULL;
}

HRESULT WINAPI SetWindowTheme(HWND hWnd, PCWSTR pszSubApp, PCWSTR pszSubIdList)
{
    UNREFERENCED_PARAMETER(pszSubApp);
    UNREFERENCED_PARAMETER(pszSubIdList);

    /* Controls repaint on this message whatever the answer was */
    if (hWnd)
        SendMessageW(hWnd, WM_THEMECHANGED, 0, 0);
    return S_OK;
}

HRESULT WINAPI SetWindowThemeAttribute(HWND hWnd, INT eAttribute, PVOID pvAttribute, DWORD cbAttribute)
{
    UNREFERENCED_PARAMETER(hWnd);
    UNREFERENCED_PARAMETER(eAttribute);
    UNREFERENCED_PARAMETER(pvAttribute);
    UNREFERENCED_PARAMETER(cbAttribute);
    return S_OK;
}

HRESULT WINAPI EnableThemeDialogTexture(HWND hWnd, DWORD dwFlags)
{
    UNREFERENCED_PARAMETER(hWnd);
    UNREFERENCED_PARAMETER(dwFlags);
    return S_OK;
}

BOOL WINAPI IsThemeDialogTextureEnabled(HWND hWnd)
{
    UNREFERENCED_PARAMETER(hWnd);
    return FALSE;
}

BOOL WINAPI IsThemePartDefined(HTHEME hTheme, INT iPart, INT iState)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    return FALSE;
}

BOOL WINAPI IsThemeBackgroundPartiallyTransparent(HTHEME hTheme, INT iPart, INT iState)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    return FALSE;
}

/* Drawing with a theme */

HRESULT WINAPI DrawThemeBackground(HTHEME hTheme, HDC hdc, INT iPart, INT iState, const RECT *prc, const RECT *prcClip)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(hdc);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    UNREFERENCED_PARAMETER(prc);
    UNREFERENCED_PARAMETER(prcClip);
    return NO_THEME;
}

HRESULT WINAPI DrawThemeBackgroundEx(HTHEME hTheme, HDC hdc, INT iPart, INT iState, const RECT *prc, const VOID *pOptions)
{
    UNREFERENCED_PARAMETER(pOptions);
    return DrawThemeBackground(hTheme, hdc, iPart, iState, prc, NULL);
}

HRESULT WINAPI DrawThemeParentBackground(HWND hWnd, HDC hdc, RECT *prc)
{
    HWND hParent = hWnd ? GetParent(hWnd) : NULL;
    POINT ptChild = { 0, 0 }, ptOrg;
    HRGN hrgnOld;

    if (!hParent || !hdc)
        return E_INVALIDARG;

    /* Transparent controls ask the parent to paint what is under them; that
     * is the same with or without a theme. The parent paints in its own
     * coordinates, so the origin moves by where the child sits in it */
    hrgnOld = CreateRectRgn(0, 0, 0, 0);
    if (hrgnOld && GetClipRgn(hdc, hrgnOld) != 1)
    {
        DeleteObject(hrgnOld);
        hrgnOld = NULL;
    }
    if (prc)
        IntersectClipRect(hdc, prc->left, prc->top, prc->right, prc->bottom);

    MapWindowPoints(hWnd, hParent, &ptChild, 1);
    OffsetWindowOrgEx(hdc, ptChild.x, ptChild.y, &ptOrg);
    SendMessageW(hParent, WM_ERASEBKGND, (WPARAM)hdc, 0);
    SendMessageW(hParent, WM_PRINTCLIENT, (WPARAM)hdc, PRF_CLIENT);
    SetWindowOrgEx(hdc, ptOrg.x, ptOrg.y, NULL);

    if (prc)
        SelectClipRgn(hdc, hrgnOld);
    if (hrgnOld)
        DeleteObject(hrgnOld);
    return S_OK;
}

HRESULT WINAPI DrawThemeEdge(HTHEME hTheme, HDC hdc, INT iPart, INT iState, const RECT *prc, UINT uEdge,
                             UINT uFlags, RECT *prcContent)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(hdc);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    UNREFERENCED_PARAMETER(prc);
    UNREFERENCED_PARAMETER(uEdge);
    UNREFERENCED_PARAMETER(uFlags);
    UNREFERENCED_PARAMETER(prcContent);
    return NO_THEME;
}

HRESULT WINAPI DrawThemeIcon(HTHEME hTheme, HDC hdc, INT iPart, INT iState, const RECT *prc, HANDLE himl, INT iImage)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(hdc);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    UNREFERENCED_PARAMETER(prc);
    UNREFERENCED_PARAMETER(himl);
    UNREFERENCED_PARAMETER(iImage);
    return NO_THEME;
}

HRESULT WINAPI DrawThemeText(HTHEME hTheme, HDC hdc, INT iPart, INT iState, PCWSTR psz, INT cch,
                             DWORD dwFlags, DWORD dwFlags2, const RECT *prc)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(hdc);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    UNREFERENCED_PARAMETER(psz);
    UNREFERENCED_PARAMETER(cch);
    UNREFERENCED_PARAMETER(dwFlags);
    UNREFERENCED_PARAMETER(dwFlags2);
    UNREFERENCED_PARAMETER(prc);
    return NO_THEME;
}

HRESULT WINAPI DrawThemeTextEx(HTHEME hTheme, HDC hdc, INT iPart, INT iState, PCWSTR psz, INT cch,
                               DWORD dwFlags, RECT *prc, const VOID *pOptions)
{
    UNREFERENCED_PARAMETER(pOptions);
    return DrawThemeText(hTheme, hdc, iPart, iState, psz, cch, dwFlags, 0, prc);
}

HRESULT WINAPI GetThemeBackgroundContentRect(HTHEME hTheme, HDC hdc, INT iPart, INT iState,
                                             const RECT *prcBounds, RECT *prcContent)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(hdc);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    if (prcBounds && prcContent)
        *prcContent = *prcBounds;
    return NO_THEME;
}

HRESULT WINAPI GetThemeBackgroundExtent(HTHEME hTheme, HDC hdc, INT iPart, INT iState,
                                        const RECT *prcContent, RECT *prcExtent)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(hdc);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    if (prcContent && prcExtent)
        *prcExtent = *prcContent;
    return NO_THEME;
}

HRESULT WINAPI GetThemeBackgroundRegion(HTHEME hTheme, HDC hdc, INT iPart, INT iState, const RECT *prc, HRGN *phrgn)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(hdc);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    UNREFERENCED_PARAMETER(prc);
    if (phrgn)
        *phrgn = NULL;
    return NO_THEME;
}

HRESULT WINAPI GetThemePartSize(HTHEME hTheme, HDC hdc, INT iPart, INT iState, RECT *prc, INT eSize, SIZE *psz)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(hdc);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    UNREFERENCED_PARAMETER(prc);
    UNREFERENCED_PARAMETER(eSize);
    if (psz)
        psz->cx = psz->cy = 0;
    return NO_THEME;
}

HRESULT WINAPI GetThemeTextExtent(HTHEME hTheme, HDC hdc, INT iPart, INT iState, PCWSTR psz, INT cch,
                                  DWORD dwFlags, const RECT *prcBounds, RECT *prcExtent)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(hdc);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    UNREFERENCED_PARAMETER(psz);
    UNREFERENCED_PARAMETER(cch);
    UNREFERENCED_PARAMETER(dwFlags);
    UNREFERENCED_PARAMETER(prcBounds);
    if (prcExtent)
        SetRectEmpty(prcExtent);
    return NO_THEME;
}

HRESULT WINAPI GetThemeTextMetrics(HTHEME hTheme, HDC hdc, INT iPart, INT iState, TEXTMETRICW *ptm)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(hdc);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    UNREFERENCED_PARAMETER(ptm);
    return NO_THEME;
}

HRESULT WINAPI HitTestThemeBackground(HTHEME hTheme, HDC hdc, INT iPart, INT iState, DWORD dwOptions,
                                      const RECT *prc, HRGN hrgn, POINT pt, WORD *pwHit)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(hdc);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    UNREFERENCED_PARAMETER(dwOptions);
    UNREFERENCED_PARAMETER(prc);
    UNREFERENCED_PARAMETER(hrgn);
    UNREFERENCED_PARAMETER(pt);
    if (pwHit)
        *pwHit = 0;
    return NO_THEME;
}

/* Theme properties: none defined */

#define NO_PROPERTY(name, type)                                                      \
HRESULT WINAPI name(HTHEME hTheme, INT iPart, INT iState, INT iProp, type pOut)      \
{                                                                                    \
    UNREFERENCED_PARAMETER(hTheme);                                                  \
    UNREFERENCED_PARAMETER(iPart);                                                   \
    UNREFERENCED_PARAMETER(iState);                                                  \
    UNREFERENCED_PARAMETER(iProp);                                                   \
    UNREFERENCED_PARAMETER(pOut);                                                    \
    return NO_THEME;                                                                 \
}

NO_PROPERTY(GetThemeBool, BOOL *)
NO_PROPERTY(GetThemeColor, COLORREF *)
NO_PROPERTY(GetThemeEnumValue, INT *)
NO_PROPERTY(GetThemeInt, INT *)
NO_PROPERTY(GetThemeIntList, PVOID)
NO_PROPERTY(GetThemePosition, POINT *)
NO_PROPERTY(GetThemePropertyOrigin, PVOID)
NO_PROPERTY(GetThemeRect, RECT *)

HRESULT WINAPI GetThemeFilename(HTHEME hTheme, INT iPart, INT iState, INT iProp, PWSTR psz, INT cch)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    UNREFERENCED_PARAMETER(iProp);
    if (psz && cch > 0)
        psz[0] = UNICODE_NULL;
    return NO_THEME;
}

HRESULT WINAPI GetThemeString(HTHEME hTheme, INT iPart, INT iState, INT iProp, PWSTR psz, INT cch)
{
    return GetThemeFilename(hTheme, iPart, iState, iProp, psz, cch);
}

HRESULT WINAPI GetThemeFont(HTHEME hTheme, HDC hdc, INT iPart, INT iState, INT iProp, LOGFONTW *plf)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(hdc);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    UNREFERENCED_PARAMETER(iProp);
    UNREFERENCED_PARAMETER(plf);
    return NO_THEME;
}

HRESULT WINAPI GetThemeMargins(HTHEME hTheme, HDC hdc, INT iPart, INT iState, INT iProp, RECT *prc, PVOID pMargins)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(hdc);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    UNREFERENCED_PARAMETER(iProp);
    UNREFERENCED_PARAMETER(prc);
    if (pMargins)
        ZeroMemory(pMargins, 4 * sizeof(INT));
    return NO_THEME;
}

HRESULT WINAPI GetThemeMetric(HTHEME hTheme, HDC hdc, INT iPart, INT iState, INT iProp, INT *piValue)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(hdc);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iState);
    UNREFERENCED_PARAMETER(iProp);
    UNREFERENCED_PARAMETER(piValue);
    return NO_THEME;
}

HRESULT WINAPI GetThemeTransitionDuration(HTHEME hTheme, INT iPart, INT iStateFrom, INT iStateTo, INT iProp, DWORD *pdw)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(iPart);
    UNREFERENCED_PARAMETER(iStateFrom);
    UNREFERENCED_PARAMETER(iStateTo);
    UNREFERENCED_PARAMETER(iProp);
    if (pdw)
        *pdw = 0;
    return NO_THEME;
}

/* System values: the real ones */

BOOL WINAPI GetThemeSysBool(HTHEME hTheme, INT iBoolId)
{
    BOOL bValue = FALSE;

    UNREFERENCED_PARAMETER(hTheme);

    /* TMT_FLATMENUS and TMT_DROPSHADOW, the two a classic system has too */
    if (iBoolId == 1001)
        SystemParametersInfoW(SPI_GETFLATMENU, 0, &bValue, 0);
    else if (iBoolId == 1002)
        SystemParametersInfoW(SPI_GETDROPSHADOW, 0, &bValue, 0);
    return bValue;
}

COLORREF WINAPI GetThemeSysColor(HTHEME hTheme, INT iColorId)
{
    UNREFERENCED_PARAMETER(hTheme);

    /* TMT_SCROLLBAR (1601) onward line up with COLOR_* */
    if (iColorId >= 1601)
        iColorId -= 1601;
    return GetSysColor(iColorId);
}

HBRUSH WINAPI GetThemeSysColorBrush(HTHEME hTheme, INT iColorId)
{
    UNREFERENCED_PARAMETER(hTheme);
    if (iColorId >= 1601)
        iColorId -= 1601;
    return GetSysColorBrush(iColorId);
}

HRESULT WINAPI GetThemeSysFont(HTHEME hTheme, INT iFontId, LOGFONTW *plf)
{
    NONCLIENTMETRICSW ncm;

    UNREFERENCED_PARAMETER(hTheme);
    if (!plf)
        return E_POINTER;

    ncm.cbSize = sizeof(ncm);
    if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
        return HRESULT_FROM_WIN32(GetLastError());

    /* TMT_CAPTIONFONT .. TMT_ICONTITLEFONT */
    switch (iFontId)
    {
        case 801: *plf = ncm.lfCaptionFont; break;
        case 802: *plf = ncm.lfSmCaptionFont; break;
        case 803: *plf = ncm.lfMenuFont; break;
        case 804: *plf = ncm.lfStatusFont; break;
        case 805: *plf = ncm.lfMessageFont; break;
        case 806:
            if (!SystemParametersInfoW(SPI_GETICONTITLELOGFONT, sizeof(*plf), plf, 0))
                return HRESULT_FROM_WIN32(GetLastError());
            break;
        default:
            return E_INVALIDARG;
    }
    return S_OK;
}

HRESULT WINAPI GetThemeSysInt(HTHEME hTheme, INT iIntId, INT *piValue)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(iIntId);
    UNREFERENCED_PARAMETER(piValue);
    return NO_THEME;
}

INT WINAPI GetThemeSysSize(HTHEME hTheme, INT iSizeId)
{
    UNREFERENCED_PARAMETER(hTheme);
    return GetSystemMetrics(iSizeId);
}

HRESULT WINAPI GetThemeSysString(HTHEME hTheme, INT iStringId, PWSTR psz, INT cch)
{
    UNREFERENCED_PARAMETER(hTheme);
    UNREFERENCED_PARAMETER(iStringId);
    if (psz && cch > 0)
        psz[0] = UNICODE_NULL;
    return NO_THEME;
}

BOOL WINAPI DllMain(HINSTANCE hInstance, DWORD dwReason, PVOID pvReserved)
{
    UNREFERENCED_PARAMETER(pvReserved);

    if (dwReason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(hInstance);
    return TRUE;
}
