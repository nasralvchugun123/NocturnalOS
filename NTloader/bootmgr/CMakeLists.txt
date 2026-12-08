##
## PROJECT:     NocturnalOS Boot Manager
## LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
## PURPOSE:     bootmgfw.efi
## COPYRIGHT:   Copyright 2026 Nasralvchugun
##

list(APPEND BOOTMGR_SOURCE
    bmadvanced.c
    bmconsole.c
    bmfwent.c
    bmlaunch.c
    bmmain.c
    bmoptions.c
    bmscan.c
    bmui.c)

add_executable(bootmgfw ${BOOTMGR_SOURCE})
target_link_libraries(bootmgfw ntlbootlib ntlrtl libcntpr)
ntloader_efi_application(bootmgfw)
