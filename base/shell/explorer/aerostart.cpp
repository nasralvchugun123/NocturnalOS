/*
 * PROJECT:     NocturnalOS Explorer
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     NocturnalOS aero component <<BETA>> start menu, user tile and user menu
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "precomp.h"
#include <windowsx.h>
#include <commctrl.h>

//# Outline glyphs of the preview (res/glyph)
#define SHI_NETWORK         IDI_GL_NETWORK
#define SHI_MY_COMPUTER     IDI_GL_COMPUTER
#define SHI_PROGRAMS        IDI_GL_APPS
#define SHI_CONTROL_PANEL   IDI_GL_CONTROL
#define SHI_SETTINGS        IDI_GL_SETTINGS
#define SHI_SEARCH          IDI_GL_SEARCH
#define SHI_RUN             IDI_GL_RUN
#define SHI_SHUTDOWN        IDI_GL_POWER
#define SHI_THEME           IDI_GL_THEME
#define SHI_PRINTERS        IDI_GL_DEVICES
#define SHI_LOCK            IDI_GL_LOCK
#define SHI_LOGOFF          IDI_GL_LOGOUT
#define SHI_MY_DOCUMENTS    IDI_GL_FOLDER
#define SHI_USERS           IDI_GL_USERS
#define SHI_USER            IDI_GL_USER

#define SLIDE_IN_MS         160
#define SLIDE_OUT_MS        120
#define SLIDE_TIMER         1
#define SLIDE_TICK_MS       10
#define HOVER_TIMER         3
#define HOVER_TICK_MS       60

#define TILE_SIZE           46
#define TILE_ZONE_CX        70
#define TILE_POLL_TIMER     2
#define TILE_POLL_MS        50
#define TILE_HIDE_DELAY_MS  350

//# The tile polls the pointer only while a menu is open
static VOID AeroUserTileWake(VOID);

enum AERO_CMD
{
    AC_NONE = 0,
    AC_PROGRAMS = 1,
    AC_DOCUMENTS,
    AC_SETTINGS,
    AC_SEARCH,
    AC_HELP,
    AC_RUN,
    AC_MYDOCS,
    AC_MYCOMPUTER,
    AC_NETWORK,
    AC_CONTROLPANEL,
    AC_PRINTERS,
    AC_THEME,
    AC_SWITCHUSER,
    AC_LOCK,
    AC_LOGOFF,
    AC_SHUTDOWN,
    AC_TASKBARPROPS,
    AC_NETCONNECTIONS
};

struct AERO_ITEM
{
    AERO_CMD Cmd;
    INT iIcon;          //# shell32 icon, 0 for none
    LPCWSTR pszEn;
    LPCWSTR pszRu;
    BOOL bArrow;
    BOOL bSepBefore;
};

static BOOL AeroIsRussian()
{
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN;
}

static LPCWSTR AeroStr(LPCWSTR pszEn, LPCWSTR pszRu)
{
    return AeroIsRussian() ? pszRu : pszEn;
}



static FORCEINLINE INT EaseOut(INT iT, INT iTotal, INT iFrom, INT iTo)
{
    //# cubic ease out on integers
    LONGLONG t = min(iT, iTotal) * 1000LL / iTotal;
    LONGLONG u = 1000 - t;
    LONGLONG e = 1000 - (u * u * u) / 1000000;
    return iFrom + (INT)((iTo - iFrom) * e / 1000);
}

static RECT AeroTrayRect(HWND hwndTray)
{
    RECT rc;
    ::GetWindowRect(hwndTray, &rc);
    return rc;
}

/* Folder popups (Programs, Documents) *****************************************/

//# Runs what is picked in a shell folder menu, and reports when it closes
class CAeroFolderCallback :
    public CComObjectRootEx<CComMultiThreadModelNoCS>,
    public IShellMenuCallback
{
public:
    HWND m_hwndPanel = NULL;

    HRESULT STDMETHODCALLTYPE CallbackSM(LPSMDATA psmd, UINT uMsg, WPARAM wParam, LPARAM lParam) override
    {
        //# A command of a static menu goes back to the panel
        if (uMsg == SMC_EXEC)
        {
            ::PostMessageW(m_hwndPanel, WM_COMMAND, psmd->uId, 0);
            return S_OK;
        }

        //# Static items have no icon: no empty box either
        if (uMsg == SMC_GETINFO && !psmd->psf)
        {
            SMINFO *psminfo = (SMINFO *)lParam;
            if (psminfo->dwMask & SMIM_ICON)
                psminfo->iIcon = I_IMAGENONE;
            return S_OK;
        }

        if (uMsg == SMC_SFEXEC && psmd->psf && psmd->pidlItem)
        {
            CComHeapPtr<ITEMIDLIST> pidlFolder;
            CComPtr<IPersistFolder2> ppf;

            if (SUCCEEDED(psmd->psf->QueryInterface(IID_PPV_ARG(IPersistFolder2, &ppf))) &&
                SUCCEEDED(ppf->GetCurFolder(&pidlFolder)))
            {
                CComHeapPtr<ITEMIDLIST> pidlFull(ILCombine(pidlFolder, psmd->pidlItem));
                SHELLEXECUTEINFOW sei = { sizeof(sei), SEE_MASK_IDLIST };

                sei.lpIDList = pidlFull;
                sei.nShow = SW_SHOWNORMAL;
                ShellExecuteExW(&sei);
            }
            else
            {
                //# Merged folders have no single parent: ask the item itself
                CComPtr<IContextMenu> pcm;
                LPCITEMIDLIST pidlItem = psmd->pidlItem;

                if (SUCCEEDED(psmd->psf->GetUIObjectOf(NULL, 1, &pidlItem, IID_IContextMenu, NULL, (void **)&pcm)))
                {
                    CMINVOKECOMMANDINFO cmi = { sizeof(cmi) };
                    HMENU hMenu = CreatePopupMenu();

                    pcm->QueryContextMenu(hMenu, 0, 1, 0x7FFF, CMF_DEFAULTONLY);
                    UINT uId = GetMenuDefaultItem(hMenu, FALSE, 0);
                    if (uId != (UINT)-1)
                    {
                        cmi.lpVerb = MAKEINTRESOURCEA(uId - 1);
                        cmi.nShow = SW_SHOWNORMAL;
                        pcm->InvokeCommand(&cmi);
                    }
                    DestroyMenu(hMenu);
                }
            }
            return S_OK;
        }
        return S_FALSE;
    }

    DECLARE_NOT_AGGREGATABLE(CAeroFolderCallback)
    DECLARE_PROTECT_FINAL_CONSTRUCT()
    BEGIN_COM_MAP(CAeroFolderCallback)
        COM_INTERFACE_ENTRY_IID(IID_IShellMenuCallback, IShellMenuCallback)
    END_COM_MAP()
};

class CAeroPanel;

