
if(DLL_EXPORT_VERSION GREATER_EQUAL 0x600)
    spec2def(uxtheme.dll uxtheme_vista.spec ADD_IMPORTLIB)
else()
    spec2def(uxtheme.dll uxtheme.spec ADD_IMPORTLIB)
endif()

list(APPEND SOURCE
    stub.c
    paintbuf.c
    ${CMAKE_CURRENT_BINARY_DIR}/uxtheme_stubs.c)

add_library(uxtheme MODULE
    ${SOURCE}
    uxtheme.rc
    ${CMAKE_CURRENT_BINARY_DIR}/uxtheme.def)

set_module_type(uxtheme win32dll UNICODE)
add_importlibs(uxtheme user32 gdi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET uxtheme DESTINATION reactos/system32 FOR all)
