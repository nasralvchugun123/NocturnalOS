
# Direct3D runtimes (wine) on top of wined3d
if(MSVC)
    add_compile_options(/wd4090 /wd4146)
endif()

set(VKD3D_INCLUDE_DIRS
    ${REACTOS_SOURCE_DIR}/sdk/lib/vkd3d/include
    ${REACTOS_SOURCE_DIR}/sdk/lib/vkd3d/include/private)

add_subdirectory(wined3d)
add_subdirectory(d3d8)
add_subdirectory(d3d9)
add_subdirectory(d3dcompiler_33)
add_subdirectory(d3dcompiler_34)
add_subdirectory(d3dcompiler_35)
add_subdirectory(d3dcompiler_36)
add_subdirectory(d3dcompiler_37)
add_subdirectory(d3dcompiler_38)
add_subdirectory(d3dcompiler_39)
add_subdirectory(d3dcompiler_40)
add_subdirectory(d3dcompiler_41)
add_subdirectory(d3dcompiler_42)
add_subdirectory(d3dcompiler_43)
add_subdirectory(d3dcompiler_46)
add_subdirectory(d3dcompiler_47)
add_subdirectory(d3dx)

if(DLL_EXPORT_VERSION GREATER_EQUAL 0x600)
    add_subdirectory(d3d10)
    add_subdirectory(d3d10_1)
    add_subdirectory(d3d10core)
    add_subdirectory(d3d11)
    add_subdirectory(dxgi)
endif()

if(DLL_EXPORT_VERSION GREATER_EQUAL 0xA00)
    add_subdirectory(d3d12)
    add_subdirectory(d3d12core)
    add_subdirectory(dxcore)
endif()