//# The menu desk bar talks back to its site: closing, and our window
class CAeroFolderSite :
    public CComObjectRootEx<CComMultiThreadModelNoCS>,
    public IMenuPopup
{
public:
    CAeroPanel *m_pOwner = NULL;
    HWND m_hwndOwner = NULL;

    STDMETHODIMP GetWindow(HWND *phwnd) override { *phwnd = m_hwndOwner; return S_OK; }
    STDMETHODIMP ContextSensitiveHelp(BOOL fEnterMode) override { return E_NOTIMPL; }
    STDMETHODIMP SetClient(IUnknown *punkClient) override { return E_NOTIMPL; }
    STDMETHODIMP GetClient(IUnknown **ppunkClient) override { return E_NOTIMPL; }
    STDMETHODIMP OnPosRectChangeDB(RECT *prc) override { return E_NOTIMPL; }
    STDMETHODIMP Popup(POINTL *ppt, RECTL *prcExclude, MP_POPUPFLAGS dwFlags) override { return E_NOTIMPL; }
    STDMETHODIMP OnSelect(DWORD dwSelectType) override;
    STDMETHODIMP SetSubMenu(IMenuPopup *pmp, BOOL fSet) override;

    DECLARE_NOT_AGGREGATABLE(CAeroFolderSite)
    DECLARE_PROTECT_FINAL_CONSTRUCT()
    BEGIN_COM_MAP(CAeroFolderSite)
        COM_INTERFACE_ENTRY_IID(IID_IMenuPopup, IMenuPopup)
        COM_INTERFACE_ENTRY_IID(IID_IOleWindow, IOleWindow)
        COM_INTERFACE_ENTRY_IID(IID_IDeskBar, IMenuPopup)
    END_COM_MAP()
};

/* The glass panel *************************************************************/

