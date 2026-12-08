
if (MSVC)
    # Disable warning C4090: 'function': different 'const' qualifiers
    # Disable warning C4146: unary minus operator applied to unsigned type, result still unsigned
    add_compile_options(/wd4090 /wd4146)
endif()

set(VKD3D_INCLUDE_DIRS
    ${REACTOS_SOURCE_DIR}/sdk/lib/vkd3d/include
    ${REACTOS_SOURCE_DIR}/sdk/lib/vkd3d/include/private)

add_subdirectory(amstream)
add_subdirectory(d3drm)
add_subdirectory(ddraw)
add_subdirectory(ddrawex)
add_subdirectory(devenum)
add_subdirectory(dinput)
add_subdirectory(dinput8)
add_subdirectory(dmband)
add_subdirectory(dmcompos)
add_subdirectory(dmime)
add_subdirectory(dmloader)
add_subdirectory(dmscript)
add_subdirectory(dmstyle)
#add_subdirectory(dmsynth) # Requires fluidsynth, which we don't have yet
add_subdirectory(dmusic)
#add_subdirectory(dplay)
add_subdirectory(dplayx)
add_subdirectory(dpnaddr)
add_subdirectory(dpnet)
#add_subdirectory(dpnhpast)
add_subdirectory(dpnhupnp)
add_subdirectory(dpnlobby)
add_subdirectory(dpvoice)
add_subdirectory(dpwsockx)
add_subdirectory(dsound)
add_subdirectory(dxdiagn)
add_subdirectory(msdmo)
add_subdirectory(qcap)
add_subdirectory(qedit)
add_subdirectory(quartz)

if(DLL_EXPORT_VERSION GREATER_EQUAL 0x600)
    add_subdirectory(d2d1)
    add_subdirectory(dwrite)
    add_subdirectory(dxva2)
endif()

