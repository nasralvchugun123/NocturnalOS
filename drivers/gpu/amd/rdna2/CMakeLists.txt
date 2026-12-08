
list(APPEND SOURCE
    accel.c
    dcn.c
    gmc.c
    mmio.c
    psp.c
    rdna2.c
    sdma.c
    smu.c
    rdna2.h
    rdna2_fw.h
    rdna2_regs.h)

list(APPEND PCH_SKIP_SOURCE
    guid.c)

add_library(amdrdna2 MODULE
    ${SOURCE}
    ${PCH_SKIP_SOURCE}
    amdrdna2.rc)
add_pch(amdrdna2 rdna2.h "${PCH_SKIP_SOURCE}")

set_module_type(amdrdna2 kernelmodedriver)
target_link_libraries(amdrdna2 ${PSEH_LIB})
add_importlibs(amdrdna2 ntoskrnl hal)
add_cd_file(TARGET amdrdna2 DESTINATION reactos/system32/drivers FOR all)
add_driver_inf(amdrdna2 amdrdna2.inf)

# Microcode from linux-firmware, redistributable as is (firmware/LICENSE.amdgpu)
foreach(_fw gc_10_3_7_ce gc_10_3_7_me gc_10_3_7_mec gc_10_3_7_pfp gc_10_3_7_rlc sdma_5_2_7 psp_13_0_8_toc)
    add_cd_file(FILE "${CMAKE_CURRENT_SOURCE_DIR}/firmware/${_fw}.bin" DESTINATION reactos/system32/drivers FOR all)
endforeach()
