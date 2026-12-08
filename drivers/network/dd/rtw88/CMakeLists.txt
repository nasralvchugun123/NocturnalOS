
# rtw88 core from Linux (GPL-2.0 OR BSD-3-Clause), built against the compat layer
list(APPEND LINUX_SOURCE
    core/main.c
    core/mac80211.c
    core/util.c
    core/tx.c
    core/rx.c
    core/mac.c
    core/phy.c
    core/coex.c
    core/efuse.c
    core/fw.c
    core/ps.c
    core/sec.c
    core/bf.c
    core/sar.c
    core/regd.c
    core/rtw8822c.c
    core/rtw8822c_table.c
    glue/rtwpci.c
    glue/station.c
    glue/crypto.c)

list(APPEND NT_SOURCE
    glue/compat.c
    glue/ndis.c)

set_source_files_properties(${LINUX_SOURCE} PROPERTIES
    COMPILE_DEFINITIONS "RTW_NOCTURNAL"
    COMPILE_OPTIONS "-std=gnu11;-fno-strict-aliasing;-Wno-error;-w;-Werror=implicit-function-declaration;-Werror=int-conversion;-Werror=incompatible-pointer-types;-Werror=implicit-int")

set_source_files_properties(${NT_SOURCE} PROPERTIES
    COMPILE_DEFINITIONS "NDIS51_MINIPORT;NDIS_MINIPORT_DRIVER;NDIS_LEGACY_MINIPORT=1")

add_library(rtw88 MODULE ${LINUX_SOURCE} ${NT_SOURCE} rtw88.rc)
# rtw88 has debug.h, rx.h and fw.h of its own, they must win over the SDK ones
target_include_directories(rtw88 BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/compat/include
    ${CMAKE_CURRENT_SOURCE_DIR}/compat
    ${CMAKE_CURRENT_SOURCE_DIR}/core
    ${CMAKE_CURRENT_SOURCE_DIR}/glue)
set_module_type(rtw88 kernelmodedriver)
target_link_libraries(rtw88 libcntpr)
add_importlibs(rtw88 ndis ntoskrnl hal)
add_cd_file(TARGET rtw88 DESTINATION reactos/system32/drivers FOR all)
add_cd_file(FILE "${CMAKE_CURRENT_SOURCE_DIR}/firmware/rtw8822c_fw.bin" DESTINATION reactos/system32/drivers FOR all)
add_driver_inf(rtw88 netrtw88.inf)
