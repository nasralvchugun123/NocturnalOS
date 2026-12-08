
list(APPEND SOURCE
    diag.c
    event.c
    hw.c
    mem.c
    pdo.c
    port.c
    ring.c
    slot.c
    urb.c
    usbxhci.c
    xfer.c
    usbxhci.h
    xhci_diag_shared.h
    xhci_hw.h)

list(APPEND PCH_SKIP_SOURCE
    guid.c)

add_library(usbxhci MODULE
    ${SOURCE}
    ${PCH_SKIP_SOURCE}
    usbxhci.rc)
add_pch(usbxhci usbxhci.h "${PCH_SKIP_SOURCE}")

set_module_type(usbxhci kernelmodedriver)
target_link_libraries(usbxhci ${PSEH_LIB})
add_importlibs(usbxhci ntoskrnl hal)
add_cd_file(TARGET usbxhci DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(usbxhci usbxhci.inf)
