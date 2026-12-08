#ifndef GOPDEVICE_H
#define GOPDEVICE_H

#include <ntdef.h>
#include <ntifs.h>
#define __BROKEN__
#include <miniport.h>
#include <video.h>
#include <dderror.h>
#include <windef.h>
#include <drivers/bootvid/framebuf.h>
#include <reactos/rddm/rxgkmode.h>

#define GOP_TAG                     'dpoG'

#define GOP_DEFAULT_RED_MASK        0x00FF0000
#define GOP_DEFAULT_GREEN_MASK      0x0000FF00
#define GOP_DEFAULT_BLUE_MASK       0x000000FF

#define GOP_MODE_FREQUENCY          60
#define GOP_MIN_FREQUENCY           24
#define GOP_MAX_FREQUENCY           1000
#define GOP_MAX_MODES               (4 + RXGK_MODE_MAX)
#define GOP_MODE_DPI                96

#define GOP_MIN_DIMENSION           320
#define GOP_MAX_DIMENSION           16384

#define GOP_CONFIG_BUFFER_SIZE      1024
#define GOP_KEY_NAME_CHARS          64
#define GOP_MAX_KEYS                256
#define GOP_MAX_SEARCH_DEPTH        4

#define GOP_USE_WRITE_COMBINING     1

#define GOP_BLOB_WIDTH(Blob)        ((Blob)->ScreenWidth)
#define GOP_BLOB_HEIGHT(Blob)       ((Blob)->ScreenHeight)
#define GOP_BLOB_STRIDE(Blob)       ((Blob)->PixelsPerScanLine)
#define GOP_BLOB_BPP(Blob)          ((Blob)->BitsPerPixel)

#define GOP_BLOB_HAS_MASKS          1
#define GOP_BLOB_RED_MASK(Blob)     ((Blob)->PixelMasks.RedMask)
#define GOP_BLOB_GREEN_MASK(Blob)   ((Blob)->PixelMasks.GreenMask)
#define GOP_BLOB_BLUE_MASK(Blob)    ((Blob)->PixelMasks.BlueMask)

typedef struct _GOP_FB_CONFIG
{
    PHYSICAL_ADDRESS Base;
    ULONG Width;
    ULONG Height;
    ULONG PixelsPerScanLine;
    ULONG RedMask;
    ULONG GreenMask;
    ULONG BlueMask;
    ULONG RefreshMilliHz;
    ULONG MaxRefreshHz;
} GOP_FB_CONFIG, *PGOP_FB_CONFIG;

typedef struct _GOP_KEY_NAME
{
    KEY_BASIC_INFORMATION Basic;
    WCHAR Padding[GOP_KEY_NAME_CHARS];
} GOP_KEY_NAME, *PGOP_KEY_NAME;

typedef struct _GOP_DEVICE_EXTENSION
{
    PHYSICAL_ADDRESS FrameBufferPhysical;
    PVOID FrameBufferMapped;
    ULONG FrameBufferLength;
    ULONG VideoRamLength;
    ULONG ScreenWidth;
    ULONG ScreenHeight;
    ULONG Stride;
    ULONG RedMask;
    ULONG GreenMask;
    ULONG BlueMask;
    ULONG ModeCount;
    ULONG CurrentMode;
    ULONG ModeFrequency[GOP_MAX_MODES];
    ULONG ModeWidth[GOP_MAX_MODES];
    ULONG ModeHeight[GOP_MAX_MODES];
    ULONG BaseModeCount;            /* the native resolution, at the rates of GopSwitchRates */

    /* A hardware driver that scales smaller modes onto the panel */
    RXGK_MODE_INTERFACE Hw;
    PFILE_OBJECT HwFile;
    ULONG ShownWidth;
    ULONG ShownHeight;
} GOP_DEVICE_EXTENSION, *PGOP_DEVICE_EXTENSION;

#endif
