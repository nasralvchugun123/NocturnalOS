/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Code page functions of the boot RTL: ASCII only, no tables
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <rtl.h>

/* GLOBALS ********************************************************************/

/* unicode.c checks these to pick single or multi byte paths */
BOOLEAN NlsMbCodePageTag = FALSE;
BOOLEAN NlsMbOemCodePageTag = FALSE;
PUSHORT NlsOemToUnicodeTable = NULL;
PCHAR NlsUnicodeToOemTable = NULL;
PUSHORT NlsUnicodeToMbOemTable = NULL;
PUSHORT NlsLeadByteInfo = NULL;
PUSHORT NlsOemLeadByteInfo = NULL;
USHORT NlsOemDefaultChar = '?';
USHORT NlsUnicodeDefaultChar = '?';

/* FUNCTIONS ******************************************************************/

/*
 * Before the kernel loads the real tables nothing beyond ASCII has a case:
 * registry and file names the loader deals with are ASCII anyway.
 */
WCHAR
NTAPI
RtlpUpcaseUnicodeChar(
    _In_ WCHAR Source)
{
    return (Source >= L'a' && Source <= L'z') ? (WCHAR)(Source - (L'a' - L'A')) : Source;
}

WCHAR
NTAPI
RtlpDowncaseUnicodeChar(
    _In_ WCHAR Source)
{
    return (Source >= L'A' && Source <= L'Z') ? (WCHAR)(Source + (L'a' - L'A')) : Source;
}

WCHAR
NTAPI
RtlUpcaseUnicodeChar(
    _In_ WCHAR Source)
{
    return RtlpUpcaseUnicodeChar(Source);
}

WCHAR
NTAPI
RtlDowncaseUnicodeChar(
    _In_ WCHAR Source)
{
    return RtlpDowncaseUnicodeChar(Source);
}

CHAR
NTAPI
RtlUpperChar(
    _In_ CHAR Source)
{
    return (Source >= 'a' && Source <= 'z') ? (CHAR)(Source - ('a' - 'A')) : Source;
}

static __inline CHAR
RtlpNarrow(
    _In_ WCHAR Char)
{
    return (Char < 0x100) ? (CHAR)Char : (CHAR)NlsOemDefaultChar;
}

_Use_decl_annotations_
NTSTATUS
NTAPI
RtlMultiByteToUnicodeN(
    PWCH UnicodeString,
    ULONG UnicodeSize,
    PULONG ResultSize,
    PCCH MbString,
    ULONG MbSize)
{
    ULONG Count = min(MbSize, UnicodeSize / sizeof(WCHAR));
    ULONG Index;

    for (Index = 0; Index < Count; Index++)
        UnicodeString[Index] = (WCHAR)(UCHAR)MbString[Index];

    if (ResultSize)
        *ResultSize = Count * sizeof(WCHAR);

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
NTAPI
RtlMultiByteToUnicodeSize(
    PULONG UnicodeSize,
    PCCH MbString,
    ULONG MbSize)
{
    UNREFERENCED_PARAMETER(MbString);
    *UnicodeSize = MbSize * sizeof(WCHAR);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
NTAPI
RtlUnicodeToMultiByteN(
    PCHAR MbString,
    ULONG MbSize,
    PULONG ResultSize,
    PCWCH UnicodeString,
    ULONG UnicodeSize)
{
    ULONG Count = min(MbSize, UnicodeSize / sizeof(WCHAR));
    ULONG Index;

    for (Index = 0; Index < Count; Index++)
        MbString[Index] = RtlpNarrow(UnicodeString[Index]);

    if (ResultSize)
        *ResultSize = Count;

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
NTAPI
RtlUnicodeToMultiByteSize(
    PULONG MbSize,
    PCWCH UnicodeString,
    ULONG UnicodeSize)
{
    UNREFERENCED_PARAMETER(UnicodeString);
    *MbSize = UnicodeSize / sizeof(WCHAR);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
NTAPI
RtlUpcaseUnicodeToMultiByteN(
    PCHAR MbString,
    ULONG MbSize,
    PULONG ResultSize,
    PCWCH UnicodeString,
    ULONG UnicodeSize)
{
    ULONG Count = min(MbSize, UnicodeSize / sizeof(WCHAR));
    ULONG Index;

    for (Index = 0; Index < Count; Index++)
        MbString[Index] = RtlpNarrow(RtlpUpcaseUnicodeChar(UnicodeString[Index]));

    if (ResultSize)
        *ResultSize = Count;

    return STATUS_SUCCESS;
}

/* OEM conversions have no meaning before the tables are loaded */
_Use_decl_annotations_
NTSTATUS
NTAPI
RtlUnicodeToOemN(
    PCHAR OemString,
    ULONG OemSize,
    PULONG ResultSize,
    PCWCH UnicodeString,
    ULONG UnicodeSize)
{
    return RtlUnicodeToMultiByteN(OemString, OemSize, ResultSize, UnicodeString, UnicodeSize);
}

_Use_decl_annotations_
NTSTATUS
NTAPI
RtlUpcaseUnicodeToOemN(
    PCHAR OemString,
    ULONG OemSize,
    PULONG ResultSize,
    PCWCH UnicodeString,
    ULONG UnicodeSize)
{
    return RtlUpcaseUnicodeToMultiByteN(OemString, OemSize, ResultSize, UnicodeString, UnicodeSize);
}

_Use_decl_annotations_
NTSTATUS
NTAPI
RtlOemToUnicodeN(
    PWCHAR UnicodeString,
    ULONG UnicodeSize,
    PULONG ResultSize,
    PCCH OemString,
    ULONG OemSize)
{
    return RtlMultiByteToUnicodeN(UnicodeString, UnicodeSize, ResultSize, OemString, OemSize);
}

/* EOF */
