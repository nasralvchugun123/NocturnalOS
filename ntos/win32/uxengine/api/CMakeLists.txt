
spec2def(uxeapi.dll uxeapi.spec ADD_IMPORTLIB)

add_library(uxeapi MODULE
    uxeapi.c
    uxeapi.rc
    ${CMAKE_CURRENT_BINARY_DIR}/uxeapi.def)

set_module_type(uxeapi win32dll UNICODE)
add_importlibs(uxeapi user32 msvcrt kernel32 ntdll)
add_cd_file(TARGET uxeapi DESTINATION reactos/system32 FOR all)
