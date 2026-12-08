/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Byte order and text helpers
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

ULONG Be32(const UCHAR *P)
{
    return ((ULONG)P[0] << 24) | ((ULONG)P[1] << 16) | ((ULONG)P[2] << 8) | (ULONG)P[3];
}

ULONGLONG Be64(const UCHAR *P)
{
    return ((ULONGLONG)Be32(P) << 32) | (ULONGLONG)Be32(P + 4);
}

VOID PutBe16(PUCHAR P, ULONG V)
{
    P[0] = (UCHAR)(V >> 8);
    P[1] = (UCHAR)V;
}

VOID PutBe32(PUCHAR P, ULONG V)
{
    P[0] = (UCHAR)(V >> 24);
    P[1] = (UCHAR)(V >> 16);
    P[2] = (UCHAR)(V >> 8);
    P[3] = (UCHAR)V;
}

VOID PutBe64(PUCHAR P, ULONGLONG V)
{
    PutBe32(P, (ULONG)(V >> 32));
    PutBe32(P + 4, (ULONG)V);
}

ULONG Le32(const UCHAR *P)
{
    return ((ULONG)P[3] << 24) | ((ULONG)P[2] << 16) | ((ULONG)P[1] << 8) | (ULONG)P[0];
}

ULONGLONG Le64(const UCHAR *P)
{
    return ((ULONGLONG)Le32(P + 4) << 32) | (ULONGLONG)Le32(P);
}

VOID NvmeZero(PVOID Dst, ULONG Len)
{
    PUCHAR D = (PUCHAR)Dst;

    while (Len--)
        *D++ = 0;
}

VOID NvmeCopy(PVOID Dst, const VOID *Src, ULONG Len)
{
    PUCHAR D = (PUCHAR)Dst;
    const UCHAR *S = (const UCHAR *)Src;

    while (Len--)
        *D++ = *S++;
}

VOID NvmeCopyText(PUCHAR Dst, const UCHAR *Src, ULONG Len)
{
    ULONG i;

    for (i = 0; i < Len; i++)
    {
        UCHAR c = Src[i];
        Dst[i] = (c < 0x20 || c > 0x7E) ? ' ' : c;
    }
}

VOID NvmeSetText(PUCHAR Dst, ULONG Len, const char *Src)
{
    ULONG i = 0;

    while (i < Len && Src[i] != '\0')
    {
        Dst[i] = (UCHAR)Src[i];
        i++;
    }

    while (i < Len)
        Dst[i++] = ' ';
}

BOOLEAN NvmeIsZero(const UCHAR *P, ULONG Len)
{
    ULONG i;

    for (i = 0; i < Len; i++)
    {
        if (P[i] != 0)
            return FALSE;
    }

    return TRUE;
}

VOID NvmeHex32(PUCHAR Dst, ULONG Value)
{
    static const char Digits[] = "0123456789ABCDEF";
    ULONG i;

    for (i = 0; i < 8; i++)
        Dst[i] = (UCHAR)Digits[(Value >> (28 - 4 * i)) & 0xF];
}
