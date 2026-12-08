/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     String and path helpers
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

/* FUNCTIONS ******************************************************************/

/* Paths and names in the boot environment are plain ASCII */
VOID
BlStringToWide(
    _Out_writes_(Count) PWCHAR Destination,
    _In_ ULONG Count,
    _In_z_ PCSTR Source)
{
    ULONG Index;

    if (Count == 0)
        return;

    for (Index = 0; Index + 1 < Count && Source[Index]; Index++)
        Destination[Index] = (WCHAR)(UCHAR)Source[Index];

    Destination[Index] = UNICODE_NULL;
}

VOID
BlWideToString(
    _Out_writes_(Count) PCHAR Destination,
    _In_ ULONG Count,
    _In_z_ PCWSTR Source)
{
    ULONG Index;

    if (Count == 0)
        return;

    for (Index = 0; Index + 1 < Count && Source[Index]; Index++)
        Destination[Index] = (Source[Index] < 0x80) ? (CHAR)Source[Index] : '?';

    Destination[Index] = ANSI_NULL;
}

/* Directory may or may not end with a backslash */
VOID
BlPathCombine(
    _Out_writes_(Count) PCHAR Destination,
    _In_ ULONG Count,
    _In_z_ PCSTR Directory,
    _In_z_ PCSTR Name)
{
    SIZE_T Length;

    RtlStringCchCopyA(Destination, Count, Directory);
    Length = strlen(Destination);

    while (*Name == '\\')
        Name++;

    if (Length == 0 || Destination[Length - 1] != '\\')
        RtlStringCchCatA(Destination, Count, "\\");

    RtlStringCchCatA(Destination, Count, Name);
}

PSTR
BlMmDuplicateString(
    _In_z_ PCSTR String)
{
    SIZE_T Size = strlen(String) + 1;
    PSTR Copy = BlMmAllocateHeap(Size);

    if (Copy)
        RtlCopyMemory(Copy, String, Size);

    return Copy;
}

/* EOF */
