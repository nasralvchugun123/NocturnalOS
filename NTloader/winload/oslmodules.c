/*
 * PROJECT:     NocturnalOS OS Loader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel, HAL, debugger transport, boot video and boot drivers
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <osl.h>
#include <cmlib.h>
#include <internal/cmboot.h>

DBG_DEFAULT_CHANNEL(WINDOWS);

/* FUNCTIONS ******************************************************************/

/* "DEBUGPORT=COM2" uses kdcom, any other port its own kd<port>.dll */
static
VOID
OslpGetDebuggerTransport(
    _Out_writes_(Size) PSTR FileName,
    _In_ ULONG Size)
{
    CHAR Port[32];

    RtlStringCchCopyA(FileName, Size, "kdcom.dll");

    if (OslGetOptionValue("DEBUGPORT", Port, sizeof(Port)) &&
        _strnicmp(Port, "COM", 3) != 0)
    {
        RtlStringCchPrintfA(FileName, Size, "kd%s.dll", Port);
        _strlwr(FileName);
    }
}

/* A framebuffer from GOP needs the linear framebuffer boot video driver */
static
PCSTR
OslpGetBootVideoDriver(VOID)
{
    return BlDisplay.Present && BlDisplay.FrameBufferBase ? "lfbbvid.dll" : "bootvid.dll";
}

VOID
OslLoadKernel(VOID)
{
    CHAR Kernel[64], Hal[64], Transport[64];
    PLDR_DATA_TABLE_ENTRY KernelDte, HalDte, KdDte = NULL, VideoDte = NULL;
    PCSTR Video = OslpGetBootVideoDriver();
    NTSTATUS Status;

    if (!OslGetOptionValue("KERNEL", Kernel, sizeof(Kernel)))
        RtlStringCbCopyA(Kernel, sizeof(Kernel), "ntoskrnl.exe");
    if (!OslGetOptionValue("HAL", Hal, sizeof(Hal)))
        RtlStringCbCopyA(Hal, sizeof(Hal), "hal.dll");
    _strlwr(Kernel);
    _strlwr(Hal);

    /* The kernel copies the first three entries: kernel, HAL, debugger transport */
    Status = OslLoadImage(OslSystem32, Kernel, "ntoskrnl.exe", LoaderSystemCode, 0, &KernelDte);
    if (!NT_SUCCESS(Status))
        OslFatalError("The kernel %s%s cannot be loaded (0x%08lx).", OslSystem32, Kernel, Status);

    Status = OslLoadImage(OslSystem32, Hal, "hal.dll", LoaderHalCode, 0, &HalDte);
    if (!NT_SUCCESS(Status))
        OslFatalError("The HAL %s%s cannot be loaded (0x%08lx).", OslSystem32, Hal, Status);

    OslpGetDebuggerTransport(Transport, sizeof(Transport));
    Status = OslLoadImage(OslSystem32, Transport, "kdcom.dll", LoaderSystemCode, 0, &KdDte);
    if (!NT_SUCCESS(Status) && _stricmp(Transport, "kdcom.dll") != 0)
    {
        WARN("%s missing, falling back to kdcom.dll\n", Transport);
        Status = OslLoadImage(OslSystem32, "kdcom.dll", "kdcom.dll", LoaderSystemCode, 0, &KdDte);
    }
    if (!NT_SUCCESS(Status))
        WARN("No debugger transport (0x%lx)\n", Status);

    Status = OslLoadImage(OslSystem32, Video, "bootvid.dll", LoaderSystemCode, 0, &VideoDte);
    if (!NT_SUCCESS(Status))
        WARN("No boot video driver %s (0x%lx)\n", Video, Status);

    /* Imports last: they must find the modules above under their own names */
    Status = OslResolveImports(OslSystem32, KernelDte);
    if (NT_SUCCESS(Status))
        Status = OslResolveImports(OslSystem32, HalDte);
    if (NT_SUCCESS(Status) && KdDte)
        Status = OslResolveImports(OslSystem32, KdDte);
    if (NT_SUCCESS(Status) && VideoDte)
        Status = OslResolveImports(OslSystem32, VideoDte);

    if (!NT_SUCCESS(Status))
        OslFatalError("The kernel's imports cannot be resolved (0x%08lx). The system files may not match.", Status);
}

/*
 * Registry image paths are relative to the system root ("System32\drivers\x.sys")
 * or spelled "\SystemRoot\...". Splits it into directory and file name.
 */
