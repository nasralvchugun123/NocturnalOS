
# FAudio, as bundled with Wine 11.0 (libs/faudio). See LICENSE (zlib).

list(APPEND SOURCE
    src/F3DAudio.c
    src/FACT.c
    src/FACT3D.c
    src/FACT_internal.c
    src/FAPOBase.c
    src/FAPOFX.c
    src/FAPOFX_echo.c
    src/FAPOFX_eq.c
    src/FAPOFX_masteringlimiter.c
    src/FAPOFX_reverb.c
    src/FAudio.c
    src/FAudioFX_reverb.c
    src/FAudioFX_volumemeter.c
    src/FAudio_internal.c
    src/FAudio_internal_simd.c
    src/FAudio_operationset.c
    src/FAudio_platform_win32.c)

add_library(faudio STATIC ${SOURCE})
target_compile_definitions(faudio PRIVATE FAUDIO_WIN32_PLATFORM NDEBUG)
target_include_directories(faudio PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
add_dependencies(faudio psdk)

if(NOT MSVC)
    target_compile_options(faudio PRIVATE -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable)
endif()
