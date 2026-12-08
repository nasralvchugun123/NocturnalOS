/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Executable image header validation and section protections
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* GLOBALS *******************************************************************/

#define MI_MAXIMUM_IMAGE_SECTIONS           96
#define MI_MAXIMUM_IMAGE_SIZE               (3ULL * _1GB)

//
// Execute / read / write bits of a section to the page protection
//
static const ULONG MiImageProtectionTable[8] =
{
    MM_NOACCESS,            // none
    MM_EXECUTE,             // x
    MM_READONLY,            // r
    MM_EXECUTE_READ,        // rx
    MM_WRITECOPY,           // w
    MM_EXECUTE_WRITECOPY,   // wx
    MM_WRITECOPY,           // rw
    MM_EXECUTE_WRITECOPY    // rwx
};

/* PROTECTION ****************************************************************/

ULONG
NTAPI
MiImageSectionProtection(
    _In_ ULONG SectionCharacteristics)
{
    ULONG Index = 0;

    if (SectionCharacteristics & IMAGE_SCN_MEM_EXECUTE) Index |= 1;
    if (SectionCharacteristics & IMAGE_SCN_MEM_READ) Index |= 2;
    if (SectionCharacteristics & IMAGE_SCN_MEM_WRITE) Index |= 4;

    //
    // Shared writable sections are written to by all mappers
    //
    if ((SectionCharacteristics & IMAGE_SCN_MEM_SHARED) && (Index & 4))
    {
        return (Index & 1) ? MM_EXECUTE_READWRITE : MM_READWRITE;
    }

    return MiImageProtectionTable[Index];
}

/* HEADER VALIDATION *********************************************************/

NTSTATUS
NTAPI
MiVerifyImageHeader(
    _In_ PIMAGE_NT_HEADERS NtHeader,
    _In_ PIMAGE_DOS_HEADER DosHeader,
    _In_ ULONG NtHeaderSize)
{
    PIMAGE_OPTIONAL_HEADER64 OptionalHeader;
    PIMAGE_FILE_HEADER FileHeader;
    ULONG SectionTableSize;

    if (DosHeader->e_magic != IMAGE_DOS_SIGNATURE) return STATUS_INVALID_IMAGE_NOT_MZ;
    if (NtHeaderSize < FIELD_OFFSET(IMAGE_NT_HEADERS64, OptionalHeader)) return STATUS_INVALID_IMAGE_FORMAT;
    if (NtHeader->Signature != IMAGE_NT_SIGNATURE) return STATUS_INVALID_IMAGE_FORMAT;

    FileHeader = &NtHeader->FileHeader;

    if (FileHeader->Machine != IMAGE_FILE_MACHINE_AMD64)
    {
        if (FileHeader->Machine == IMAGE_FILE_MACHINE_I386) return STATUS_INVALID_IMAGE_WIN_32;
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    if (!(FileHeader->Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE)) return STATUS_INVALID_IMAGE_FORMAT;
    if (FileHeader->SizeOfOptionalHeader < FIELD_OFFSET(IMAGE_OPTIONAL_HEADER64, DataDirectory))
    {
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    if ((FileHeader->NumberOfSections == 0) || (FileHeader->NumberOfSections > MI_MAXIMUM_IMAGE_SECTIONS))
    {
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    SectionTableSize = FileHeader->NumberOfSections * sizeof(IMAGE_SECTION_HEADER);
    if (NtHeaderSize < FIELD_OFFSET(IMAGE_NT_HEADERS64, OptionalHeader) +
                       FileHeader->SizeOfOptionalHeader + SectionTableSize)
    {
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    OptionalHeader = (PIMAGE_OPTIONAL_HEADER64)&NtHeader->OptionalHeader;
    if (OptionalHeader->Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return STATUS_INVALID_IMAGE_FORMAT;

    //
    // Alignments: powers of two, file alignment within section alignment
    //
    if (!OptionalHeader->SectionAlignment || !OptionalHeader->FileAlignment) return STATUS_INVALID_IMAGE_FORMAT;
    if (OptionalHeader->SectionAlignment & (OptionalHeader->SectionAlignment - 1)) return STATUS_INVALID_IMAGE_FORMAT;
    if (OptionalHeader->FileAlignment & (OptionalHeader->FileAlignment - 1)) return STATUS_INVALID_IMAGE_FORMAT;
    if (OptionalHeader->FileAlignment > OptionalHeader->SectionAlignment) return STATUS_INVALID_IMAGE_FORMAT;
    if ((OptionalHeader->SectionAlignment < PAGE_SIZE) &&
        (OptionalHeader->SectionAlignment != OptionalHeader->FileAlignment))
    {
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    if (!OptionalHeader->SizeOfImage || (OptionalHeader->SizeOfImage > MI_MAXIMUM_IMAGE_SIZE))
    {
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    if (OptionalHeader->SizeOfHeaders > OptionalHeader->SizeOfImage) return STATUS_INVALID_IMAGE_FORMAT;

    return STATUS_SUCCESS;
}

/* EOF */
