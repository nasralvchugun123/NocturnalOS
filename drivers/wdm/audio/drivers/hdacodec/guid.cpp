/*
 * PROJECT:     NocturnalOS HD Audio codec driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     GUID definitions
 * FILE:        drivers/wdm/audio/drivers/hdacodec/guid.cpp
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntddk.h>
#include <initguid.h>
#include <portcls.h>
#include <ksmedia.h>
#include <hdaudio.h>

DEFINE_GUID(IID_IHdaCodec, 0x5f7a4c21, 0x2b1e, 0x4d8e, 0x9c, 0x6a, 0x41, 0x0e, 0x7d, 0x2a, 0x93, 0x5b);
