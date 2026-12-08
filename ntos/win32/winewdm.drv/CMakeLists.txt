
# mmdevapi driver: Wine's mmdevapi call table on top of waveOut (wdmaud.drv)

remove_definitions(-D_WIN32_WINNT=0x502)
add_definitions(-D_WIN32_WINNT=0x600 -D_FORCENAMELESSUNION)

spec2def(winewdm.drv winewdm.spec)

list(APPEND SOURCE
    wdm.c
    ${CMAKE_CURRENT_BINARY_DIR}/winewdm.def)

add_library(winewdm.drv MODULE ${SOURCE})
set_module_type(winewdm.drv win32dll)
set_target_properties(winewdm.drv PROPERTIES SUFFIX "")
target_link_libraries(winewdm.drv wine uuid)
add_importlibs(winewdm.drv winmm msvcrt kernel32 ntdll)
add_dependencies(winewdm.drv psdk)
add_cd_file(TARGET winewdm.drv DESTINATION reactos/system32 FOR all)
set_wine_module(winewdm.drv)
