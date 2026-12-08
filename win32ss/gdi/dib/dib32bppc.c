/*
 * PROJECT:         Win32 subsystem
 * LICENSE:         See COPYING in the top level directory
 * FILE:            win32ss/gdi/dib/dib32bppc.c
 * PURPOSE:         C language equivalents of asm optimised 32bpp functions
 * PROGRAMMERS:     Jason Filby
 *                  Magnus Olsen
 */

#include <win32k.h>

#define NDEBUG
#include <debug.h>

VOID
DIB_32BPP_HLine(SURFOBJ *SurfObj, LONG x1, LONG x2, LONG y, ULONG c)
{
  PBYTE byteaddr = (PBYTE)((ULONG_PTR)SurfObj->pvScan0 + y * SurfObj->lDelta);

  if (x2 > x1)
    GreFill32((PULONG)byteaddr + x1, c, (SIZE_T)(x2 - x1));
}

BOOLEAN
DIB_32BPP_ColorFill(SURFOBJ* DestSurface, RECTL* DestRect, ULONG color)
{
  /* Make WellOrdered by making top < bottom and left < right */
  RECTL_vMakeWellOrdered(DestRect);

  GreFillRect32((PUCHAR)DestSurface->pvScan0 + DestRect->top * DestSurface->lDelta + DestRect->left * 4,
                DestSurface->lDelta,
                DestRect->right - DestRect->left,
                DestRect->bottom - DestRect->top,
                color);

  return TRUE;
}
