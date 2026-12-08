/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Image base randomization (ASLR)
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * A DLL that allows it (dynamic base, base relocations, large address aware)
 * gets a new base when its image section is created and keeps it for as long
 * as the section lives: every process sees it at the same address and its
 * pages stay shared. New bases are handed out top down from a point picked at
 * random once per boot.
 *
 * The image is never relocated as a whole. The relocation directory becomes
 * a per page table here and each page gets its fixups when it is read from
 * the file (pagfault.c), so a moved image costs nothing until it is touched
 * and its clean pages can still be dropped and read again.
 *
 * OptionalHeader.ImageBase is fixed up like any other pointer, so the header
 * in memory names the new base. A view that cannot get that base (the range
 * is taken in one process) is mapped elsewhere and the loader applies the
 * remaining delta to private copies, as for any image not at its base.
 */

/* GLOBALS *******************************************************************/

#define TAG_MM_FIXUPS                       'xFmM'

//
// Relocation entry types (winnt.h has them, the kernel headers do not)
//
#ifndef IMAGE_REL_BASED_ABSOLUTE
#define IMAGE_REL_BASED_ABSOLUTE            0
#endif
#ifndef IMAGE_REL_BASED_DIR64
#define IMAGE_REL_BASED_DIR64               10
#endif

//
// DLLs go top down through this range, starting at a random point in its
// upper half: 19 bits of entropy at 64 KB granularity
//
#define MI_IMAGE_BASE_TOP                   ((ULONG_PTR)0x000007FFF0000000ULL)
#define MI_IMAGE_BASE_BOTTOM                ((ULONG_PTR)0x000007F000000000ULL)
#define MI_IMAGE_BASE_ALIGNMENT             _64K
#define MI_MAXIMUM_RELOCATION_DIRECTORY     (16 * _1MB)

//
// Registry "MoveImages" (Session Manager\Memory Management): 0 keeps every
// image at its linked base
//
ULONG MmMoveImages = 1;

static KSPIN_LOCK MiImageBaseLock;
static ULONG_PTR MiNextImageBase;

//
// What MiBuildImageSegment made of the file, to find the bytes behind an RVA
// exactly as a page read will deliver them
//
typedef struct _MI_IMAGE_FILE
{
    PFILE_OBJECT File;
    LONGLONG FileSize;
    PIMAGE_SECTION_HEADER Sections;
    ULONG NumberOfSections;
    ULONG SizeOfHeaders;
    ULONG ImageSize;
    BOOLEAN Flat;
} MI_IMAGE_FILE, *PMI_IMAGE_FILE;

/* BASE SELECTION ************************************************************/

static
ULONG64
MiMixBits(
    _In_ ULONG64 Value)
{
    Value += 0x9E3779B97F4A7C15ULL;
    Value = (Value ^ (Value >> 30)) * 0xBF58476D1CE4E5B9ULL;
    Value = (Value ^ (Value >> 27)) * 0x94D049BB133111EBULL;
    return Value ^ (Value >> 31);
}

static
ULONG_PTR
MiSelectImageBase(
    _In_ ULONG64 ImageSize)
{
    LARGE_INTEGER Counter;
    ULONG64 Seed, Slots;
    ULONG_PTR Base;
    KIRQL OldIrql;

    ImageSize = ALIGN_UP_BY(ImageSize, MI_IMAGE_BASE_ALIGNMENT);
    if (ImageSize > (MI_IMAGE_BASE_TOP - MI_IMAGE_BASE_BOTTOM) / 4) return 0;

    //
    // The first image of the boot comes early, before any entropy pool: the
    // time stamp counter and the boot timing jitter are what there is
    //
    Counter = KeQueryPerformanceCounter(NULL);
    Seed = MiMixBits(__rdtsc() ^ ((ULONG64)Counter.QuadPart << 21) ^ KeQueryInterruptTime());

    KeAcquireSpinLock(&MiImageBaseLock, &OldIrql);

    if (!MiNextImageBase)
    {
        Slots = (MI_IMAGE_BASE_TOP - MI_IMAGE_BASE_BOTTOM) / 2 / MI_IMAGE_BASE_ALIGNMENT;
        MiNextImageBase = MI_IMAGE_BASE_TOP - (ULONG_PTR)(Seed % Slots) * MI_IMAGE_BASE_ALIGNMENT;
    }

    //
    // Out of room: start over at the top. An overlap with an image still in
    // use only costs the second one a relocation in the process mapping both.
    //
    if ((MiNextImageBase - MI_IMAGE_BASE_BOTTOM) < ImageSize) MiNextImageBase = MI_IMAGE_BASE_TOP;

    MiNextImageBase -= (ULONG_PTR)ImageSize;
    Base = MiNextImageBase;

    KeReleaseSpinLock(&MiImageBaseLock, OldIrql);
    return Base;
}

