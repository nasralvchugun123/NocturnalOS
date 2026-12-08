
add_executable(noctlog WIN32 noctlog.c)
set_module_type(noctlog win32gui UNICODE)
add_importlibs(noctlog advapi32 user32 gdi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET noctlog DESTINATION reactos/system32 FOR all)
