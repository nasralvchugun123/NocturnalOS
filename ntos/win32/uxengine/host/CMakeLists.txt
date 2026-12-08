
include_directories(${REACTOS_SOURCE_DIR}/win32ss/include)

list(APPEND SOURCE
    main.c
    catalog.c
    registry.c
    render_stock.c
    render_native.c)

add_executable(uxehost WIN32 ${SOURCE} uxehost.rc)
set_module_type(uxehost win32gui UNICODE)
add_importlibs(uxehost advapi32 user32 gdi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET uxehost DESTINATION reactos/system32 FOR all)
