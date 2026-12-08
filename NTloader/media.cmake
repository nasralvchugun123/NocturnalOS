##
## PROJECT:     NocturnalOS NT Loader
## LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
## PURPOSE:     Boot media: the UEFI El Torito image and the boot CD
## COPYRIGHT:   Copyright 2026 Nasralvchugun
##

# UEFI boots from a small FAT image holding the boot manager as the
# removable media path, \EFI\BOOT\BOOTX64.EFI. Nothing else is needed:
# the boot manager finds the system on the CD by itself.
set(NTL_EFISYS ${CMAKE_CURRENT_BINARY_DIR}/efisys.bin)

add_custom_command(
    OUTPUT ${NTL_EFISYS}
    COMMAND ${CMAKE_COMMAND} -E remove -f ${NTL_EFISYS}
    COMMAND native-fatten ${NTL_EFISYS} -format 2880 EFIBOOT
        -mkdir EFI -mkdir EFI/BOOT -add $<TARGET_FILE:bootmgfw> EFI/BOOT/bootx64.efi
    DEPENDS native-fatten bootmgfw
    VERBATIM)
add_custom_target(efisys DEPENDS ${NTL_EFISYS})

# Directory guaranteed empty: mkisofs puts the boot catalog in it, and
# empty directories of the live system are grafted from it
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/empty)

file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/bootfiles.sort
    "${CMAKE_CURRENT_BINARY_DIR}/empty/boot.catalog 2\n${NTL_EFISYS} 1\n")

set(ISO_MANUFACTURER "NocturnalOS Project")
set(ISO_VOLNAME      "NoctOSXD")

set(ISO_COMMON_OPTIONS
    -iso-level 4 -publisher ${ISO_MANUFACTURER} -preparer ${ISO_MANUFACTURER}
    -volid ${ISO_VOLNAME} -volset ${ISO_VOLNAME})
set(ISO_LAYOUT_OPTIONS
    -duplicates-once -no-cache-inodes -graft-points)
set(ISO_BOOT_FILES_OPTIONS
    -hide boot.catalog -sort ${CMAKE_CURRENT_BINARY_DIR}/bootfiles.sort)
set(ISO_BOOT_OPTIONS
    -eltorito-platform efi -eltorito-boot loader/efisys.bin -no-emul-boot)

# Profile directories of the live system
function(add_allusers_profile_dirs _image_filelist _rootdir)
    foreach(_dir Music Pictures Videos Favorites Documents Templates)
        file(APPEND ${_image_filelist} "${_rootdir}/Public/${_dir}=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    endforeach()
endfunction()

function(add_user_profile_dirs _image_filelist _rootdir _username)
    foreach(_dir
        "AppData"
        "AppData/Roaming/Microsoft/Internet Explorer/Quick Launch"
        "AppData/Roaming/Microsoft/Windows/Network Shortcuts"
        "AppData/Roaming/Microsoft/Windows/Printer Shortcuts"
        "AppData/Local/Microsoft/Windows/INetCookies"
        "AppData/Local/Microsoft/Windows/INetCache"
        "AppData/Local/Microsoft/Windows/History"
        "AppData/Roaming/Microsoft/Windows/Start Menu/Programs"
        "AppData/Roaming/Microsoft/Windows/Start Menu/Programs/Startup"
        "AppData/Roaming/Microsoft/Windows/SendTo"
        "AppData/Roaming/Microsoft/Windows/Recent"
        "Desktop" "Favorites" "Music" "Pictures" "Videos" "Templates")
        file(APPEND ${_image_filelist} "${_rootdir}/${_username}/${_dir}=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    endforeach()
endfunction()

## Boot CD: setup and the live system under reactos/
if(CMAKE_CONFIGURATION_TYPES)
    set(BOOTCD_FILE_LIST_PATH ${CMAKE_CURRENT_BINARY_DIR}/bootcd.$<CONFIG>.lst)
else()
    set(BOOTCD_FILE_LIST_PATH ${CMAKE_CURRENT_BINARY_DIR}/bootcd.lst)
endif()
set_property(GLOBAL PROPERTY BOOTCD_FILE_LIST_PATH ${BOOTCD_FILE_LIST_PATH})

add_custom_target(bootcd
    COMMAND native-mkisofs -quiet -o ${REACTOS_BINARY_DIR}/bootcd.iso
        ${ISO_COMMON_OPTIONS} ${ISO_BOOT_OPTIONS} ${ISO_BOOT_FILES_OPTIONS} ${ISO_LAYOUT_OPTIONS}
        -path-list ${BOOTCD_FILE_LIST_PATH}
    DEPENDS native-mkisofs efisys
    VERBATIM)

set(_live_dirs "${CMAKE_CURRENT_BINARY_DIR}/live_dirs.tmp")
file(WRITE ${_live_dirs} "reactos/TEMP=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
file(APPEND ${_live_dirs} "ProgramData/Microsoft/Windows/Start Menu/Programs/Startup=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
add_allusers_profile_dirs(${_live_dirs} "Users")
add_user_profile_dirs(${_live_dirs} "Users" "Default")
file(STRINGS ${_live_dirs} _live_dir_list)
file(REMOVE ${_live_dirs})
set_property(GLOBAL APPEND PROPERTY LIVECD_FILE_LIST ${_live_dir_list})
unset(_live_dirs)
unset(_live_dir_list)

# The El Torito image, and the boot manager again for media copied file by
# file to a FAT32 USB stick
add_cd_file(TARGET efisys FILE ${NTL_EFISYS} DESTINATION loader NO_CAB FOR bootcd)
add_cd_file(TARGET bootmgfw DESTINATION efi/boot NO_CAB NAME_ON_CD bootx64.efi FOR bootcd)
