/*
 * PROJECT:     NocturnalOS Task Manager
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     GPU usage from the engine statistics of dxgkrnl
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

void    GpuDataRefresh(void);
ULONG   GpuDataGetUsage(void);
ULONG   GpuDataGetEngineCount(void);
LPCWSTR GpuDataGetName(void);
void    GpuDataTerminate(void);
