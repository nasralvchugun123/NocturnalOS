
list(APPEND SOURCE
    accel.c
    engine.c
    gen9.c
    gtt.c
    sim.c
    uncore.c
    gen9.h
    gen9_regs.h)

list(APPEND PCH_SKIP_SOURCE
    guid.c)

add_library(intelgen9 MODULE
    ${SOURCE}
    ${PCH_SKIP_SOURCE}
    intelgen9.rc)
add_pch(intelgen9 gen9.h "${PCH_SKIP_SOURCE}")

set_module_type(intelgen9 kernelmodedriver)
target_link_libraries(intelgen9 ${PSEH_LIB})
add_importlibs(intelgen9 ntoskrnl hal)
add_cd_file(TARGET intelgen9 DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(intelgen9 intelgen9.inf)
