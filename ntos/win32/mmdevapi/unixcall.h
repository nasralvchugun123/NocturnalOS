/*
 * PROJECT:     NocturnalOS
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     In-process stand-in for Wine's unixlib calls used by mmdevapi
 * COPYRIGHT:   Copyright 2026 Nasral vchugun
 */

/* On Wine the audio drivers (winealsa.drv, winepulse.drv, ...) do their real
 * work on the Unix side and mmdevapi reaches it with __wine_unix_call().
 * Here a driver is an ordinary dll that exports its call table as
 * __wine_unix_call_funcs, and the "unixlib handle" is a pointer to it. */

#pragma once

typedef UINT64 unixlib_handle_t;
typedef NTSTATUS (*unixlib_entry_t)(void *args);

static inline NTSTATUS __wine_unix_call(unixlib_handle_t handle, unsigned int code, void *args)
{
    const unixlib_entry_t *funcs = (const unixlib_entry_t *)(ULONG_PTR)handle;

    if (!funcs)
        return STATUS_DLL_NOT_FOUND;
    return funcs[code](args);
}
