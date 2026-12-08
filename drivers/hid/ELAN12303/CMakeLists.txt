list(APPEND SOURCE
    driver.c
    dr_HW.c)

add_library(ELAN12303 MODULE ${SOURCE})
set_module_type(ELAN12303 kernelmodedriver)
add_importlibs(ELAN12303 ntoskrnl hal hidclass hidparse)
add_cd_file(TARGET ELAN12303 DESTINATION reactos/system32/drivers NO_CAB FOR all)