/*
 * PROJECT:     NocturnalOS Boot Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Finding installed systems without a configuration file
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <bm.h>

DBG_DEFAULT_CHANNEL(BOOTMGR);

/* GLOBALS ********************************************************************/

/*
 * A system is a directory with System32\ntoskrnl.exe and the matching OS
 * loader next to it. Only our own directory names are probed: a Windows
 * installation also has both files and must never be started with our
 * loader parameters.
 */
static const PCSTR BmpSystemRoots[] =
{
    "\\ReactOS\\",
    "\\NocturnalOS\\",
};

static LIST_ENTRY BmpInstallations = { &BmpInstallations, &BmpInstallations };
static ULONG BmpInstallationCount;

/* FUNCTIONS ******************************************************************/

PLIST_ENTRY
BmGetInstallations(VOID)
{
    return &BmpInstallations;
}

ULONG
BmGetInstallationCount(VOID)
{
    return BmpInstallationCount;
}

PBM_INSTALLATION
BmGetInstallationByIndex(
    _In_ ULONG Index)
{
    PLIST_ENTRY Entry;

    for (Entry = BmpInstallations.Flink; Entry != &BmpInstallations; Entry = Entry->Flink)
    {
        if (Index-- == 0)
            return CONTAINING_RECORD(Entry, BM_INSTALLATION, ListEntry);
    }

    return NULL;
}

PBL_BLOCK_DEVICE
BmGetBootDevice(VOID)
{
    return BlpLoadedImage->DeviceHandle ? BlDeviceFromHandle(BlpLoadedImage->DeviceHandle) : NULL;
}

static
PBL_BLOCK_DEVICE
BmpWholeDevice(
    _In_opt_ PBL_BLOCK_DEVICE Device)
{
    return (Device && Device->Parent) ? Device->Parent : Device;
}

static
VOID
BmpDescribeLocation(
    _Inout_ PBM_INSTALLATION Installation)
{
    PBL_BLOCK_DEVICE Device = Installation->Volume->Device;
    PBL_BLOCK_DEVICE Disk = BmpWholeDevice(Device);
    PCSTR Bus = "";

    if (!Device || !Disk)
    {
        RtlStringCbPrintfA(Installation->Location, sizeof(Installation->Location),
                           "%s", Installation->SystemRoot);
        return;
    }

    if (Disk->Usb)
        Bus = "USB ";

    if (Disk->Kind == BlDeviceCdRom)
    {
        RtlStringCbPrintfA(Installation->Location, sizeof(Installation->Location),
                           "%sCD/DVD %lu, %s",
                           Bus, Disk->ArcNumber, Installation->SystemRoot);
    }
    else if (Device->Kind == BlDevicePartition)
    {
        RtlStringCbPrintfA(Installation->Location, sizeof(Installation->Location),
                           "%sDisk %lu, partition %lu, %lu GB, %s",
                           Bus,
                           Disk->ArcNumber,
                           Device->PartitionNumber,
                           (ULONG)((Device->BlockCount * Device->BlockSize) >> 30),
                           Installation->SystemRoot);
    }
    else
    {
        RtlStringCbPrintfA(Installation->Location, sizeof(Installation->Location),
                           "%sDisk %lu, %s", Bus, Disk->ArcNumber, Installation->SystemRoot);
    }
}

static
VOID
BmpProbeVolume(
    _In_ PBL_VOLUME Volume,
    _In_opt_ PBL_BLOCK_DEVICE BootDisk)
{
    CHAR Path[BL_MAX_PATH];
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(BmpSystemRoots); Index++)
    {
        PBM_INSTALLATION Installation;

        BlPathCombine(Path, sizeof(Path), BmpSystemRoots[Index], "System32\\ntoskrnl.exe");
        if (!BlFileExists(Volume, Path))
            continue;

        BlPathCombine(Path, sizeof(Path), BmpSystemRoots[Index], "System32\\winload.efi");
        if (!BlFileExists(Volume, Path))
        {
            WARN("%s on %s has no OS loader, skipped\n",
                 BmpSystemRoots[Index], Volume->Device ? Volume->Device->ArcName : "?");
            continue;
        }

        Installation = BlMmAllocateHeap(sizeof(*Installation));
        if (!Installation)
            return;

        Installation->Volume = Volume;
        RtlStringCbCopyA(Installation->SystemRoot, sizeof(Installation->SystemRoot), BmpSystemRoots[Index]);

        /* Read only media, or a setup source: run live */
        BlPathCombine(Path, sizeof(Path), BmpSystemRoots[Index], "txtsetup.sif");
        Installation->InstallMedia = (Volume->Driver == &BlpIsoFsDriver) || BlFileExists(Volume, Path);

        Installation->OnBootDisk = BootDisk && (BmpWholeDevice(Volume->Device) == BootDisk);

        RtlStringCbCopyA(Installation->Name, sizeof(Installation->Name),
                         Installation->InstallMedia ? "NocturnalOS Setup" : "NocturnalOS");
        BmpDescribeLocation(Installation);

        InsertTailList(&BmpInstallations, &Installation->ListEntry);
        BmpInstallationCount++;

        TRACE("Found %s at %s\n", Installation->Name, Installation->Location);
    }
}

NTSTATUS
BmScanInstallations(VOID)
{
    PLIST_ENTRY Entry;
    PBL_BLOCK_DEVICE BootDisk;

    InitializeListHead(&BmpInstallations);
    BmpInstallationCount = 0;

    BlDeviceEnumerate();
    BlVolumeEnumerate();

    BootDisk = BmpWholeDevice(BmGetBootDevice());

    for (Entry = BlVolumeGetList()->Flink; Entry != BlVolumeGetList(); Entry = Entry->Flink)
        BmpProbeVolume(CONTAINING_RECORD(Entry, BL_VOLUME, ListEntry), BootDisk);

    /* Several systems with the same name: tell them apart by place */
    if (BmpInstallationCount > 1)
    {
        for (Entry = BmpInstallations.Flink; Entry != &BmpInstallations; Entry = Entry->Flink)
        {
            PBM_INSTALLATION Installation = CONTAINING_RECORD(Entry, BM_INSTALLATION, ListEntry);
            PBL_BLOCK_DEVICE Disk = BmpWholeDevice(Installation->Volume->Device);

            if (Disk && !Installation->InstallMedia)
            {
                CHAR Suffix[24];

                RtlStringCbPrintfA(Suffix, sizeof(Suffix), " (disk %lu)", Disk->ArcNumber);
                RtlStringCbCatA(Installation->Name, sizeof(Installation->Name), Suffix);
            }
        }
    }

    return BmpInstallationCount ? STATUS_SUCCESS : STATUS_NOT_FOUND;
}

/* The system on the disk we were started from, else the first installed one */
PBM_INSTALLATION
BmGetDefaultInstallation(VOID)
{
    PLIST_ENTRY Entry;
    PBM_INSTALLATION First = NULL, Installed = NULL;

    for (Entry = BmpInstallations.Flink; Entry != &BmpInstallations; Entry = Entry->Flink)
    {
        PBM_INSTALLATION Installation = CONTAINING_RECORD(Entry, BM_INSTALLATION, ListEntry);

        if (Installation->OnBootDisk)
            return Installation;

        if (!First)
            First = Installation;
        if (!Installed && !Installation->InstallMedia)
            Installed = Installation;
    }

    return Installed ? Installed : First;
}

/* EOF */
