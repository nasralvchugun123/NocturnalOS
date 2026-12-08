##
## PROJECT:     NocturnalOS Boot Library
## LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
## PURPOSE:     Runtime library for the boot environment
## COPYRIGHT:   Copyright 2026 Nasralvchugun
##

# The shared RTL, minus what needs SEH, the kernel's NLS tables or the debugger
set(NTL_RTL_DIR ${REACTOS_SOURCE_DIR}/sdk/lib/rtl)

list(APPEND NTL_RTL_SOURCE
    ${NTL_RTL_DIR}/bitmap.c
    ${NTL_RTL_DIR}/bitmap64.c
    ${NTL_RTL_DIR}/byteswap.c
    ${NTL_RTL_DIR}/compress.c
    ${NTL_RTL_DIR}/crc32.c
    ${NTL_RTL_DIR}/image.c
    ${NTL_RTL_DIR}/largeint.c
    ${NTL_RTL_DIR}/mem.c
    ${NTL_RTL_DIR}/random.c
    ${NTL_RTL_DIR}/unicode.c
    rtlnls.c)

add_library(ntlrtl ${NTL_RTL_SOURCE})
target_include_directories(ntlrtl PRIVATE ${NTL_RTL_DIR})
target_compile_definitions(ntlrtl PRIVATE NO_RTL_INLINES _BLDR_ _NTSYSTEM_)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU" OR CMAKE_C_COMPILER_ID STREQUAL "Clang")
    target_compile_options(ntlrtl PRIVATE -mno-sse)
endif()
add_dependencies(ntlrtl psdk asm xdk)