/* FILE ACCESS ***************************************************************/

//
// File offset of the byte at Rva, or -1 if the page read leaves it zero.
// Run receives how many bytes from Rva on share that answer.
//
static
LONGLONG
MiRvaToFileOffset(
    _In_ PMI_IMAGE_FILE Image,
    _In_ ULONG Rva,
    _Out_ PULONG Run)
{
    PIMAGE_SECTION_HEADER Section;
    ULONG64 VirtualSize, DataBytes, HeaderPages, Next;
    ULONG i;

    if (Image->Flat)
    {
        DataBytes = min((ULONG64)Image->FileSize, (ULONG64)Image->ImageSize);
        if (Rva < DataBytes)
        {
            *Run = (ULONG)(DataBytes - Rva);
            return Rva;
        }
        *Run = Image->ImageSize - Rva;
        return -1;
    }

    //
    // Headers, then the zero tail of their last page
    //
    DataBytes = min((ULONG64)Image->SizeOfHeaders, (ULONG64)Image->FileSize);
    HeaderPages = ROUND_TO_PAGES((ULONG64)Image->SizeOfHeaders);
    if (Rva < DataBytes)
    {
        *Run = (ULONG)(DataBytes - Rva);
        return Rva;
    }
    if (Rva < HeaderPages)
    {
        *Run = (ULONG)(HeaderPages - Rva);
        return -1;
    }

    Next = Image->ImageSize;
    for (i = 0; i < Image->NumberOfSections; i++)
    {
        Section = &Image->Sections[i];

        VirtualSize = Section->Misc.VirtualSize ? Section->Misc.VirtualSize : Section->SizeOfRawData;
        DataBytes = 0;
        if (Section->PointerToRawData && Section->SizeOfRawData &&
            ((LONGLONG)Section->PointerToRawData < Image->FileSize))
        {
            DataBytes = min((ULONG64)Section->SizeOfRawData, ROUND_TO_PAGES(VirtualSize));
            DataBytes = min(DataBytes, (ULONG64)Image->FileSize - Section->PointerToRawData);
        }

        if ((Rva >= Section->VirtualAddress) && (Rva < Section->VirtualAddress + DataBytes))
        {
            *Run = (ULONG)(Section->VirtualAddress + DataBytes - Rva);
            return (LONGLONG)Section->PointerToRawData + (Rva - Section->VirtualAddress);
        }

        if ((Section->VirtualAddress > Rva) && (Section->VirtualAddress < Next)) Next = Section->VirtualAddress;
    }

    //
    // Uninitialized data or a gap: zero up to the next section's data
    //
    *Run = (Next > Rva) ? (ULONG)(Next - Rva) : 1;
    return -1;
}

static
NTSTATUS
MiReadFileRange(
    _In_ PMI_IMAGE_FILE Image,
    _In_ LONGLONG Offset,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length)
{
    LONGLONG Start, End;
    ULONG Size;
    PUCHAR Temp;
    NTSTATUS Status;

    //
    // Paging reads go by whole sectors into a page aligned nonpaged buffer
    //
    Start = Offset & ~(LONGLONG)511;
    End = ALIGN_UP_BY(Offset + Length, 512);
    Size = (ULONG)(End - Start);

    Temp = ExAllocatePoolWithTag(NonPagedPool, ROUND_TO_PAGES(Size), TAG_MM_FIXUPS);
    if (!Temp) return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(Temp, Size);
    Status = MiReadFileBytes(Image->File, Temp, Size, Start);
    if (NT_SUCCESS(Status)) RtlCopyMemory(Buffer, Temp + (Offset - Start), Length);

    ExFreePoolWithTag(Temp, TAG_MM_FIXUPS);
    return Status;
}

static
NTSTATUS
MiReadImageBytes(
    _In_ PMI_IMAGE_FILE Image,
    _In_ ULONG Rva,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length)
{
    PUCHAR Out = Buffer;
    LONGLONG Offset;
    ULONG Run, Chunk;
    NTSTATUS Status;

    while (Length)
    {
        Offset = MiRvaToFileOffset(Image, Rva, &Run);
        Chunk = min(max(Run, 1), Length);

        if (Offset < 0)
        {
            RtlZeroMemory(Out, Chunk);
        }
        else
        {
            Status = MiReadFileRange(Image, Offset, Out, Chunk);
            if (!NT_SUCCESS(Status)) return Status;
        }

        Out += Chunk;
        Rva += Chunk;
        Length -= Chunk;
    }

    return STATUS_SUCCESS;
}

