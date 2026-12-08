/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Common header of the boot manager and the OS loader
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/* NT headers */
#include <ntddk.h>
#include <ntifs.h>
#include <ioaccess.h>
#include <arc/arc.h>
#include <ketypes.h>
#include <mmtypes.h>
#include <ndk/asm.h>
#include <ndk/rtlfuncs.h>
#include <ndk/ldrtypes.h>
#include <ndk/halfuncs.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <ntdddisk.h>
#include <drivers/pci/pci.h>
#include <drivers/acpi/acpi.h>
#include <drivers/bootvid/framebuf.h>
#include <ntstrsafe.h>

/* UEFI headers */
#include <Uefi.h>
#include <DevicePath.h>
#include <LoadedImage.h>
#include <GraphicsOutput.h>
#include <BlockIo.h>
#include <Acpi.h>
#include <GlobalVariable.h>
#include <SimpleTextInEx.h>
#include <ventoy.h>
#include "efiext.h"

/* NocturnalOS boot environment */
#include "debug.h"
#include "bl.h"
#include "blgfx.h"
#include "bootparams.h"

#define BL_PAGE_SIZE            EFI_PAGE_SIZE
#define BL_PAGES(Size)          ((PFN_NUMBER)(((ULONGLONG)(Size) + BL_PAGE_SIZE - 1) >> EFI_PAGE_SHIFT))

#define BL_ALIGN_UP(x, a)       (((x) + ((a) - 1)) & ~((ULONGLONG)(a) - 1))
#define BL_ALIGN_DOWN(x, a)     ((x) & ~((ULONGLONG)(a) - 1))

#define BL_RVA(Base, Rva)       ((PVOID)((ULONG_PTR)(Base) + (ULONG_PTR)(Rva)))

/* EOF */
