
add_subdirectory(core)

include_directories(
    ${REACTOS_SOURCE_DIR}/win32ss
    ${REACTOS_SOURCE_DIR}/win32ss/include)

add_executable(dwm dwm.c dwm.rc)
set_module_type(dwm win32gui UNICODE)
add_importlibs(dwm dwmcore advapi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET dwm DESTINATION reactos/system32 FOR all)
