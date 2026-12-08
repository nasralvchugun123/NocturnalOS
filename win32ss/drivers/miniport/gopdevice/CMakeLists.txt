list(APPEND SOURCE
    gopdevice.c
    gopdevice.h)

add_library(gopdevice MODULE ${SOURCE} gopdevice.rc)
set_module_type(gopdevice kernelmodedriver)
add_importlibs(gopdevice videoprt ntoskrnl)
target_link_libraries(gopdevice libcntpr)
add_pch(gopdevice gopdevice.h SOURCE)
add_cd_file(TARGET gopdevice DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_registry_inf(gopdevice_reg.inf)