static
BOOLEAN
OslpSplitDriverPath(
    _In_ PCUNICODE_STRING FilePath,
    _Out_writes_(DirectorySize) PSTR Directory,
    _In_ ULONG DirectorySize,
    _Out_writes_(NameSize) PSTR Name,
    _In_ ULONG NameSize)
{
    WCHAR Wide[BL_MAX_PATH];
    CHAR Path[BL_MAX_PATH];
    PCSTR Relative;
    PSTR Slash;
    ULONG Length = min(FilePath->Length / sizeof(WCHAR), RTL_NUMBER_OF(Wide) - 1);

    RtlCopyMemory(Wide, OslVaToPa(FilePath->Buffer), Length * sizeof(WCHAR));
    Wide[Length] = UNICODE_NULL;
    BlWideToString(Path, sizeof(Path), Wide);

    Relative = Path;
    if (!_strnicmp(Relative, "\\SystemRoot\\", 12))
        Relative += 12;

    if (Relative[0] == '\\')
        RtlStringCchCopyA(Directory, DirectorySize, Relative);
    else
        BlPathCombine(Directory, DirectorySize, OslSystemRoot, Relative);

    Slash = strrchr(Directory, '\\');
    if (!Slash || !Slash[1])
        return FALSE;

    RtlStringCchCopyA(Name, NameSize, Slash + 1);
    Slash[1] = ANSI_NULL;
    return TRUE;
}

VOID
OslLoadBootDrivers(VOID)
{
    PLIST_ENTRY ListHead = &OslLoaderBlock->LoaderBlock.BootDriverListHead;
    PLIST_ENTRY Entry, Next;
    ULONG Loaded = 0, Failed = 0;

    OslBuildBootDriverList(OslSystemVolume->BootFileSystem);

    for (Entry = ListHead->Flink; Entry != ListHead; Entry = Next)
    {
        PBOOT_DRIVER_NODE Node = CONTAINING_RECORD(Entry, BOOT_DRIVER_NODE, ListEntry.Link);
        PBOOT_DRIVER_LIST_ENTRY Driver = &Node->ListEntry;
        CHAR Directory[BL_MAX_PATH] = "", Name[64] = "";
        PLDR_DATA_TABLE_ENTRY Dte;
        NTSTATUS Status = STATUS_OBJECT_NAME_INVALID;

        Next = Entry->Flink;

        /* cmboot's strings are still physical, the kernel's view is set below */
        Driver->FilePath.Buffer = OslPaToVa(Driver->FilePath.Buffer);

        if (OslpSplitDriverPath(&Driver->FilePath, Directory, sizeof(Directory), Name, sizeof(Name)))
        {
            Dte = OslFindLoadedImage(Name);
            if (Dte)
            {
                Status = STATUS_SUCCESS;
            }
            else
            {
                Status = OslLoadImage(Directory, Name, NULL, LoaderBootDriver, 0, &Dte);
                if (NT_SUCCESS(Status))
                    Status = OslResolveImports(Directory, Dte);
            }
        }

        if (!NT_SUCCESS(Status))
        {
            /* The kernel decides from ErrorControl whether it can live without it */
            ERR("Boot driver %s%s failed: 0x%lx\n", Directory, Name, Status);
            if (OslTextMode)
                BlConsolePrint("  %s%s could not be loaded (0x%08lx)\n", Directory, Name, Status);

            RemoveEntryList(Entry);
            Failed++;
            continue;
        }

        Driver->LdrEntry = OslPaToVa(Dte);
        Driver->RegistryPath.Buffer = OslPaToVa(Driver->RegistryPath.Buffer);
        Node->Name.Buffer = OslPaToVa(Node->Name.Buffer);
        if (Node->Group.Buffer)
            Node->Group.Buffer = OslPaToVa(Node->Group.Buffer);
        Loaded++;
    }

    TRACE("%lu boot drivers loaded, %lu failed\n", Loaded, Failed);
}

/* Driver compatibility database, read by the kernel shim engine */
VOID
OslLoadOptionalData(VOID)
{
    PLOADER_PARAMETER_EXTENSION Extension = &OslLoaderBlock->Extension;
    CHAR Path[BL_MAX_PATH];
    PVOID Data;
    ULONG Size;

    BlPathCombine(Path, sizeof(Path), OslSystemRoot, "AppPatch\\drvmain.sdb");
    if (BlFileExists(OslSystemVolume, Path) &&
        NT_SUCCESS(OslLoadFile(Path, LoaderRegistryData, &Data, &Size)))
    {
        Extension->DrvDBImage = OslPaToVa(Data);
        Extension->DrvDBSize = Size;
    }
}

/* EOF */
