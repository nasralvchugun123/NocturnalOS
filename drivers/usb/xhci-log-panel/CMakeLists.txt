include_directories(${REACTOS_SOURCE_DIR}/drivers/usb/usbxhci)

add_executable(xhci-log-panel WIN32
    xhci_log_panel.c)

set_module_type(xhci-log-panel win32gui UNICODE)
add_importlibs(xhci-log-panel user32 gdi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET xhci-log-panel DESTINATION reactos/system32 FOR all)
