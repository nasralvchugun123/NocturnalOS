/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     dxgmms2: VidSch (shed) and VidMm (vram), what dxgkrnl imports
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#ifndef _DXGMMS_H_
#define _DXGMMS_H_

#include <ntifs.h>
#include <ndk/exfuncs.h>

#define WINBASEAPI
#include <windef.h>
#include <winerror.h>
#include <wingdi.h>
#include <d3dkmddi.h>
#include <d3dkmthk.h>
#include <reactos/rddm/rxgkinterface.h>
#include <reactos/rddm/rxgkkmd.h>
#include <pseh/pseh2.h>
#include <ntstrsafe.h>

#include "shed/vidsch.h"
#include "vram/vidmm.h"

#endif /* _DXGMMS_H_ */
