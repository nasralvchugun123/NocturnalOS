/*
 * PROJECT:     NocturnalOS UXEngine
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     uxeapi.dll: the public interface to the interface engine
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Applications never draw the shell themselves: uxehost.exe, started on
 * demand and kept hidden, owns everything that touches rendering. This is
 * the whole way in. A theme is addressed by its id, which stays the same
 * between boots ("stock.classic", "native.<folder>").
 */

#define UXE_API_VERSION         1

#define UXE_MAX_ID              64
#define UXE_MAX_NAME            64
#define UXE_MAX_TEXT            128

/* What draws the theme */
#define UXE_KIND_CLASSIC        0   /* what user32 and win32k draw by themselves */
#define UXE_KIND_NATIVE         1   /* a UXEngine package, applied through user32 and win32k */

/* UXE_THEME_INFO.Flags */
#define UXE_TF_ACTIVE           0x00000001
#define UXE_TF_AVAILABLE        0x00000002  /* can be applied on this system now */
#define UXE_TF_STOCK            0x00000004  /* ships with the system */

/* UXE_STATUS.Backends: which renderers the engine has running */
#define UXE_BACKEND_STOCK       0x00000001
#define UXE_BACKEND_NATIVE      0x00000002

typedef struct _UXE_THEME_INFO
{
    ULONG cbSize;
    ULONG Kind;                         /* UXE_KIND_* */
    ULONG Flags;                        /* UXE_TF_* */
    WCHAR szId[UXE_MAX_ID];
    WCHAR szName[UXE_MAX_NAME];
    WCHAR szAuthor[UXE_MAX_NAME];
    WCHAR szDescription[UXE_MAX_TEXT];
} UXE_THEME_INFO, *PUXE_THEME_INFO;

typedef struct _UXE_STATUS
{
    ULONG cbSize;
    ULONG Version;                      /* of the engine */
    ULONG Backends;                     /* UXE_BACKEND_* */
    ULONG cThemes;
    ULONG ulChange;                     /* grows on every change of the catalog */
    WCHAR szActiveId[UXE_MAX_ID];
} UXE_STATUS, *PUXE_STATUS;

/* Finds the engine, starting it when it is not running. Every other call
 * connects by itself; this one is for a caller that wants the error early */
HRESULT WINAPI UxeConnect(_In_ DWORD dwTimeoutMs);

HRESULT WINAPI UxeGetStatus(_Inout_ PUXE_STATUS pStatus);

/* A snapshot of the catalog: up to cMax themes, *pcThemes says how many there are */
HRESULT WINAPI UxeEnumThemes(
    _Out_writes_opt_(cMax) PUXE_THEME_INFO aThemes,
    _In_ ULONG cMax,
    _Out_ PULONG pcThemes);

HRESULT WINAPI UxeGetThemeInfo(
    _In_ PCWSTR pszId,
    _Inout_ PUXE_THEME_INFO pInfo);

/* Applies a theme system wide; it stays applied over a restart */
HRESULT WINAPI UxeApplyTheme(_In_ PCWSTR pszId);

/* Back to the stock look of the system */
HRESULT WINAPI UxeRestoreStock(VOID);

/* Looks for added or removed themes */
HRESULT WINAPI UxeRefresh(VOID);

/* The registered message the engine posts to all top level windows when the
 * catalog or the active theme changed. wParam: ulChange */
UINT WINAPI UxeGetChangeMessage(VOID);

#ifdef __cplusplus
}
#endif
