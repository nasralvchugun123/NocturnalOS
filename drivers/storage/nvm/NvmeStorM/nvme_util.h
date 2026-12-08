/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Byte order and text helpers
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_UTIL_H_
#define _NVME_UTIL_H_

/* SCSI CDBs are big endian, NVMe data structures are little endian. */
ULONG Be32(const UCHAR *P);
ULONGLONG Be64(const UCHAR *P);
VOID PutBe16(PUCHAR P, ULONG V);
VOID PutBe32(PUCHAR P, ULONG V);
VOID PutBe64(PUCHAR P, ULONGLONG V);
ULONG Le32(const UCHAR *P);
ULONGLONG Le64(const UCHAR *P);

/* Copy printable ASCII, replacing everything else with a space. */
VOID NvmeCopyText(PUCHAR Dst, const UCHAR *Src, ULONG Len);

/* Fill Dst with a C string padded with spaces up to Len. */
VOID NvmeSetText(PUCHAR Dst, ULONG Len, const char *Src);

/* Plain memory helpers: ScsiPort has no zero-memory routine and ScsiPortMoveMemory
 * is a macro on some targets, so the driver carries its own. */
VOID NvmeZero(PVOID Dst, ULONG Len);
VOID NvmeCopy(PVOID Dst, const VOID *Src, ULONG Len);

BOOLEAN NvmeIsZero(const UCHAR *P, ULONG Len);

/* Write Value as 8 upper case hex digits. */
VOID NvmeHex32(PUCHAR Dst, ULONG Value);

#endif
