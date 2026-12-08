
# vcruntime140_1.dll, after Wine 11.0. Wine builds __CxxFrameHandler4 into this
# dll from msvcrt/handler4.c; here the same code lives in ucrtbase (through
# msvcrt_shared), so the export is forwarded there.

spec2def(vcruntime140_1.dll vcruntime140_1.spec)

add_library(vcruntime140_1 MODULE
    version.rc
    ${CMAKE_CURRENT_BINARY_DIR}/vcruntime140_1_stubs.c
    ${CMAKE_CURRENT_BINARY_DIR}/vcruntime140_1.def)
set_module_type(vcruntime140_1 win32dll ENTRYPOINT 0)
add_importlibs(vcruntime140_1 kernel32 ntdll)
add_cd_file(TARGET vcruntime140_1 DESTINATION reactos/system32 FOR all)
set_wine_module(vcruntime140_1)