/* FIXUP TABLE ***************************************************************/

//
// RVAs of the 64-bit fixups. Anything else (HIGHLOW and friends) means code
// that keeps 32-bit absolute addresses: it stays at its linked base.
//
static
NTSTATUS
MiCollectFixupRvas(
    _In_reads_bytes_(Size) PUCHAR Relocations,
    _In_ ULONG Size,
    _In_ ULONG ImageSize,
    _Out_ PULONG Rvas,
    _Out_ PULONG Count)
{
    PIMAGE_BASE_RELOCATION Block;
    PUCHAR End = Relocations + Size;
    PUSHORT Entry, Last;
    ULONG Rva, Found = 0;

    Block = (PIMAGE_BASE_RELOCATION)Relocations;
    while ((PUCHAR)Block + sizeof(IMAGE_BASE_RELOCATION) <= End)
    {
        //
        // Linkers pad the directory with zeros
        //
        if (Block->SizeOfBlock == 0) break;

        if ((Block->SizeOfBlock < sizeof(IMAGE_BASE_RELOCATION)) ||
            (Block->SizeOfBlock > (ULONG)(End - (PUCHAR)Block)) ||
            (Block->SizeOfBlock & 1))
        {
            return STATUS_INVALID_IMAGE_FORMAT;
        }

        Entry = (PUSHORT)(Block + 1);
        Last = (PUSHORT)((PUCHAR)Block + Block->SizeOfBlock);

        for (; Entry < Last; Entry++)
        {
            switch (*Entry >> 12)
            {
                case IMAGE_REL_BASED_ABSOLUTE:
                    break;

                case IMAGE_REL_BASED_DIR64:
                    Rva = Block->VirtualAddress + (*Entry & 0xFFF);
                    if ((Rva < Block->VirtualAddress) || (Rva > ImageSize - sizeof(ULONG64)))
                    {
                        return STATUS_INVALID_IMAGE_FORMAT;
                    }
                    Rvas[Found++] = Rva;
                    break;

                default:
                    return STATUS_NOT_SUPPORTED;
            }
        }

        Block = (PIMAGE_BASE_RELOCATION)Last;
    }

    *Count = Found;
    return STATUS_SUCCESS;
}

FORCEINLINE
BOOLEAN
MiIsStraddlingFixup(_In_ ULONG Rva)
{
    return ((Rva & (PAGE_SIZE - 1)) > (PAGE_SIZE - sizeof(ULONG64)));
}

static
PMI_IMAGE_FIXUPS
MiBuildFixupTable(
    _In_ PMI_IMAGE_FILE Image,
    _In_reads_(Count) PULONG Rvas,
    _In_ ULONG Count,
    _In_ ULONG Pages)
{
    PMI_IMAGE_FIXUPS Fixups;
    ULONG i, Page, Straddling = 0, Fixed, Next;
    SIZE_T HeaderBytes, Bytes;

    for (i = 0; i < Count; i++)
    {
        if (MiIsStraddlingFixup(Rvas[i])) Straddling++;
    }
    Fixed = Count - Straddling;

    HeaderBytes = ALIGN_UP_BY(FIELD_OFFSET(MI_IMAGE_FIXUPS, PageStart) + ((SIZE_T)Pages + 1) * sizeof(ULONG),
                              sizeof(ULONG64));
    Bytes = HeaderBytes + (SIZE_T)Straddling * sizeof(MI_IMAGE_STRADDLER) + (SIZE_T)Fixed * sizeof(USHORT);

    //
    // Applied with the page mapped in hyperspace, above APC level
    //
    Fixups = ExAllocatePoolZero(NonPagedPool, Bytes, TAG_MM_FIXUPS);
    if (!Fixups) return NULL;

    Fixups->NumberOfPages = Pages;
    Fixups->NumberOfStraddlers = Straddling;
    Fixups->Straddlers = (PMI_IMAGE_STRADDLER)((PUCHAR)Fixups + HeaderBytes);
    Fixups->Offsets = (PUSHORT)(Fixups->Straddlers + Straddling);

    //
    // Counts land one slot up, prefix sums turn them into starts, the fill
    // pass advances each start to its end, and a shift puts them back
    //
    for (i = 0; i < Count; i++)
    {
        if (!MiIsStraddlingFixup(Rvas[i])) Fixups->PageStart[(Rvas[i] >> PAGE_SHIFT) + 1]++;
    }

    for (Page = 1; Page <= Pages; Page++) Fixups->PageStart[Page] += Fixups->PageStart[Page - 1];

    Next = 0;
    for (i = 0; i < Count; i++)
    {
        if (MiIsStraddlingFixup(Rvas[i]))
        {
            Fixups->Straddlers[Next++].Rva = Rvas[i];
            continue;
        }

        Page = Rvas[i] >> PAGE_SHIFT;
        Fixups->Offsets[Fixups->PageStart[Page]++] = (USHORT)(Rvas[i] & (PAGE_SIZE - 1));
    }

    for (Page = Pages; Page > 0; Page--) Fixups->PageStart[Page] = Fixups->PageStart[Page - 1];
    Fixups->PageStart[0] = 0;

    //
    // A fixup across two pages needs its whole original value when either
    // half is read; take it from the file now
    //
    for (i = 0; i < Straddling; i++)
    {
        if (!NT_SUCCESS(MiReadImageBytes(Image,
                                         Fixups->Straddlers[i].Rva,
                                         &Fixups->Straddlers[i].Original,
                                         sizeof(ULONG64))))
        {
            ExFreePoolWithTag(Fixups, TAG_MM_FIXUPS);
            return NULL;
        }
    }

    return Fixups;
}