//# A glass popup with a light list on it that slides out from under the
//# taskbar. The start menu and the user menu are both one of these
class CAeroPanel :
    public CWindowImpl<CAeroPanel, CWindow, CWinTraits<WS_POPUP | WS_CLIPCHILDREN, WS_EX_TOOLWINDOW | WS_EX_TOPMOST> >
{
protected:
    HWND m_hwndTray = NULL;
    const AERO_ITEM *m_pItems = NULL;
    UINT m_cItems = 0;
    INT m_iHot = -1;
    INT m_iDown = -2;               //# what the button went down on; -2: nothing here
    INT m_cx = 240, m_cy = 330;
    INT m_xScreen = 0;
    INT m_cyHeader = 0;
    INT m_cyFooter = 0;
    BOOL m_bOpen = FALSE;
    BOOL m_bClosing = FALSE;
    BOOL m_bSubOpen = FALSE;
    BOOL m_bClosingSub = FALSE;
    INT m_iSubItem = -1;
    DWORD m_dwSlideStart = 0;
    INT m_yFrom = 0, m_yTo = 0;
    CComPtr<IMenuPopup> m_pSubMenu;
    CComObject<CAeroFolderSite> *m_pSite = NULL;

    enum { ITEM_CY = 30, HEADER_TEXT_CY = 30, PAD = 7, PANEL_PAD = 5, CORNER = 8 };

public:
    DECLARE_WND_CLASS_EX(L"NocturnalAeroPanel", CS_DBLCLKS, COLOR_WINDOW)

    virtual ~CAeroPanel() {}

    BOOL IsOpen() { return m_bOpen && !m_bClosing; }

    HWND CreatePanel(HWND hwndTray)
    {
        m_hwndTray = hwndTray;
        Create(NULL, rcDefault, NULL);
        if (m_hWnd)
            AeroApplyGlass(m_hWnd);
        return m_hWnd;
    }

    /* Geometry ****************************************************************/

    RECT PanelRect()
    {
        RECT rc = { PAD, PAD + m_cyHeader, m_cx - PAD, m_cy - PAD - m_cyFooter };
        return rc;
    }

    INT FirstItemTop()
    {
        return PanelRect().top + PANEL_PAD + HeaderTextHeight();
    }

    virtual INT HeaderTextHeight() { return 0; }

    RECT ItemRect(UINT i)
    {
        RECT rcPanel = PanelRect();
        INT y = FirstItemTop();

        for (UINT j = 0; j <= i; j++)
        {
            if (m_pItems[j].bSepBefore)
                y += 7;
            if (j == i)
                break;
            y += ITEM_CY;
        }

        RECT rc = { rcPanel.left + PANEL_PAD, y, rcPanel.right - PANEL_PAD, y + ITEM_CY };
        return rc;
    }

    INT HitTest(POINT pt)
    {
        for (UINT i = 0; i < m_cItems; i++)
        {
            RECT rc = ItemRect(i);
            if (PtInRect(&rc, pt))
                return (INT)i;
        }
        return -1;
    }

    /* Showing and hiding *******************************************************/

    virtual INT AnchorX() { return 0; }

    VOID Show()
    {
        RECT rcTray = AeroTrayRect(m_hwndTray);

        if (IsOpen())
            return;

        AeroUserTileWake();

        AeroApplyGlass(m_hWnd);
        m_xScreen = rcTray.left + AnchorX();
        m_yFrom = m_bClosing ? CurrentTop() : rcTray.top;
        m_yTo = rcTray.top - m_cy;
        m_bOpen = TRUE;
        m_bClosing = FALSE;
        m_iHot = -1;

        //# Under the taskbar in z order, so it comes out from behind it
        SetWindowPos(m_hwndTray, m_xScreen, m_yFrom, m_cx, m_cy, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        ::SetWindowPos(m_hwndTray, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetForegroundWindow(m_hWnd);
        SetFocus();
        OnShown();

        //# Rounded top corners; the bottom sits on the taskbar and stays square
        AeroSetCorners(m_hWnd, CORNER, AC_TOPLEFT | AC_TOPRIGHT);

        m_dwSlideStart = GetTickCount();
        SetTimer(SLIDE_TIMER, SLIDE_TICK_MS, NULL);
        Invalidate(FALSE);
    }

    VOID Hide()
    {
        RECT rcTray;

        if (!m_bOpen || m_bClosing)
            return;

        CloseSubMenu();
        rcTray = AeroTrayRect(m_hwndTray);
        m_bClosing = TRUE;
        m_yFrom = CurrentTop();
        m_yTo = rcTray.top;
        m_dwSlideStart = GetTickCount();
        SetTimer(SLIDE_TIMER, SLIDE_TICK_MS, NULL);
        OnHidden();
    }

    VOID Toggle()
    {
        if (IsOpen())
            Hide();
        else
            Show();
    }

    INT CurrentTop()
    {
        RECT rc;
        GetWindowRect(&rc);
        return rc.top;
    }

    virtual VOID OnShown() {}
    virtual VOID OnHidden() {}

    LRESULT OnTimer(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        if (wParam == HOVER_TIMER)
        {
            POINT pt;
            INT i;

            if (!m_bSubOpen)
            {
                KillTimer(HOVER_TIMER);
                return 0;
            }

            GetCursorPos(&pt);
            ScreenToClient(&pt);
            i = HitTest(pt);
            if (i >= 0 && i != m_iSubItem)
            {
                SetHot(i);
                if (m_pItems[i].bArrow)
                    OnItem((UINT)i);
                else
                    CloseSubMenu();
            }
            return 0;
        }

        if (wParam != SLIDE_TIMER)
        {
            bHandled = FALSE;
            return 0;
        }

        INT iTotal = m_bClosing ? SLIDE_OUT_MS : SLIDE_IN_MS;
        INT iT = (INT)(GetTickCount() - m_dwSlideStart);
        INT y = EaseOut(iT, iTotal, m_yFrom, m_yTo);

        SetWindowPos(NULL, m_xScreen, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

        if (iT >= iTotal)
        {
            KillTimer(SLIDE_TIMER);
            if (m_bClosing)
            {
                ShowWindow(SW_HIDE);
                m_bOpen = FALSE;
                m_bClosing = FALSE;
            }
        }
        return 0;
    }

    /* Sub menus ****************************************************************/

    //# Cascading menus next to an item are shell menu bands: a folder
    //# (Programs) or a list of commands (Settings). shell32 draws them in
    //# the Aero colours
    VOID PopupBand(UINT iItem, IShellMenu *pShellMenu)
    {
        CComPtr<IBandSite> pBandSite;
        CComPtr<IDeskBar> pDeskBar;

        if (FAILED(CoCreateInstance(CLSID_MenuBandSite, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARG(IBandSite, &pBandSite))) ||
            FAILED(CoCreateInstance(CLSID_MenuDeskBar, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARG(IDeskBar, &pDeskBar))) ||
            FAILED(pDeskBar->SetClient(pBandSite)) ||
            FAILED(pBandSite->AddBand(pShellMenu)) ||
            FAILED(pDeskBar->QueryInterface(IID_PPV_ARG(IMenuPopup, &m_pSubMenu))))
            return;

        if (!m_pSite && SUCCEEDED(CComObject<CAeroFolderSite>::CreateInstance(&m_pSite)))
            m_pSite->AddRef();
        if (m_pSite)
        {
            m_pSite->m_pOwner = this;
            m_pSite->m_hwndOwner = m_hWnd;
            IUnknown_SetSite(m_pSubMenu, static_cast<IMenuPopup*>(m_pSite));
        }

        RECT rcItem = ItemRect(iItem);
        MapWindowPoints(NULL, (LPPOINT)&rcItem, 2);
        POINTL pt = { rcItem.right + PAD, rcItem.top };
        RECTL rcExclude = { rcItem.left, rcItem.top, rcItem.right + PAD, rcItem.bottom };

        m_bSubOpen = TRUE;
        m_iSubItem = (INT)iItem;

        //# The menu band takes the mouse while it is open: watch it ourselves
        SetTimer(HOVER_TIMER, HOVER_TICK_MS, NULL);
        if (FAILED(m_pSubMenu->Popup(&pt, &rcExclude, MPPF_RIGHT | MPPF_ALIGN_RIGHT)))
        {
            m_bSubOpen = FALSE;
            m_iSubItem = -1;
            m_pSubMenu.Release();
        }
    }

    HRESULT NewBand(IShellMenu **ppShellMenu)
    {
        CComObject<CAeroFolderCallback> *pCallback;
        CComPtr<IShellMenu> pShellMenu;
        HRESULT hr;

        hr = CoCreateInstance(CLSID_MenuBand, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARG(IShellMenu, &pShellMenu));
        if (FAILED(hr))
            return hr;
        hr = CComObject<CAeroFolderCallback>::CreateInstance(&pCallback);
        if (FAILED(hr))
            return hr;
        pCallback->AddRef();
        pCallback->m_hwndPanel = m_hWnd;
        hr = pShellMenu->Initialize(pCallback, 0, ANCESTORDEFAULT, SMINIT_VERTICAL);
        pCallback->Release();
        if (FAILED(hr))
            return hr;
        *ppShellMenu = pShellMenu.Detach();
        return S_OK;
    }

    VOID OpenFolderMenu(UINT iItem, INT csidl, INT csidlCommon)
    {
        CComPtr<IShellMenu> pShellMenu;
        CComPtr<IShellFolder> psf, psfDesktop;
        CComHeapPtr<ITEMIDLIST> pidl;

        CloseSubMenu();

        if (FAILED(SHGetFolderLocation(NULL, csidl, NULL, 0, &pidl)) &&
            (!csidlCommon || FAILED(SHGetFolderLocation(NULL, csidlCommon, NULL, 0, &pidl))))
            return;
        if (FAILED(SHGetDesktopFolder(&psfDesktop)) ||
            FAILED(psfDesktop->BindToObject(pidl, NULL, IID_PPV_ARG(IShellFolder, &psf))))
            return;
        if (FAILED(NewBand(&pShellMenu)) ||
            FAILED(pShellMenu->SetShellFolder(psf, pidl, NULL, SMSET_TOP)))
            return;

        PopupBand(iItem, pShellMenu);
    }

    VOID OpenCommandMenu(UINT iItem, const AERO_ITEM *pItems, UINT cItems)
    {
        CComPtr<IShellMenu> pShellMenu;
        HMENU hMenu = CreatePopupMenu();

        CloseSubMenu();

        for (UINT i = 0; i < cItems; i++)
        {
            if (pItems[i].bSepBefore)
                AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(hMenu, MF_STRING, pItems[i].Cmd, AeroStr(pItems[i].pszEn, pItems[i].pszRu));
        }

        if (FAILED(NewBand(&pShellMenu)) || FAILED(pShellMenu->SetMenu(hMenu, m_hWnd, SMSET_TOP)))
        {
            DestroyMenu(hMenu);
            return;
        }

        PopupBand(iItem, pShellMenu);
    }

    VOID CloseSubMenu()
    {
        if (m_pSubMenu)
        {
            CComPtr<IMenuPopup> pSub = m_pSubMenu;
            m_pSubMenu.Release();
            m_bClosingSub = TRUE;
            pSub->OnSelect(MPOS_FULLCANCEL);
            m_bClosingSub = FALSE;
        }
        m_bSubOpen = FALSE;
        m_iSubItem = -1;
    }

    //# The folder menu went away: picked or cancelled
    VOID OnSubMenuClosed(BOOL bExecuted)
    {
        //# We closed it ourselves to open another one
        if (m_bClosingSub)
            return;

        m_iSubItem = -1;
        m_bSubOpen = FALSE;
        m_pSubMenu.Release();
        if (bExecuted || ::GetForegroundWindow() != m_hWnd)
            Hide();
    }

    /* Commands *****************************************************************/

    VOID TrayCommand(UINT uCmd)
    {
        ::PostMessageW(m_hwndTray, WM_COMMAND, uCmd, 0);
    }

    static VOID OpenShellPath(LPCWSTR pszPath)
    {
        ShellExecuteW(NULL, NULL, L"explorer.exe", pszPath, NULL, SW_SHOWNORMAL);
    }

    VOID Execute(AERO_CMD Cmd)
    {
        WCHAR szPath[MAX_PATH];

        switch (Cmd)
        {
            case AC_SEARCH:         Hide(); TrayCommand(TRAYCMD_SEARCH_FILES); break;
            case AC_HELP:           Hide(); TrayCommand(TRAYCMD_HELP_AND_SUPPORT); break;
            case AC_RUN:            Hide(); TrayCommand(TRAYCMD_RUN_DIALOG); break;
            case AC_CONTROLPANEL:   Hide(); TrayCommand(TRAYCMD_CONTROL_PANEL); break;
            case AC_PRINTERS:       Hide(); TrayCommand(TRAYCMD_PRINTERS_AND_FAXES); break;
            case AC_TASKBARPROPS:   Hide(); TrayCommand(TRAYCMD_TASKBAR_PROPERTIES); break;
            case AC_LOGOFF:         Hide(); TrayCommand(TRAYCMD_LOGOFF_DIALOG); break;
            case AC_SHUTDOWN:       Hide(); TrayCommand(TRAYCMD_SHUTDOWN_DIALOG); break;
            case AC_SWITCHUSER:     Hide(); TrayCommand(TRAYCMD_LOGOFF_DIALOG); break;
            case AC_LOCK:           Hide(); LockWorkStation(); break;
            case AC_NETCONNECTIONS:
                Hide();
                OpenShellPath(L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\::{21EC2020-3AEA-1069-A2DD-08002B30309D}\\::{7007ACC7-3202-11D1-AAD2-00805FC1270E}");
                break;
            case AC_MYDOCS:
                Hide();
                if (SHGetSpecialFolderPathW(NULL, szPath, CSIDL_PERSONAL, FALSE))
                    ShellExecuteW(NULL, NULL, szPath, NULL, NULL, SW_SHOWNORMAL);
                break;
            case AC_MYCOMPUTER:
                Hide();
                OpenShellPath(L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}");
                break;
            case AC_NETWORK:
                Hide();
                OpenShellPath(L"::{208D2C60-3AEA-1069-A2D7-08002B30309D}");
                break;
            case AC_THEME:
                //# Everything with glass follows the tray
                AeroSetDark(!AeroIsDark());
                ::SendMessageW(m_hwndTray, TWM_AEROCHANGED, 0, 0);
                break;
            default:
                break;
        }

        //# A command picked anywhere closes the whole start menu
        if (Cmd != AC_THEME)
            AeroStartHide();
    }

    virtual VOID OnItem(UINT iItem)
    {
        Execute(m_pItems[iItem].Cmd);
    }

    /* Painting *****************************************************************/

    virtual VOID PaintHeader(HDC hdc) {}
    virtual VOID PaintFooter(HDC hdc) {}
    virtual VOID PaintPanelTop(HDC hdc, const RECT *prcPanel) {}

    VOID PaintItems(HDC hdc)
    {
        RECT rcPanel = PanelRect();

        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, AeroGetFont(FALSE));

        for (UINT i = 0; i < m_cItems; i++)
        {
            const AERO_ITEM *pItem = &m_pItems[i];
            RECT rc = ItemRect(i);

            if (pItem->bSepBefore)
            {
                RECT rcSep = { rcPanel.left + 10, rc.top - 4, rcPanel.right - 10, rc.top - 3 };
                COLORREF crOld = SetBkColor(hdc, AeroIsDark() ? RGB(44, 45, 50) : RGB(224, 224, 224));
                ExtTextOutW(hdc, 0, 0, ETO_OPAQUE, &rcSep, NULL, 0, NULL);
                SetBkColor(hdc, crOld);
            }

            if ((INT)i == m_iHot)
                AeroFillRound(hdc, &rc, 3, AeroPanelHot(), AeroPanelHot());

            AeroDrawGlyph(hdc, pItem->iIcon, rc.left + 8, rc.top + (ITEM_CY - 16) / 2, 16, AeroAccent());

            RECT rcText = { rc.left + 34, rc.top, rc.right - 18, rc.bottom };
            SetTextColor(hdc, AeroPanelText());
            DrawTextW(hdc, AeroStr(pItem->pszEn, pItem->pszRu), -1, &rcText,
                      DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);

            if (pItem->bArrow)
            {
                RECT rcArrow = { rc.right - 18, rc.top, rc.right - 6, rc.bottom };
                SetTextColor(hdc, AeroPanelTextDim());
                DrawTextW(hdc, L"\x203A", 1, &rcArrow, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
            }
        }
    }

    LRESULT OnPaint(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        PAINTSTRUCT ps;
        RECT rc = { 0, 0, m_cx, m_cy };
        HDC hdcWnd = wParam ? (HDC)wParam : BeginPaint(&ps);
        HDC hdc = CreateCompatibleDC(hdcWnd);
        HBITMAP hbm = CreateCompatibleBitmap(hdcWnd, m_cx, m_cy);
        HGDIOBJ hbmOld = SelectObject(hdc, hbm);
        HGDIOBJ hfOld = SelectObject(hdc, AeroGetFont(FALSE));

        AeroFillGlass(hdc, &rc);
        AeroDrawEdgeTop(hdc, &rc);

        PaintHeader(hdc);

        RECT rcPanel = PanelRect();
        AeroFillRound(hdc, &rcPanel, 4, AeroPanel(),
                      AeroIsDark() ? RGB(48, 50, 58) : RGB(150, 175, 205));
        PaintPanelTop(hdc, &rcPanel);
        PaintItems(hdc);
        PaintFooter(hdc);

        BitBlt(hdcWnd, 0, 0, m_cx, m_cy, hdc, 0, 0, SRCCOPY);
        SelectObject(hdc, hfOld);
        SelectObject(hdc, hbmOld);
        DeleteObject(hbm);
        DeleteDC(hdc);

        if (!wParam)
            EndPaint(&ps);
        return 0;
    }

    LRESULT OnEraseBkgnd(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        return TRUE;
    }

    /* Input ********************************************************************/

    VOID SetHot(INT iHot)
    {
        if (iHot == m_iHot)
            return;
        m_iHot = iHot;
        Invalidate(FALSE);
    }

    LRESULT OnMouseMove(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, m_hWnd, 0 };

        TrackMouseEvent(&tme);
        INT iHot = HitTest(pt);
        SetHot(iHot);

        //# Cascades open on hover, right away, and close when moving on
        if (iHot >= 0 && iHot != m_iSubItem)
        {
            if (m_pItems[iHot].bArrow)
                OnItem((UINT)iHot);
            else if (m_bSubOpen)
                CloseSubMenu();
        }
        return 0;
    }

    LRESULT OnMouseLeave(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        if (!m_bSubOpen)
            SetHot(-1);
        return 0;
    }

    //# A click is a press and a release on the same thing, the menu at rest:
    //# a release left over from opening it, or one slid under the cursor,
    //# never runs anything
    LRESULT OnLButtonDown(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };

        if (m_bClosing || (INT)(GetTickCount() - m_dwSlideStart) < SLIDE_IN_MS)
            m_iDown = -2;
        else
            m_iDown = HitTest(pt);
        return 0;
    }

    LRESULT OnLButtonUp(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        INT i = HitTest(pt), iDown = m_iDown;

        m_iDown = -2;
        if (iDown == -2 || i != iDown || m_bClosing)
            return 0;
        if (i >= 0)
            OnItem((UINT)i);
        else
            OnClickElsewhere(pt);
        return 0;
    }

    virtual VOID OnClickElsewhere(POINT pt) {}

    LRESULT OnKeyDown(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        switch (wParam)
        {
            case VK_ESCAPE:
                Hide();
                break;
            case VK_DOWN:
                SetHot((m_iHot + 1) % (INT)m_cItems);
                break;
            case VK_UP:
                SetHot(m_iHot <= 0 ? (INT)m_cItems - 1 : m_iHot - 1);
                break;
            case VK_RIGHT:
            case VK_RETURN:
                if (m_iHot >= 0)
                    OnItem((UINT)m_iHot);
                break;
        }
        return 0;
    }

    //# Clicking anywhere else closes it, like a menu
    LRESULT OnActivate(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        if (LOWORD(wParam) == WA_INACTIVE && !m_bSubOpen && !IsRelatedWindow((HWND)lParam))
            Hide();
        return 0;
    }

    virtual BOOL IsRelatedWindow(HWND hwnd) { return FALSE; }

    LRESULT OnMouseActivate(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        return MA_ACTIVATE;
    }

    BEGIN_MSG_MAP(CAeroPanel)
        if (ProcessExtra(hWnd, uMsg, wParam, lParam, lResult))
            return TRUE;
        MESSAGE_HANDLER(WM_PAINT, OnPaint)
        MESSAGE_HANDLER(WM_PRINTCLIENT, OnPaint)
        MESSAGE_HANDLER(WM_ERASEBKGND, OnEraseBkgnd)
        MESSAGE_HANDLER(WM_TIMER, OnTimer)
        MESSAGE_HANDLER(WM_MOUSEMOVE, OnMouseMove)
        MESSAGE_HANDLER(WM_MOUSELEAVE, OnMouseLeave)
        MESSAGE_HANDLER(WM_LBUTTONDOWN, OnLButtonDown)
        MESSAGE_HANDLER(WM_LBUTTONUP, OnLButtonUp)
        MESSAGE_HANDLER(WM_KEYDOWN, OnKeyDown)
        MESSAGE_HANDLER(WM_ACTIVATE, OnActivate)
        MESSAGE_HANDLER(WM_MOUSEACTIVATE, OnMouseActivate)
        MESSAGE_HANDLER(WM_CLOSE, OnClose)
        MESSAGE_HANDLER(WM_COMMAND, OnCommand)
    END_MSG_MAP()

    //# Commands picked in a cascade (Settings)
    LRESULT OnCommand(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        //# Not the notifications of the search box
        if (lParam == 0 && LOWORD(wParam) != AC_NONE)
            Execute((AERO_CMD)LOWORD(wParam));
        return 0;
    }

    //# Alt+F4 on an open menu closes the menu, never the window: the tray
    //# keeps using it
    LRESULT OnClose(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        Hide();
        return 0;
    }

    //# Room for the subclasses
    virtual BOOL ProcessExtra(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, LRESULT& lResult) { return FALSE; }
};

STDMETHODIMP CAeroFolderSite::OnSelect(DWORD dwSelectType)
{
    if (m_pOwner && (dwSelectType == MPOS_EXECUTE || dwSelectType == MPOS_FULLCANCEL))
        m_pOwner->OnSubMenuClosed(dwSelectType == MPOS_EXECUTE);
    return S_OK;
}

STDMETHODIMP CAeroFolderSite::SetSubMenu(IMenuPopup *pmp, BOOL fSet)
{
    if (!fSet && m_pOwner)
        m_pOwner->OnSubMenuClosed(FALSE);
    return S_OK;
}

/* Start menu ******************************************************************/

static const AERO_ITEM g_StartItems[] =
{
    { AC_PROGRAMS,  SHI_PROGRAMS,       L"Programs",            L"Программы",           TRUE,  FALSE },
    { AC_SETTINGS,  SHI_SETTINGS,       L"Settings",            L"Параметры",           TRUE,  FALSE },
    { AC_SEARCH,    SHI_SEARCH,         L"Search",              L"Поиск",               FALSE, FALSE },
    { AC_RUN,       SHI_RUN,            L"Run...",              L"Выполнить...",        FALSE, FALSE },
};

static const AERO_ITEM g_SettingsItems[] =
{
    { AC_CONTROLPANEL,      0, L"Control Panel",            L"Панель управления",       FALSE, FALSE },
    { AC_NETCONNECTIONS,    0, L"Network Connections",      L"Сетевые подключения",     FALSE, FALSE },
    { AC_PRINTERS,          0, L"Printers and Faxes",       L"Принтеры и факсы",        FALSE, FALSE },
    { AC_TASKBARPROPS,      0, L"Taskbar and Start Menu",   L"Панель задач и меню Пуск", FALSE, FALSE },
};

class CAeroStartMenu : public CAeroPanel
{
    HWND m_hwndStartButton = NULL;
    HWND m_hwndSearch = NULL;
    WNDPROC m_pfnEditProc = NULL;
    HBRUSH m_hbrPanel = NULL;

    enum { SEARCH_CY = 24 };

public:
    CAeroStartMenu()
    {
        m_pItems = g_StartItems;
        m_cItems = _countof(g_StartItems);
        m_cx = 240;
        m_cy = 224;
        m_cyFooter = 0;
    }

    HWND CreateStart(HWND hwndTray, HWND hwndStartButton)
    {
        m_hwndStartButton = hwndStartButton;
        if (!CreatePanel(hwndTray))
            return NULL;

        //# The search box at the bottom of the list
        RECT rc = SearchRect();
        m_hwndSearch = CreateWindowExW(0, WC_EDITW, NULL, WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                       rc.left + 8, rc.top + 4, rc.right - rc.left - 30, rc.bottom - rc.top - 8,
                                       m_hWnd, NULL, hExplorerInstance, NULL);
        if (m_hwndSearch)
        {
            ::SendMessageW(m_hwndSearch, WM_SETFONT, (WPARAM)AeroGetFont(FALSE), FALSE);
            ::SendMessageW(m_hwndSearch, EM_SETCUEBANNER, TRUE,
                           (LPARAM)AeroStr(L"Search programs and files", L"Найти программы и файлы"));
            ::SetWindowLongPtrW(m_hwndSearch, GWLP_USERDATA, (LONG_PTR)this);
            m_pfnEditProc = (WNDPROC)::SetWindowLongPtrW(m_hwndSearch, GWLP_WNDPROC, (LONG_PTR)SearchProc);
        }
        return m_hWnd;
    }

    RECT SearchRect()
    {
        RECT rcPanel = PanelRect();
        RECT rc = { rcPanel.left + PANEL_PAD + 2, rcPanel.bottom - PANEL_PAD - SEARCH_CY - 2,
                    rcPanel.right - PANEL_PAD - 2, rcPanel.bottom - PANEL_PAD - 2 };
        return rc;
    }

    INT HeaderTextHeight() override { return HEADER_TEXT_CY + 7; }

    INT AnchorX() override { return 2; }

    VOID OnShown() override
    {
        ::SendMessageW(m_hwndStartButton, BM_SETSTATE, TRUE, 0);
        if (m_hwndSearch)
        {
            ::SetWindowTextW(m_hwndSearch, L"");
            ::SetFocus(m_hwndSearch);
        }
    }

    VOID OnHidden() override
    {
        ::SendMessageW(m_hwndStartButton, BM_SETSTATE, FALSE, 0);
    }

    BOOL IsRelatedWindow(HWND hwnd) override
    {
        WCHAR szClass[64];

        if (hwnd == m_hwndStartButton || hwnd == m_hwndSearch)
            return TRUE;

        //# The user tile and menu go with the start menu
        return hwnd && GetClassNameW(hwnd, szClass, _countof(szClass)) &&
               (!wcscmp(szClass, L"NocturnalAeroPanel") || !wcscmp(szClass, L"NocturnalAeroUserTile"));
    }

    VOID PaintPanelTop(HDC hdc, const RECT *prcPanel) override
    {
        RECT rc = { prcPanel->left + PANEL_PAD + 6, prcPanel->top + PANEL_PAD,
                    prcPanel->right - PANEL_PAD, prcPanel->top + PANEL_PAD + HEADER_TEXT_CY };
        RECT rcSep = { prcPanel->left + 10, rc.bottom + 3, prcPanel->right - 10, rc.bottom + 4 };

        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, AeroPanelTextDim());
        DrawTextW(hdc, AeroStr(L"No recent programs", L"Нет недавних программ"), -1, &rc,
                  DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);

        COLORREF crOld = SetBkColor(hdc, AeroIsDark() ? RGB(44, 45, 50) : RGB(224, 224, 224));
        ExtTextOutW(hdc, 0, 0, ETO_OPAQUE, &rcSep, NULL, 0, NULL);
        SetBkColor(hdc, crOld);
    }

    VOID PaintFooter(HDC hdc) override
    {
        RECT rc = SearchRect();
        RECT rcIcon = { rc.right - 22, rc.top, rc.right - 4, rc.bottom };
        AeroFillRound(hdc, &rc, 3, AeroPanel(), AeroIsDark() ? RGB(60, 62, 70) : RGB(190, 190, 190));
        AeroDrawGlyph(hdc, SHI_SEARCH, rcIcon.left, rc.top + (rc.bottom - rc.top - 16) / 2, 16, AeroPanelTextDim());
    }

    VOID OnItem(UINT iItem) override
    {
        switch (m_pItems[iItem].Cmd)
        {
            case AC_PROGRAMS:
                OpenFolderMenu(iItem, CSIDL_PROGRAMS, CSIDL_COMMON_PROGRAMS);
                break;
            case AC_DOCUMENTS:
                OpenFolderMenu(iItem, CSIDL_RECENT, 0);
                break;
            case AC_SETTINGS:
                OpenCommandMenu(iItem, g_SettingsItems, _countof(g_SettingsItems));
                break;
            default:
                Execute(m_pItems[iItem].Cmd);
                break;
        }
    }

    //# Enter runs what was typed, like the Run box; nothing found opens search
    VOID RunSearch()
    {
        WCHAR szText[MAX_PATH];

        if (!::GetWindowTextW(m_hwndSearch, szText, _countof(szText)) || !szText[0])
            return;

        Hide();
        if ((INT_PTR)ShellExecuteW(NULL, NULL, szText, NULL, NULL, SW_SHOWNORMAL) <= 32)
            TrayCommand(TRAYCMD_SEARCH_FILES);
    }

    static LRESULT CALLBACK SearchProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
    {
        CAeroStartMenu *pThis = (CAeroStartMenu *)::GetWindowLongPtrW(hwnd, GWLP_USERDATA);

        if (uMsg == WM_KEYDOWN)
        {
            if (wParam == VK_RETURN)
            {
                pThis->RunSearch();
                return 0;
            }
            if (wParam == VK_ESCAPE || wParam == VK_UP || wParam == VK_DOWN)
            {
                ::SetFocus(pThis->m_hWnd);
                return ::SendMessageW(pThis->m_hWnd, uMsg, wParam, lParam);
            }
        }
        else if (uMsg == WM_CHAR && (wParam == VK_RETURN || wParam == VK_ESCAPE))
        {
            return 0;
        }
        else if (uMsg == WM_KILLFOCUS)
        {
            HWND hwndTo = (HWND)wParam;
            if (hwndTo != pThis->m_hWnd && !pThis->m_bSubOpen && ::GetAncestor(hwndTo, GA_ROOT) != pThis->m_hWnd)
                ::PostMessageW(pThis->m_hWnd, WM_ACTIVATE, WA_INACTIVE, (LPARAM)hwndTo);
        }
        return CallWindowProcW(pThis->m_pfnEditProc, hwnd, uMsg, wParam, lParam);
    }

    BOOL ProcessExtra(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, LRESULT& lResult) override
    {
        if (uMsg == WM_CTLCOLOREDIT)
        {
            HDC hdc = (HDC)wParam;

            if (m_hbrPanel)
                DeleteObject(m_hbrPanel);
            m_hbrPanel = CreateSolidBrush(AeroPanel());
            SetTextColor(hdc, AeroPanelText());
            SetBkColor(hdc, AeroPanel());
            lResult = (LRESULT)m_hbrPanel;
            return TRUE;
        }
        return FALSE;
    }
};

/* User menu *******************************************************************/

static const AERO_ITEM g_UserItems[] =
{
    { AC_MYDOCS,        SHI_MY_DOCUMENTS,   L"My Documents",    L"Мои документы",       FALSE, FALSE },
    { AC_MYCOMPUTER,    SHI_MY_COMPUTER,    L"My Computer",     L"Мой компьютер",       FALSE, FALSE },
    { AC_NETWORK,       SHI_NETWORK,        L"Network",         L"Сеть",                FALSE, FALSE },
    { AC_CONTROLPANEL,  SHI_CONTROL_PANEL,  L"Control Panel",   L"Панель управления",   FALSE, FALSE },
    { AC_PRINTERS,      SHI_PRINTERS,       L"Devices",         L"Устройства",          FALSE, FALSE },
    { AC_THEME,         SHI_THEME,          L"Light theme",     L"Светлая тема",        FALSE, TRUE  },
    { AC_SWITCHUSER,    SHI_USERS,          L"Switch user",     L"Сменить пользователя", FALSE, TRUE },
    { AC_LOCK,          SHI_LOCK,           L"Lock",            L"Заблокировать",       FALSE, FALSE },
    { AC_LOGOFF,        SHI_LOGOFF,         L"Log off",         L"Выйти из системы",    FALSE, FALSE },
};

class CAeroUserMenu : public CAeroPanel
{
    HWND m_hwndTile = NULL;
    INT m_xAnchor = 0;
    BOOL m_bShutdownHot = FALSE;
    WCHAR m_szUser[128] = L"";
    AERO_ITEM m_Items[_countof(g_UserItems)];

    enum { HEADER_CY = 40, FOOTER_CY = 32 };

public:
    CAeroUserMenu()
    {
        memcpy(m_Items, g_UserItems, sizeof(m_Items));
        m_pItems = m_Items;
        m_cItems = _countof(m_Items);
        m_cx = 220;
        m_cy = 400;
        m_cyHeader = HEADER_CY;
        m_cyFooter = FOOTER_CY;
    }

    VOID SetTile(HWND hwndTile, INT xAnchor)
    {
        m_hwndTile = hwndTile;
        m_xAnchor = xAnchor;
    }

    INT AnchorX() override { return m_xAnchor; }

    BOOL IsRelatedWindow(HWND hwnd) override { return hwnd == m_hwndTile; }

    VOID OnShown() override
    {
        DWORD cch = _countof(m_szUser);
        if (!GetCurrentLoggedOnUserName(m_szUser, cch))
            StringCchCopyW(m_szUser, _countof(m_szUser), AeroStr(L"User", L"Пользователь"));

        //# The theme item names the other theme
        for (UINT i = 0; i < m_cItems; i++)
        {
            if (m_Items[i].Cmd == AC_THEME)
            {
                m_Items[i].pszEn = AeroIsDark() ? L"Light theme" : L"Dark theme";
                m_Items[i].pszRu = AeroIsDark() ? L"Светлая тема" : L"Тёмная тема";
            }
        }

        //# Height follows the items
        RECT rcLast = ItemRect(m_cItems - 1);
        INT cy = rcLast.bottom + PANEL_PAD + PAD + m_cyFooter;
        if (cy != m_cy)
        {
            m_cy = cy;
            RECT rcTray = AeroTrayRect(m_hwndTray);
            m_yTo = rcTray.top - m_cy;
            SetWindowPos(NULL, 0, 0, m_cx, m_cy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }

    VOID OnHidden() override
    {
        ::SendMessageW(m_hwndTile, BM_SETSTATE, FALSE, 0);

        //# Back to the start menu, so a click outside still closes it
        AeroStartFocus();
    }

    VOID PaintHeader(HDC hdc) override
    {
        RECT rcIcon = { PAD + 2, PAD, PAD + 2 + 30, PAD + 30 };
        RECT rcName = { PAD + 40, PAD - 1, m_cx - PAD, PAD + 16 };
        RECT rcRole = { PAD + 40, PAD + 15, m_cx - PAD, PAD + 31 };
        AeroDrawGlyph(hdc, SHI_USER, rcIcon.left + 3, rcIcon.top + 3, 24, AeroText());

        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, AeroGetFont(TRUE));
        SetTextColor(hdc, AeroText());
        DrawTextW(hdc, m_szUser, -1, &rcName, DT_SINGLELINE | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);

        SelectObject(hdc, AeroGetFont(FALSE));
        SetTextColor(hdc, AeroTextDim());
        DrawTextW(hdc, IsUserAnAdmin() ? AeroStr(L"Administrator", L"Администратор")
                                       : AeroStr(L"Standard user", L"Пользователь"),
                  -1, &rcRole, DT_SINGLELINE | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    RECT ShutdownRect()
    {
        RECT rc = { PAD, m_cy - PAD - (FOOTER_CY - 6), m_cx - PAD, m_cy - PAD };
        return rc;
    }

    VOID PaintFooter(HDC hdc) override
    {
        RECT rc = ShutdownRect();
        if (m_bShutdownHot)
            AeroFillRound(hdc, &rc, 4, RGB(200, 53, 43), RGB(220, 90, 80));
        else
            AeroDrawPill(hdc, &rc, 4, AS_NORMAL);

        SIZE sz;
        LPCWSTR psz = AeroStr(L"Shut down", L"Завершение работы");
        GetTextExtentPoint32W(hdc, psz, lstrlenW(psz), &sz);
        INT x = (rc.left + rc.right - (sz.cx + 22)) / 2;

        AeroDrawGlyph(hdc, SHI_SHUTDOWN, x, rc.top + (rc.bottom - rc.top - 16) / 2, 16, AeroText());

        RECT rcText = { x + 22, rc.top, rc.right, rc.bottom };
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, AeroText());
        DrawTextW(hdc, psz, -1, &rcText, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
    }

    VOID OnClickElsewhere(POINT pt) override
    {
        RECT rc = ShutdownRect();
        if (PtInRect(&rc, pt))
            Execute(AC_SHUTDOWN);
    }

    BOOL ProcessExtra(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, LRESULT& lResult) override
    {
        if (uMsg == WM_MOUSEMOVE || uMsg == WM_MOUSELEAVE)
        {
            POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            RECT rc = ShutdownRect();
            BOOL bHot = (uMsg == WM_MOUSEMOVE) && PtInRect(&rc, pt);

            if (bHot != m_bShutdownHot)
            {
                m_bShutdownHot = bHot;
                Invalidate(FALSE);
            }
        }
        return FALSE;
    }

    VOID OnItem(UINT iItem) override
    {
        Execute(m_pItems[iItem].Cmd);
        if (m_pItems[iItem].Cmd == AC_THEME)
        {
            OnShown();
            Invalidate(FALSE);
        }
    }
};

/* User tile *******************************************************************/

//# A small glass tile hidden under the taskbar next to the start menu. It
//# comes out when the pointer is near it on the taskbar; a click opens the
//# user menu
class CAeroUserTile :
    public CWindowImpl<CAeroUserTile, CWindow, CWinTraits<WS_POPUP, WS_EX_TOOLWINDOW | WS_EX_TOPMOST> >
{
    HWND m_hwndTray = NULL;
    CAeroUserMenu *m_pMenu = NULL;
    INT m_xOffset = 248;
    BOOL m_bOut = FALSE;
    BOOL m_bHot = FALSE;
    BOOL m_bPressed = FALSE;
    DWORD m_dwLeft = 0;
    DWORD m_dwSlideStart = 0;
    INT m_yFrom = 0, m_yTo = 0;
    BOOL m_bSliding = FALSE;

public:
    DECLARE_WND_CLASS_EX(L"NocturnalAeroUserTile", CS_DBLCLKS, COLOR_WINDOW)

    HWND CreateTile(HWND hwndTray, CAeroUserMenu *pMenu)
    {
        m_hwndTray = hwndTray;
        m_pMenu = pMenu;
        Create(NULL, rcDefault, NULL);
        if (m_hWnd)
        {
            AeroApplyGlass(m_hWnd);
            AeroSetCorners(m_hWnd, 8, AC_ALL);
            SetTimer(TILE_POLL_TIMER, TILE_POLL_MS, NULL);
            m_pMenu->SetTile(m_hWnd, m_xOffset + TILE_SIZE + 6);
        }
        return m_hWnd;
    }

    RECT ZoneRect()
    {
        RECT rcTray = AeroTrayRect(m_hwndTray);
        RECT rc = { rcTray.left + m_xOffset - (TILE_ZONE_CX - TILE_SIZE) / 2, rcTray.top,
                    rcTray.left + m_xOffset + TILE_SIZE + (TILE_ZONE_CX - TILE_SIZE) / 2, rcTray.bottom };
        return rc;
    }

    VOID SlideTo(BOOL bOut)
    {
        RECT rcTray = AeroTrayRect(m_hwndTray);

        if (bOut == m_bOut)
            return;

        m_bOut = bOut;
        m_yFrom = m_bSliding ? CurrentTop() : (bOut ? rcTray.top : rcTray.top - TILE_SIZE - 6);
        m_yTo = bOut ? rcTray.top - TILE_SIZE - 6 : rcTray.top;

        if (bOut)
        {
            AeroApplyGlass(m_hWnd);
            SetWindowPos(m_hwndTray, rcTray.left + m_xOffset, m_yFrom, TILE_SIZE, TILE_SIZE,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);
            ::SetWindowPos(m_hwndTray, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }

        m_bSliding = TRUE;
        m_dwSlideStart = GetTickCount();
        SetTimer(SLIDE_TIMER, SLIDE_TICK_MS, NULL);
    }

    INT CurrentTop()
    {
        RECT rc;
        GetWindowRect(&rc);
        return rc.top;
    }

    LRESULT OnTimer(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        if (wParam == SLIDE_TIMER)
        {
            INT iTotal = m_bOut ? SLIDE_IN_MS : SLIDE_OUT_MS;
            INT iT = (INT)(GetTickCount() - m_dwSlideStart);
            RECT rcTray = AeroTrayRect(m_hwndTray);

            SetWindowPos(NULL, rcTray.left + m_xOffset, EaseOut(iT, iTotal, m_yFrom, m_yTo), 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            if (iT >= iTotal)
            {
                KillTimer(SLIDE_TIMER);
                m_bSliding = FALSE;
                if (!m_bOut)
                    ShowWindow(SW_HIDE);
            }
            return 0;
        }

        if (wParam == TILE_POLL_TIMER)
        {
            POINT pt;
            RECT rcZone = ZoneRect(), rcTile;
            BOOL bNear;

            if (!AeroIsOn() || !::IsWindowVisible(m_hwndTray))
                return 0;

            //# Nothing open and the tile tucked away: sleep until a menu opens
            if (!AeroStartIsOpen() && !m_pMenu->IsOpen() && !m_bOut && !m_bSliding)
            {
                KillTimer(TILE_POLL_TIMER);
                return 0;
            }

            GetCursorPos(&pt);
            GetWindowRect(&rcTile);
            //# Only while the start menu is open, or the user menu itself
            bNear = (AeroStartIsOpen() && (PtInRect(&rcZone, pt) || (m_bOut && PtInRect(&rcTile, pt)))) ||
                    m_pMenu->IsOpen();

            if (bNear)
            {
                m_dwLeft = 0;
                SlideTo(TRUE);
            }
            else if (m_bOut)
            {
                if (!m_dwLeft)
                    m_dwLeft = GetTickCount();
                else if (GetTickCount() - m_dwLeft >= TILE_HIDE_DELAY_MS)
                    SlideTo(FALSE);
            }
            return 0;
        }

        bHandled = FALSE;
        return 0;
    }

    LRESULT OnPaint(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        PAINTSTRUCT ps;
        RECT rc = { 0, 0, TILE_SIZE, TILE_SIZE };
        HDC hdc = wParam ? (HDC)wParam : BeginPaint(&ps);
        AeroFillGlass(hdc, &rc);
        AeroDrawPill(hdc, &rc, 8, m_bPressed ? AS_PRESSED : (m_bHot ? AS_HOT : AS_NORMAL));
        AeroDrawGlyph(hdc, SHI_USER, (TILE_SIZE - 24) / 2, (TILE_SIZE - 24) / 2, 24, AeroText());

        if (!wParam)
            EndPaint(&ps);
        return 0;
    }

    LRESULT OnEraseBkgnd(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        return TRUE;
    }

    LRESULT OnMouseMove(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        if (!m_bHot)
        {
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, m_hWnd, 0 };
            m_bHot = TrackMouseEvent(&tme);
            Invalidate(FALSE);
        }
        return 0;
    }

    LRESULT OnMouseLeave(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        m_bHot = FALSE;
        Invalidate(FALSE);
        return 0;
    }

    LRESULT OnLButtonDown(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        if (m_pMenu->IsOpen())
        {
            m_pMenu->Hide();
            return 0;
        }

        m_bPressed = TRUE;
        Invalidate(FALSE);
        m_pMenu->Show();
        return 0;
    }

    LRESULT OnSetState(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        m_bPressed = (BOOL)wParam;
        Invalidate(FALSE);
        return 0;
    }

    LRESULT OnMouseActivate(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        return MA_NOACTIVATE;
    }

    BEGIN_MSG_MAP(CAeroUserTile)
        MESSAGE_HANDLER(WM_TIMER, OnTimer)
        MESSAGE_HANDLER(WM_PAINT, OnPaint)
        MESSAGE_HANDLER(WM_PRINTCLIENT, OnPaint)
        MESSAGE_HANDLER(WM_ERASEBKGND, OnEraseBkgnd)
        MESSAGE_HANDLER(WM_MOUSEMOVE, OnMouseMove)
        MESSAGE_HANDLER(WM_MOUSELEAVE, OnMouseLeave)
        MESSAGE_HANDLER(WM_LBUTTONDOWN, OnLButtonDown)
        MESSAGE_HANDLER(BM_SETSTATE, OnSetState)
        MESSAGE_HANDLER(WM_MOUSEACTIVATE, OnMouseActivate)
        MESSAGE_HANDLER(WM_CLOSE, OnClose)
    END_MSG_MAP()

    LRESULT OnClose(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled)
    {
        return 0;
    }
};

/* Glue for the tray ***********************************************************/

static CAeroStartMenu *g_pStartMenu;
static CAeroUserMenu *g_pUserMenu;
static CAeroUserTile *g_pUserTile;

BOOL AeroStartCreate(HWND hwndTray, HWND hwndStartButton)
{
    g_pStartMenu = new CAeroStartMenu();
    g_pUserMenu = new CAeroUserMenu();
    g_pUserTile = new CAeroUserTile();

    if (!g_pStartMenu->CreateStart(hwndTray, hwndStartButton) ||
        !g_pUserMenu->CreatePanel(hwndTray) ||
        !g_pUserTile->CreateTile(hwndTray, g_pUserMenu))
    {
        ERR("Aero start menu could not be created\n");
        return FALSE;
    }
    return TRUE;
}

VOID AeroStartFocus(VOID)
{
    if (g_pStartMenu && g_pStartMenu->IsOpen())
        ::SetForegroundWindow(g_pStartMenu->m_hWnd);
}

BOOL AeroStartIsOpen(VOID)
{
    return g_pStartMenu && g_pStartMenu->IsOpen();
}

static VOID AeroUserTileWake(VOID)
{
    if (g_pUserTile && g_pUserTile->m_hWnd)
        g_pUserTile->SetTimer(TILE_POLL_TIMER, TILE_POLL_MS, NULL);
}

VOID AeroStartToggle(VOID)
{
    if (g_pStartMenu)
        g_pStartMenu->Toggle();
}

VOID AeroStartShow(VOID)
{
    if (g_pStartMenu)
        g_pStartMenu->Show();
}

VOID AeroStartHide(VOID)
{
    if (g_pStartMenu)
        g_pStartMenu->Hide();
    if (g_pUserMenu)
        g_pUserMenu->Hide();
}

VOID AeroStartRefresh(VOID)
{
    if (g_pStartMenu && g_pStartMenu->m_hWnd)
    {
        AeroApplyGlass(g_pStartMenu->m_hWnd);
        ::RedrawWindow(g_pStartMenu->m_hWnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
    if (g_pUserMenu && g_pUserMenu->m_hWnd)
    {
        AeroApplyGlass(g_pUserMenu->m_hWnd);
        ::RedrawWindow(g_pUserMenu->m_hWnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
    if (g_pUserTile && g_pUserTile->m_hWnd)
    {
        AeroApplyGlass(g_pUserTile->m_hWnd);
        g_pUserTile->Invalidate(TRUE);
    }
}
