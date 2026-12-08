
list(APPEND SOURCE
    acpi.c
    dwi2c.c
    elan.c
    hidi2c.c
    rdesc.c
    hidi2c.h)

add_library(hidi2c MODULE ${SOURCE} hidi2c.rc)
set_module_type(hidi2c kernelmodedriver)
add_importlibs(hidi2c hidclass ntoskrnl hal)
add_cd_file(TARGET hidi2c DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(hidi2c hidi2c.inf)
