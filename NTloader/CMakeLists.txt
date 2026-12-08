##
## PROJECT:     NocturnalOS NT Loader
## LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
## PURPOSE:     Boot manager, OS loader and their shared library
## COPYRIGHT:   Copyright 2026 Nasralvchugun
##

if(NOT ARCH STREQUAL "amd64")
    message(FATAL_ERROR "The NT loader is UEFI x64 only")
endif()

# Boot media and the setup data that goes on it. First: bootdata defines
# reactos_cab, which every other module adds its files to.
include(media.cmake)
add_subdirectory(bootdata)

# Everything below runs in the UEFI boot environment
include_directories(BEFORE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${REACTOS_SOURCE_DIR}/sdk/include/reactos/edk2)

add_definitions(-D_NTHAL_ -D_BLDR_ -D_NTSYSTEM_)

if(CMAKE_C_COMPILER_ID STREQUAL "GNU" OR CMAKE_C_COMPILER_ID STREQUAL "Clang")
    # No floating point or SSE state in the boot environment
    add_compile_options(-mno-sse)
endif()

# A PE32+ EFI application, relocatable, stripped
function(ntloader_efi_application _target)
    set_target_properties(${_target} PROPERTIES SUFFIX ".efi")
    set_subsystem(${_target} 10)
    set_entrypoint(${_target} EfiEntry)
    target_link_options(${_target} PRIVATE
        -Wl,--exclude-all-symbols,--file-alignment,0x200,--section-alignment,0x1000
        -Wl,--dynamicbase)
    add_custom_command(TARGET ${_target}
        POST_BUILD
        COMMAND ${CMAKE_STRIP} --remove-section=.rossym $<TARGET_FILE:${_target}>
        COMMAND ${CMAKE_STRIP} --strip-all $<TARGET_FILE:${_target}>)
    add_dependencies(${_target} bugcodes asm xdk)
endfunction()

add_subdirectory(rtl)
add_subdirectory(lib)
add_subdirectory(bootmgr)
add_subdirectory(winload)
