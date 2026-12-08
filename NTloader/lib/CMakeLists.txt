##
## PROJECT:     NocturnalOS Boot Library
## LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
## PURPOSE:     Boot library shared by the boot manager and the OS loader
## COPYRIGHT:   Copyright 2026 Nasralvchugun
##

list(APPEND NTL_LIB_SOURCE
    debug/dbgport.c
    firmware/devpath.c
    firmware/fwinit.c
    firmware/fwtime.c
    firmware/fwvar.c
    fs/efifs.c
    fs/isofs.c
    fs/volume.c
    gfx/console.c
    gfx/display.c
    gfx/draw.c
    gfx/fontdata.c
    gfx/splash.c
    gfx/text.c
    hw/acpi.c
    input/keyboard.c
    io/blkdev.c
    misc/rtlsupp.c
    misc/string.c
    mm/heap.c
    mm/pagealloc.c)

add_library(ntlbootlib ${NTL_LIB_SOURCE})
add_dependencies(ntlbootlib bugcodes asm xdk psdk)
