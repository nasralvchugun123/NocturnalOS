/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     What the rest of dxgkrnl sees of the display port interface
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#ifndef _DXGKRNL_DPIPORT_H_
#define _DXGKRNL_DPIPORT_H_

/*
 * The internal device controls by which DxgkInitialize (displib, linked into
 * every WDDM miniport) asks \Device\DxgKrnl for its initialization routine.
 * No input; the output is the routine, written to Irp->UserBuffer.
 * Displib sends the second one when the system reports 6.2 or later and
 * falls back to the first one when it is refused.
 */
#define IOCTL_VIDEO_DDI_FUNC_REGISTER \
    CTL_CODE(FILE_DEVICE_VIDEO, 0x0F, METHOD_NEITHER, FILE_ANY_ACCESS)
#define IOCTL_VIDEO_DDI_FUNC_REGISTER_EX \
    CTL_CODE(FILE_DEVICE_VIDEO, 0x11, METHOD_NEITHER, FILE_ANY_ACCESS)

VOID DpiInitializePort(VOID);
NTSTATUS DpiQueryInitializeRoutine(_In_ PIRP Irp, _In_ PIO_STACK_LOCATION IoStack);

#endif /* _DXGKRNL_DPIPORT_H_ */
