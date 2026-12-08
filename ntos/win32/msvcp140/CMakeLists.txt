
# msvcp140.dll from Wine 11.0, built from the msvcp90 sources (PARENTSRC in Wine)

remove_definitions(-D_WIN32_WINNT=0x502 -DWINVER=0x502)
add_definitions(-D_WIN32_WINNT=0x601 -DWINVER=0x601 -D_MSVCP_VER=140 -D_CRTIMP=)
# Same workarounds as ntos/win32/msvcrt
add_definitions(-DI64_MIN=_I64_MIN -DI64_MAX=_I64_MAX -DUI64_MAX=_UI64_MAX -DSH_DENYNO=_SH_DENYNO)
# Like ucrtbase: the UCRT headers instead of the old CRT ones
get_property(INCLUDE_DIRS DIRECTORY . PROPERTY INCLUDE_DIRECTORIES)
list(REMOVE_ITEM INCLUDE_DIRS "${REACTOS_SOURCE_DIR}/sdk/include/crt")
set_property(DIRECTORY . PROPERTY INCLUDE_DIRECTORIES ${INCLUDE_DIRS})
include_directories(${REACTOS_SOURCE_DIR}/sdk/include/ucrt ../msvcp90)

spec2def(msvcp140.dll msvcp140.spec ADD_IMPORTLIB)

list(APPEND SOURCE
    ../msvcp90/details.c
    ../msvcp90/exception.c
    ../msvcp90/ios.c
    ../msvcp90/locale.c
    ../msvcp90/math.c
    ../msvcp90/memory.c
    ../msvcp90/misc.c
    ../msvcp90/msvcp_main.c
    ../msvcp90/string.c
    ${CMAKE_CURRENT_BINARY_DIR}/msvcp140_stubs.c
    ${CMAKE_CURRENT_BINARY_DIR}/msvcp140.def)

add_library(msvcp140 MODULE ${SOURCE} version.rc)
set_module_type(msvcp140 win32dll)
target_link_libraries(msvcp140 wine)
if(NOT MSVC)
    target_compile_options(msvcp140 PRIVATE -Wno-unused-function -Wno-unused-variable)
endif()
add_importlibs(msvcp140 vcruntime140 ucrtbase kernel32 ntdll)
add_cd_file(TARGET msvcp140 DESTINATION reactos/system32 FOR all)
set_wine_module(msvcp140)
