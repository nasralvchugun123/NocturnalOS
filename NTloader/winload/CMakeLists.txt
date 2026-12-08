##
## PROJECT:     NocturnalOS OS Loader
## LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
## PURPOSE:     winload.efi
## COPYRIGHT:   Copyright 2026 Nasralvchugun
##

list(APPEND WINLOAD_SOURCE
    oslblock.c
    oslconfig.c
    oslhive.c
    oslimage.c
    oslmain.c
    oslmemory.c
    oslmodules.c
    amd64/oslarch.c
    # The kernel's boot driver list logic, shared as is
    ${REACTOS_SOURCE_DIR}/ntoskrnl/config/cmboot.c)

add_asm_files(winload_asm amd64/oslxfer.S)

add_executable(winload ${WINLOAD_SOURCE} ${winload_asm})
target_include_directories(winload PRIVATE ${REACTOS_SOURCE_DIR}/ntoskrnl/include)
target_link_libraries(winload ntlbootlib blcmlib ntlrtl libcntpr)
ntloader_efi_application(winload)

# Each installation carries its own OS loader next to its kernel
add_cd_file(TARGET winload DESTINATION reactos/system32 NO_CAB FOR all)
