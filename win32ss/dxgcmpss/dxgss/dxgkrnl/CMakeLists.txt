
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/../dxgmms)

list(APPEND SOURCE
    main.c
    hmgr.c
    adapter.c
    device.c
    dxgkrnl.h
    dpiport.h)

# The display port interface is built for another DDI revision than the PCH
list(APPEND PCH_SKIP_SOURCE
    dpi.c
    dpicb.c
    dpipnp.c
    dpipower.c
    dpi.h
    guid.c)

add_library(dxgkrnl MODULE ${SOURCE} ${PCH_SKIP_SOURCE} dxgkrnl.rc)
set_module_type(dxgkrnl kernelmodedriver)
target_link_libraries(dxgkrnl ${PSEH_LIB})
add_importlibs(dxgkrnl dxgmms2 ntoskrnl hal)
add_pch(dxgkrnl dxgkrnl.h "${PCH_SKIP_SOURCE}")
add_cd_file(TARGET dxgkrnl DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_registry_inf(dxgkrnl_reg.inf)
