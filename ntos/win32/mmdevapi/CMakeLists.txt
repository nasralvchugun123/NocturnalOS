
remove_definitions(-D_WIN32_WINNT=0x502)
add_definitions(-D_WIN32_WINNT=0x600 -D_FORCENAMELESSUNION)

spec2def(mmdevapi.dll mmdevapi.spec ADD_IMPORTLIB)

list(APPEND SOURCE
    audiosessionmanager.c
    audiovolume.c
    client.c
    devenum.c
    main.c
    session.c
    spatialaudio.c
    ${CMAKE_CURRENT_BINARY_DIR}/mmdevapi_stubs.c
    ${CMAKE_CURRENT_BINARY_DIR}/mmdevapi.def)

add_library(mmdevapi MODULE ${SOURCE})
set_module_type(mmdevapi win32dll)
add_idl_reg_scripts(mmdevapi registry mmdevapi_classes.idl)
target_link_libraries(mmdevapi wine wine_dll_register wine_dll_canunload uuid)
add_importlibs(mmdevapi ole32 oleaut32 user32 advapi32 version msvcrt kernel32 ntdll)
add_delay_importlibs(mmdevapi winmm)
add_dependencies(mmdevapi dxsdk)
add_cd_file(TARGET mmdevapi DESTINATION reactos/system32 FOR all)
set_wine_module(mmdevapi)
