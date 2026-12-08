
spec2def(dxgmms2.sys dxgmms2.spec ADD_IMPORTLIB)

list(APPEND SOURCE
    shed/vidsch.c
    shed/vidsch_sw.c
    vram/vidmm.c
    dxgmms.c
    dxgmms.h)

add_library(dxgmms2 MODULE
    ${SOURCE}
    dxgmms2.rc
    ${CMAKE_CURRENT_BINARY_DIR}/dxgmms2.def)

set_module_type(dxgmms2 kernelmodedriver)
target_link_libraries(dxgmms2 ${PSEH_LIB})
add_importlibs(dxgmms2 ntoskrnl hal)
add_pch(dxgmms2 dxgmms.h SOURCE)
add_cd_file(TARGET dxgmms2 DESTINATION reactos/system32/drivers NO_CAB FOR all)
