/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         NocturnalOS Display Control Panel
 * FILE:            dll/cpl/desk/appearance.c
 * PURPOSE:         Appearance property page: item colours, sizes, fonts, effects
 *
 * PROGRAMMERS:     Trevor McCort (lycan359@gmail.com)
 *                  Timo Kreuzer (timo[dot]kreuzer[at]web[dot]de)
 *                  Copyright 2026 Nasral vchugun
 */

#include "desk.h"

/* No visual styles here: uxtheme is off, the classic scheme is all there is.
 * g->SchemeAdv is what the controls edit, g->Scheme what was applied last */

static VOID
AppearancePage_UpdatePreview(HWND hwndDlg, GLOBALS *g)
{
    SendDlgItemMessage(hwndDlg, IDC_APPEARANCE_PREVIEW, PVM_UPDATETHEME, 0, (LPARAM)&g->SchemeAdv);
    SendDlgItemMessage(hwndDlg, IDC_APPEARANCE_PREVIEW, PVM_SET_HDC_PREVIEW, 0, 0);
}

static INT_PTR
AppearancePage_OnInit(HWND hwndDlg)
{
    GLOBALS *g;

    g = (GLOBALS*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(GLOBALS));
    if (g == NULL)
        return FALSE;

    SetWindowLongPtr(hwndDlg, DWLP_USER, (LONG_PTR)g);

    g->bInitializing = TRUE;

    if (!LoadCurrentScheme(&g->Scheme))
    {
        g->bInitializing = FALSE;
        return FALSE;
    }

    /* Only to remember the selected classic scheme on Apply */
    g->pThemes = LoadThemes();
    if (g->pThemes && !GetActiveClassicTheme(g->pThemes, &g->ClassicTheme))
    {
        g->ClassicTheme.Theme = g->pThemes;
        g->ClassicTheme.Color = g->pThemes->ColoursList;
        g->ClassicTheme.Size = g->ClassicTheme.Color ? g->ClassicTheme.Color->ChildStyle : NULL;
    }
    if (g->ClassicTheme.Color == NULL)
        g->ClassicTheme.Theme = NULL;
    g->ClassicTheme.ThemeActive = FALSE;
    g->ActiveTheme = g->ClassicTheme;

    g->SchemeAdv = g->Scheme;

    AdvAppearance_Init(hwndDlg, g);
    EffAppearance_Init(hwndDlg, g);
    AppearancePage_UpdatePreview(hwndDlg, g);

    g->bInitializing = FALSE;

    return FALSE;
}

static VOID
AppearancePage_OnDestroy(HWND hwndDlg, GLOBALS *g)
{
    if (g == NULL)
        return;

    AdvAppearance_CleanUp(g);
    if (g->pThemes)
        CleanupThemes(g->pThemes);
    HeapFree(GetProcessHeap(), 0, g);
    SetWindowLongPtr(hwndDlg, DWLP_USER, 0);
}

static VOID
AppearancePage_OnApply(HWND hwndDlg, GLOBALS *g)
{
    if (!g->bSchemeChanged)
        return;

    /* Pick up a face name typed into the font box */
    g->bInitializing = TRUE;
    AdvAppearance_Save(hwndDlg, g);
    g->bInitializing = FALSE;

    g->Scheme = g->SchemeAdv;
    ApplyScheme(&g->Scheme, &g->ActiveTheme);
    g_GlobalData.desktop_color = g->Scheme.crColor[COLOR_DESKTOP];

    /* ApplyScheme mirrors tooltip effects into the scheme */
    g->SchemeAdv = g->Scheme;
    g->bSchemeChanged = FALSE;
}

INT_PTR CALLBACK
AppearancePageProc(HWND hwndDlg, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    GLOBALS *g;
    LPNMHDR lpnm;

    g = (GLOBALS*)GetWindowLongPtr(hwndDlg, DWLP_USER);

    switch (uMsg)
    {
        case WM_INITDIALOG:
            return AppearancePage_OnInit(hwndDlg);

        case WM_DESTROY:
            AppearancePage_OnDestroy(hwndDlg, g);
            break;

        case WM_COMMAND:
            if (g == NULL || g->bInitializing)
                return FALSE;

            if (AdvAppearance_OnCommand(hwndDlg, g, wParam, lParam) ||
                EffAppearance_OnCommand(hwndDlg, g, wParam))
            {
                g->bSchemeChanged = TRUE;
                PropSheet_Changed(GetParent(hwndDlg), hwndDlg);
            }
            return TRUE;

        case WM_NOTIFY:
            if (g == NULL)
                break;

            lpnm = (LPNMHDR)lParam;
            switch (lpnm->code)
            {
                case PSN_APPLY:
                    AppearancePage_OnApply(hwndDlg, g);
                    AppearancePage_UpdatePreview(hwndDlg, g);
                    SetWindowLongPtr(hwndDlg, DWLP_MSGRESULT, (LONG_PTR)PSNRET_NOERROR);
                    return TRUE;

                case PSN_KILLACTIVE:
                    SetWindowLongPtr(hwndDlg, DWLP_MSGRESULT, (LONG_PTR)FALSE);
                    return TRUE;

                case PSN_SETACTIVE:
                    /* The Background page may have changed the desktop colour */
                    if (g->SchemeAdv.crColor[COLOR_DESKTOP] != g_GlobalData.desktop_color)
                    {
                        g->Scheme.crColor[COLOR_DESKTOP] = g_GlobalData.desktop_color;
                        g->SchemeAdv.crColor[COLOR_DESKTOP] = g_GlobalData.desktop_color;
                        AdvAppearance_Refresh(hwndDlg, g);
                        AppearancePage_UpdatePreview(hwndDlg, g);
                    }
                    break;
            }
            break;
    }

    return FALSE;
}
