
include_directories(${REACTOS_SOURCE_DIR}/ntos/win32/uxengine/include)

add_executable(uxengine WIN32 uxengine.c uxengine.rc)
set_module_type(uxengine win32gui UNICODE)
add_importlibs(uxengine uxeapi user32 gdi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET uxengine DESTINATION reactos/system32 FOR all)
