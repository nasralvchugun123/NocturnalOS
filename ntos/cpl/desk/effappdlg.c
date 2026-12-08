/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         NocturnalOS Display Control Panel
 * PURPOSE:         Effects controls of the Appearance page
 * PROGRAMMERS:     Jan Roeloffzen <jroeloffzen@hotmail.com>
 *                  Ismael Ferreras Morezuelas <swyterzone+reactos@gmail.com>
 *                  Copyright 2026 Nasral vchugun
 */

#include "desk.h"

#define NORMAL_ICON_SIZE  32
#define LARGE_ICON_SIZE   48

static INT g_CustomIconSize;

static BOOL
IsChecked(HWND hwndDlg, INT id)
{
    return SendDlgItemMessageW(hwndDlg, id, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

static VOID
SetCheck(HWND hwndDlg, INT id, BOOL bCheck)
{
    SendDlgItemMessageW(hwndDlg, id, BM_SETCHECK, bCheck ? BST_CHECKED : BST_UNCHECKED, 0);
}

static VOID
EffAppearance_Read(HWND hwndDlg, GLOBALS *g)
{
    EFFECTS *e = &g->SchemeAdv.Effects;
    LRESULT state, sel;

    e->bFontSmoothing = IsChecked(hwndDlg, IDC_EFFAPPEARANCE_SMOOTHING);
    sel = SendDlgItemMessageW(hwndDlg, IDC_EFFAPPEARANCE_SMOOTHINGTYPE, CB_GETCURSEL, 0, 0);
    e->uiFontSmoothingType = (sel == CB_ERR) ? FE_FONTSMOOTHINGSTANDARD : (UINT)sel + 1;
    EnableWindow(GetDlgItem(hwndDlg, IDC_EFFAPPEARANCE_SMOOTHINGTYPE), e->bFontSmoothing);

    e->bDropShadow      = IsChecked(hwndDlg, IDC_EFFAPPEARANCE_SETDROPSHADOW);
    e->bDragFullWindows = IsChecked(hwndDlg, IDC_EFFAPPEARANCE_DRAGFULLWINDOWS);
    e->bKeyboardCues    = IsChecked(hwndDlg, IDC_EFFAPPEARANCE_KEYBOARDCUES);
    g->SchemeAdv.bFlatMenus = IsChecked(hwndDlg, IDC_EFFAPPEARANCE_FLATMENUS);

    state = SendDlgItemMessageW(hwndDlg, IDC_EFFAPPEARANCE_LARGEICONS, BM_GETCHECK, 0, 0);
    g->SchemeAdv.iIconSize = (state == BST_UNCHECKED) ? NORMAL_ICON_SIZE :
                             (state == BST_CHECKED) ? LARGE_ICON_SIZE : g_CustomIconSize;
}

static VOID
AddToCombobox(INT Combo, HWND hwndDlg, INT From, INT To)
{
    INT iElement;
    WCHAR szText[80];

    for (iElement = From; iElement <= To; iElement++)
    {
        LoadStringW(hApplet, iElement, szText, _countof(szText));
        SendDlgItemMessageW(hwndDlg, Combo, CB_ADDSTRING, 0, (LPARAM)szText);
    }
}

/* Fill the controls from g->SchemeAdv */
VOID
EffAppearance_Init(HWND hwndDlg, GLOBALS *g)
{
    EFFECTS *e = &g->SchemeAdv.Effects;
    WPARAM state;
    UINT uType;

    SendDlgItemMessageW(hwndDlg, IDC_EFFAPPEARANCE_SMOOTHINGTYPE, CB_RESETCONTENT, 0, 0);
    AddToCombobox(IDC_EFFAPPEARANCE_SMOOTHINGTYPE, hwndDlg, IDS_STANDARDEFFECT, IDS_CLEARTYPEEFFECT);
    uType = (e->uiFontSmoothingType == FE_FONTSMOOTHINGCLEARTYPE) ? 1 : 0;
    SendDlgItemMessageW(hwndDlg, IDC_EFFAPPEARANCE_SMOOTHINGTYPE, CB_SETCURSEL, uType, 0);

    SetCheck(hwndDlg, IDC_EFFAPPEARANCE_SMOOTHING,       e->bFontSmoothing);
    SetCheck(hwndDlg, IDC_EFFAPPEARANCE_SETDROPSHADOW,   e->bDropShadow);
    SetCheck(hwndDlg, IDC_EFFAPPEARANCE_DRAGFULLWINDOWS, e->bDragFullWindows);
    SetCheck(hwndDlg, IDC_EFFAPPEARANCE_KEYBOARDCUES,    e->bKeyboardCues);
    SetCheck(hwndDlg, IDC_EFFAPPEARANCE_FLATMENUS,       g->SchemeAdv.bFlatMenus);

    if (g->SchemeAdv.iIconSize == NORMAL_ICON_SIZE)
    {
        state = BST_UNCHECKED;
    }
    else if (g->SchemeAdv.iIconSize == LARGE_ICON_SIZE)
    {
        state = BST_CHECKED;
    }
    else
    {
        state = BST_INDETERMINATE;
        g_CustomIconSize = g->SchemeAdv.iIconSize;
        SendDlgItemMessageW(hwndDlg, IDC_EFFAPPEARANCE_LARGEICONS, BM_SETSTYLE, BS_AUTO3STATE, TRUE);
    }
    SendDlgItemMessageW(hwndDlg, IDC_EFFAPPEARANCE_LARGEICONS, BM_SETCHECK, state, 0);

    EnableWindow(GetDlgItem(hwndDlg, IDC_EFFAPPEARANCE_SMOOTHINGTYPE), e->bFontSmoothing);
}

/* TRUE when an effect changed */
BOOL
EffAppearance_OnCommand(HWND hwndDlg, GLOBALS *g, WPARAM wParam)
{
    switch (LOWORD(wParam))
    {
        case IDC_EFFAPPEARANCE_SMOOTHING:
        case IDC_EFFAPPEARANCE_LARGEICONS:
        case IDC_EFFAPPEARANCE_SETDROPSHADOW:
        case IDC_EFFAPPEARANCE_DRAGFULLWINDOWS:
        case IDC_EFFAPPEARANCE_KEYBOARDCUES:
        case IDC_EFFAPPEARANCE_FLATMENUS:
            if (HIWORD(wParam) != BN_CLICKED)
                return FALSE;
            break;

        case IDC_EFFAPPEARANCE_SMOOTHINGTYPE:
            if (HIWORD(wParam) != CBN_SELCHANGE)
                return FALSE;
            break;

        default:
            return FALSE;
    }

    EffAppearance_Read(hwndDlg, g);
    return TRUE;
}