/* PUBLIC ********************************************************************/

//
// Give a freshly built image segment a random base if the image allows it.
// Called before the control area is published, so no page of it can be
// resident yet. Any failure just leaves the image at its linked base.
//
VOID
NTAPI
MiRelocateImageSegment(
    _In_ PFILE_OBJECT File,
    _In_ PIMAGE_DOS_HEADER DosHeader,
    _In_ PIMAGE_NT_HEADERS64 NtHeaders,
    _In_ LONGLONG FileSize,
    _In_ PSEGMENT Segment)
{
    PIMAGE_OPTIONAL_HEADER64 Optional = &NtHeaders->OptionalHeader;
    PMI_IMAGE_INFORMATION ImageInfo = MI_GET_IMAGE_INFORMATION(Segment);
    PIMAGE_DATA_DIRECTORY Directory;
    PMI_IMAGE_FIXUPS Fixups;
    MI_IMAGE_FILE Image;
    PUCHAR Relocations = NULL;
    PULONG Rvas = NULL;
    ULONG Pages, Count, HeaderFixup;
    ULONG_PTR NewBase;
    NTSTATUS Status;

    if (!MmMoveImages) return;

    if (!(NtHeaders->FileHeader.Characteristics & IMAGE_FILE_DLL) ||
        (NtHeaders->FileHeader.Characteristics & IMAGE_FILE_RELOCS_STRIPPED) ||
        !(NtHeaders->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) ||
        !(Optional->DllCharacteristics & IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE))
    {
        return;
    }

    if (Optional->ImageBase > (ULONG64)(ULONG_PTR)MmHighestUserAddress) return;

    if ((Optional->NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_BASERELOC) ||
        (NtHeaders->FileHeader.SizeOfOptionalHeader <
         FIELD_OFFSET(IMAGE_OPTIONAL_HEADER64, DataDirectory) +
         (IMAGE_DIRECTORY_ENTRY_BASERELOC + 1) * sizeof(IMAGE_DATA_DIRECTORY)))
    {
        return;
    }

    Pages = Segment->TotalNumberOfPtes;
    Directory = &Optional->DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    if (!Directory->VirtualAddress ||
        (Directory->Size < sizeof(IMAGE_BASE_RELOCATION)) ||
        (Directory->Size > MI_MAXIMUM_RELOCATION_DIRECTORY) ||
        ((ULONG64)Directory->VirtualAddress + Directory->Size > ((ULONG64)Pages << PAGE_SHIFT)))
    {
        return;
    }

    //
    // The header's own ImageBase is fixed up with the rest
    //
    HeaderFixup = (ULONG)DosHeader->e_lfanew + FIELD_OFFSET(IMAGE_NT_HEADERS64, OptionalHeader.ImageBase);
    if ((ULONG64)HeaderFixup + sizeof(ULONG64) > Optional->SizeOfHeaders) return;

    Image.File = File;
    Image.FileSize = FileSize;
    Image.Sections = IMAGE_FIRST_SECTION(NtHeaders);
    Image.NumberOfSections = NtHeaders->FileHeader.NumberOfSections;
    Image.SizeOfHeaders = Optional->SizeOfHeaders;
    Image.ImageSize = Pages << PAGE_SHIFT;
    Image.Flat = (Optional->SectionAlignment < PAGE_SIZE);

    Relocations = ExAllocatePoolWithTag(PagedPool, Directory->Size, TAG_MM_FIXUPS);
    Rvas = ExAllocatePoolWithTag(PagedPool, ((SIZE_T)Directory->Size / sizeof(USHORT) + 1) * sizeof(ULONG),
                                 TAG_MM_FIXUPS);
    if (!Relocations || !Rvas) goto Done;

    Status = MiReadImageBytes(&Image, Directory->VirtualAddress, Relocations, Directory->Size);
    if (!NT_SUCCESS(Status)) goto Done;

    Status = MiCollectFixupRvas(Relocations, Directory->Size, Image.ImageSize, Rvas, &Count);
    if (!NT_SUCCESS(Status)) goto Done;

    Rvas[Count++] = HeaderFixup;

    Fixups = MiBuildFixupTable(&Image, Rvas, Count, Pages);
    if (!Fixups) goto Done;

    NewBase = MiSelectImageBase(Segment->SizeOfSegment);
    if (!NewBase || (NewBase == (ULONG_PTR)Optional->ImageBase))
    {
        ExFreePoolWithTag(Fixups, TAG_MM_FIXUPS);
        goto Done;
    }

    Fixups->Delta = (LONG64)(NewBase - (ULONG_PTR)Optional->ImageBase);

    ImageInfo->Fixups = Fixups;
    ImageInfo->ImageBase = NewBase;
    ImageInfo->ImageInformation.TransferAddress = (PVOID)(NewBase + Optional->AddressOfEntryPoint);
    ImageInfo->ImageInformation.ImageDynamicallyRelocated = 1;
    Segment->BasedAddress = (PVOID)NewBase;

Done:
    if (Rvas) ExFreePoolWithTag(Rvas, TAG_MM_FIXUPS);
    if (Relocations) ExFreePoolWithTag(Relocations, TAG_MM_FIXUPS);
}

