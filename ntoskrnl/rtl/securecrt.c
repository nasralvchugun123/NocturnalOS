/*
 * PROJECT:     NocturnalOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Bounds checked string routines of the kernel C runtime (*_s)
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntoskrnl.h>
#include <stdarg.h>

#define NDEBUG
#include <debug.h>

/*
 * The kernel has no invalid parameter handler: a bad call returns the error
 * and leaves an empty string where there is room for one, as the user mode
 * runtime does once its handler returns.
 */

#define CRTSEC_EINVAL   22
#define CRTSEC_ERANGE   34
#define CRTSEC_TRUNCATE ((size_t)-1)

int __cdecl _vsnprintf(char *Buffer, size_t Count, const char *Format, va_list Args);
int __cdecl _vsnwprintf(wchar_t *Buffer, size_t Count, const wchar_t *Format, va_list Args);

/* NARROW *********************************************************************/

int
__cdecl
strcpy_s(
    char *Dest,
    size_t Size,
    const char *Src)
{
    size_t i;

    if (!Dest || !Size)
        return CRTSEC_EINVAL;
    if (!Src)
    {
        Dest[0] = 0;
        return CRTSEC_EINVAL;
    }

    for (i = 0; i < Size; i++)
    {
        Dest[i] = Src[i];
        if (!Src[i])
            return 0;
    }

    Dest[0] = 0;
    return CRTSEC_ERANGE;
}

int
__cdecl
strncpy_s(
    char *Dest,
    size_t Size,
    const char *Src,
    size_t Count)
{
    size_t i, Max;

    if (!Dest && !Size && !Count)
        return 0;
    if (!Dest || !Size)
        return CRTSEC_EINVAL;
    if (!Count)
    {
        Dest[0] = 0;
        return 0;
    }
    if (!Src)
    {
        Dest[0] = 0;
        return CRTSEC_EINVAL;
    }

    Max = (Count == CRTSEC_TRUNCATE || Count >= Size) ? Size - 1 : Count;
    for (i = 0; i < Max && Src[i]; i++)
        Dest[i] = Src[i];
    Dest[i] = 0;

    /* Did all of what was asked fit? */
    if (i == Max && Src[i] && i < Count)
    {
        if (Count == CRTSEC_TRUNCATE)
            return 80; /* STRUNCATE */
        Dest[0] = 0;
        return CRTSEC_ERANGE;
    }

    return 0;
}

int
__cdecl
_vsnprintf_s(
    char *Buffer,
    size_t Size,
    size_t Count,
    const char *Format,
    va_list Args)
{
    size_t Max;
    int Written;

    if (!Buffer || !Size || !Format)
    {
        if (Buffer && Size)
            Buffer[0] = 0;
        return -1;
    }

    /*
     * Max characters may be kept, plus the terminator. Formatting into
     * Max + 1 tells "fits" (0..Max) from "truncated" (-1 or more than Max)
     * whichever convention _vsnprintf follows.
     */
    Max = (Count == CRTSEC_TRUNCATE || Count >= Size) ? Size - 1 : Count;
    Written = _vsnprintf(Buffer, Max + 1, Format, Args);

    if (Written >= 0 && (size_t)Written <= Max)
    {
        Buffer[Written] = 0;
        return Written;
    }

    if (Count == CRTSEC_TRUNCATE)
        Buffer[Max] = 0;
    else
        Buffer[0] = 0;
    return -1;
}

int
__cdecl
_snprintf_s(
    char *Buffer,
    size_t Size,
    size_t Count,
    const char *Format,
    ...)
{
    va_list Args;
    int Ret;

    va_start(Args, Format);
    Ret = _vsnprintf_s(Buffer, Size, Count, Format, Args);
    va_end(Args);
    return Ret;
}

int
__cdecl
sprintf_s(
    char *Buffer,
    size_t Size,
    const char *Format,
    ...)
{
    va_list Args;
    int Ret;

    va_start(Args, Format);
    Ret = _vsnprintf_s(Buffer, Size, Size ? Size - 1 : 0, Format, Args);
    va_end(Args);
    return Ret;
}

/* The wide ones (wcscpy_s, wcsncpy_s, wcscat_s, wcsncat_s) come from libcntpr */
