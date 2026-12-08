
include_directories(
    ${REACTOS_SOURCE_DIR}/win32ss
    ${REACTOS_SOURCE_DIR}/win32ss/include)

spec2def(dwmcore.dll dwmcore.spec ADD_IMPORTLIB)

list(APPEND SOURCE
    dwmcore.c
    dwmcomp.c)

add_library(dwmcore MODULE
    ${SOURCE}
    dwmcore.rc
    ${CMAKE_CURRENT_BINARY_DIR}/dwmcore.def)

set_module_type(dwmcore win32dll UNICODE)
add_importlibs(dwmcore win32u msvcrt kernel32 ntdll)

if(NOT MSVC)
    # The pixel loops: built for speed whatever the build, vectorized (plain memory)
    set_property(SOURCE dwmcomp.c APPEND PROPERTY COMPILE_OPTIONS -O2 -ftree-vectorize)
    if(ARCH STREQUAL "amd64")
        set_property(SOURCE dwmcomp.c APPEND PROPERTY COMPILE_OPTIONS -Wa,-muse-unaligned-vector-move)
    endif()
endif()

add_cd_file(TARGET dwmcore DESTINATION reactos/system32 FOR all)