//
// Fix up one page of a moved image right after it was read from the file
//
VOID
NTAPI
MiApplyImageFixups(
    _In_ PMI_IMAGE_FIXUPS Fixups,
    _In_ ULONG PageIndex,
    _Inout_ PVOID PageVa)
{
    PUCHAR Page = PageVa;
    PMI_IMAGE_STRADDLER Straddler;
    ULONG i, PageRva, From, To;
    ULONG64 Value;

    if (PageIndex >= Fixups->NumberOfPages) return;

    for (i = Fixups->PageStart[PageIndex]; i < Fixups->PageStart[PageIndex + 1]; i++)
    {
        //
        // Linkers align pointers, but nothing forces them to
        //
        RtlCopyMemory(&Value, Page + Fixups->Offsets[i], sizeof(Value));
        Value += (ULONG64)Fixups->Delta;
        RtlCopyMemory(Page + Fixups->Offsets[i], &Value, sizeof(Value));
    }

    PageRva = PageIndex << PAGE_SHIFT;
    for (i = 0; i < Fixups->NumberOfStraddlers; i++)
    {
        Straddler = &Fixups->Straddlers[i];
        if ((Straddler->Rva + sizeof(ULONG64) <= PageRva) || (Straddler->Rva >= PageRva + PAGE_SIZE)) continue;

        //
        // This page holds only some bytes of the value
        //
        Value = Straddler->Original + (ULONG64)Fixups->Delta;
        From = max(Straddler->Rva, PageRva);
        To = min(Straddler->Rva + (ULONG)sizeof(ULONG64), PageRva + PAGE_SIZE);
        RtlCopyMemory(Page + (From - PageRva), (PUCHAR)&Value + (From - Straddler->Rva), To - From);
    }
}

VOID
NTAPI
MiFreeImageFixups(
    _In_ PSEGMENT Segment)
{
    PMI_IMAGE_INFORMATION ImageInfo;

    if (!Segment->u2.ImageInformation) return;

    ImageInfo = MI_GET_IMAGE_INFORMATION(Segment);
    if (ImageInfo->Fixups)
    {
        ExFreePoolWithTag(ImageInfo->Fixups, TAG_MM_FIXUPS);
        ImageInfo->Fixups = NULL;
    }
}

/* EOF */
