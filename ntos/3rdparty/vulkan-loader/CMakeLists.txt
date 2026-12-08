
# Khronos Vulkan loader (vulkan-1.dll), vulkan-sdk-1.4.363.0, see README.md
# It needs Win7 APIs (InitOnce, SRW), so only the NT 6.1+ build gets it.
if(NOT ARCH STREQUAL "amd64" OR DLL_EXPORT_VERSION LESS 0x601)
    return()
endif()

remove_definitions(-D_WIN32_WINNT=0x502 -DWINVER=0x502)
add_definitions(
    -D_WIN32_WINNT=0x601
    -DWINVER=0x601
    -DUNKNOWN_FUNCTIONS_SUPPORTED
    -DVK_ENABLE_BETA_EXTENSIONS
    -DVK_USE_PLATFORM_WIN32_KHR)

include_directories(BEFORE
    compat
    loader
    loader/generated
    amd64
    include)

list(APPEND SOURCE
    loader/allocation.c
    loader/cJSON.c
    loader/debug_utils.c
    loader/dev_ext_trampoline.c
    loader/dirent_on_windows.c
    loader/extension_manual.c
    loader/gpa_helper.c
    loader/loader.c
    loader/loader_environment.c
    loader/loader_json.c
    loader/loader_windows.c
    loader/log.c
    loader/phys_dev_ext.c
    loader/settings.c
    loader/terminator.c
    loader/trampoline.c
    loader/unknown_function_handling.c
    loader/wsi.c)

# It pulls ntstatus.h ahead of windows.h
set_source_files_properties(loader/loader_windows.c PROPERTIES COMPILE_DEFINITIONS WIN32_NO_STATUS)

add_library(vulkan-1 MODULE
    ${SOURCE}
    loader/unknown_ext_chain_gas_x86.S
    loader/loader.rc
    loader/vulkan-1.def)

if(NOT MSVC)
    target_compile_options(vulkan-1 PRIVATE
        $<$<COMPILE_LANGUAGE:C>:-std=gnu99 -fvisibility=hidden -fno-strict-aliasing -Wno-missing-field-initializers -Wno-unused-parameter -Wno-sign-compare>)
endif()

set_module_type(vulkan-1 win32dll)
target_link_libraries(vulkan-1 dxguid uuid)
add_importlibs(vulkan-1 advapi32 cfgmgr32 msvcrt kernel32 ntdll)
add_cd_file(TARGET vulkan-1 DESTINATION reactos/system32 FOR all)
