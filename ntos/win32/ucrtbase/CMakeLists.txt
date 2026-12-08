
spec2def(ucrtbase.dll ucrtbase.spec NO_DBG ADD_IMPORTLIB)

# Hack to replace the old CRT include directory with the UCRT include directory
get_property(INCLUDE_DIRS DIRECTORY . PROPERTY INCLUDE_DIRECTORIES)
list(REMOVE_ITEM INCLUDE_DIRS "${REACTOS_SOURCE_DIR}/sdk/include/crt")
set_property(DIRECTORY . PROPERTY INCLUDE_DIRECTORIES ${INCLUDE_DIRS})
include_directories(${REACTOS_SOURCE_DIR}/sdk/include/ucrt)

add_compile_definitions(
    _UCRT
    _CORECRT_BUILD
    CRTDLL
)

# C99 math from musl (via Wine libs/musl)
list(APPEND UCRTBASE_MUSL_SOURCE
    musl/__cos.c
    musl/__cosdf.c
    musl/__sin.c
    musl/__sindf.c
    musl/acosh.c
    musl/acoshf.c
    musl/asinh.c
    musl/asinhf.c
    musl/atanh.c
    musl/atanhf.c
    musl/cbrt.c
    musl/cbrtf.c
    musl/copysign.c
    musl/copysignf.c
    musl/erf.c
    musl/erff.c
    musl/expm1.c
    musl/expm1f.c
    musl/fdim.c
    musl/fdimf.c
    musl/fmax.c
    musl/fmaxf.c
    musl/fmin.c
    musl/fminf.c
    musl/ilogb.c
    musl/ilogbf.c
    musl/lgamma.c
    musl/lgamma_r.c
    musl/lgammaf.c
    musl/lgammaf_r.c
    musl/log1p.c
    musl/log1pf.c
    musl/logb.c
    musl/logbf.c
    musl/modff.c
    musl/nan.c
    musl/nanf.c
    musl/remainder.c
    musl/remainderf.c
    musl/remquo.c
    musl/remquof.c
    musl/rint.c
    musl/rintf.c
    musl/signgam.c
    musl/tgamma.c
    musl/tgammaf.c)

add_library(ucrtbase_musl STATIC ${UCRTBASE_MUSL_SOURCE})
target_include_directories(ucrtbase_musl PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/musl)
add_dependencies(ucrtbase_musl psdk)
if(NOT MSVC)
    target_compile_options(ucrtbase_musl PRIVATE -Wno-unused-variable -Wno-unused-but-set-variable -fno-builtin)
endif()

add_library(ucrtbase SHARED
    math_c99.c
    printf.c
    stubs.c
    ucrtbase_stubs.c
    ucrtbase.def
)

if(NOT MSVC)
    target_compile_options(ucrtbase PRIVATE -Wno-builtin-declaration-mismatch)
endif()

if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    # Silence warnings in ucrtbase_stubs.c
    target_compile_options(ucrtbase PRIVATE -Wno-incompatible-library-redeclaration)
endif()

set_entrypoint(ucrtbase __acrt_DllMain 12)

target_link_libraries(ucrtbase
    ucrtbase_musl
    ucrt
    msvcrt_shared
    crtmath
    vcruntime
    vcstartup
    chkstk
    wine
)

# Implicitly link to vcstartup
target_link_libraries(libucrtbase INTERFACE vcstartup)

if(MSVC)
    target_link_libraries(ucrtbase runtmchk)
else()
    # For __cxa_guard_acquire / __cxa_guard_release
    target_link_libraries(ucrtbase libsupc++)
endif()

add_importlibs(ucrtbase kernel32 ntdll)

add_cd_file(TARGET ucrtbase DESTINATION reactos/system32 FOR all)
