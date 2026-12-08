
# Prebuilt Mesa lavapipe (software Vulkan), see README.md
if(NOT ARCH STREQUAL "amd64" OR DLL_EXPORT_VERSION LESS 0x601)
    return()
endif()

foreach(_file vulkan_lvp.dll lvp_icd.x86_64.json libz-1.dll libzstd.dll)
    add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/amd64/${_file} DESTINATION reactos/system32 FOR all)
endforeach()
