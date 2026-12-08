
# vcruntime140.dll from Wine 11.0: mostly forwards to ucrtbase

remove_definitions(-D_WIN32_WINNT=0x502)
add_definitions(-D_WIN32_WINNT=0x600)

spec2def(vcruntime140.dll vcruntime140.spec ADD_IMPORTLIB)

list(APPEND SOURCE
    misc.c
    ${CMAKE_CURRENT_BINARY_DIR}/vcruntime140_stubs.c
    ${CMAKE_CURRENT_BINARY_DIR}/vcruntime140.def)

add_library(vcruntime140 MODULE ${SOURCE})
set_module_type(vcruntime140 win32dll ENTRYPOINT 0)
target_link_libraries(vcruntime140 wine)
add_importlibs(vcruntime140 ucrtbase kernel32 ntdll)
add_cd_file(TARGET vcruntime140 DESTINATION reactos/system32 FOR all)
set_wine_module(vcruntime140)
