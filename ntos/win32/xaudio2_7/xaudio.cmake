
# Shared rules for the xaudio2_*, x3daudio1_* and xapofx1_* modules.
# Like Wine (PARENTSRC = ../xaudio2_7), they are all built from the sources in
# this directory, with XAUDIO2_VER / X3DAUDIO1_VER / XAPOFX1_VER picking the
# interface revision. See xaudio2_7/CMakeLists.txt for the version table.

set(XAUDIO_SRC ${CMAKE_CURRENT_LIST_DIR})

# add_xaudio_module(<name> <xaudio|x3daudio|xapofx> <xaudio2 ver> [<x3daudio/xapofx ver>])
macro(add_xaudio_module _name _kind _xaver)
    remove_definitions(-D_WIN32_WINNT=0x502)
    add_definitions(-D_WIN32_WINNT=0x600 -DXAUDIO2_VER=${_xaver})
    if(${_kind} STREQUAL "x3daudio")
        add_definitions(-DX3DAUDIO1_VER=${ARGV3})
    elseif(${_kind} STREQUAL "xapofx")
        add_definitions(-DXAPOFX1_VER=${ARGV3})
    endif()

    include_directories(${XAUDIO_SRC} ${CMAKE_CURRENT_BINARY_DIR})
    # the IDL helpers want paths relative to the current source dir
    file(RELATIVE_PATH _rel ${CMAKE_CURRENT_SOURCE_DIR} ${XAUDIO_SRC})
    if(_rel STREQUAL "")
        set(_idldir "")
    else()
        set(_idldir "${_rel}/")
    endif()
    spec2def(${_name}.dll ${_name}.spec ADD_IMPORTLIB)

    set(_src ${CMAKE_CURRENT_BINARY_DIR}/${_name}.def)
    set(_imports msvcrt kernel32 ntdll)
    if(${_kind} STREQUAL "xaudio")
        add_idl_headers(${_name}_idlheader ${_idldir}xaudio_classes.idl)
        list(APPEND _src
            ${XAUDIO_SRC}/x3daudio.c
            ${XAUDIO_SRC}/xapo.c
            ${XAUDIO_SRC}/xapofx.c
            ${XAUDIO_SRC}/xaudio_allocator.c
            ${XAUDIO_SRC}/xaudio_dll.c)
        set(_imports advapi32 ole32 user32 ${_imports})
    elseif(${_kind} STREQUAL "xapofx")
        add_idl_headers(${_name}_idlheader ${_idldir}xaudio_classes.idl)
        list(APPEND _src
            ${XAUDIO_SRC}/xapo.c
            ${XAUDIO_SRC}/xapofx.c
            ${XAUDIO_SRC}/xaudio_allocator.c)
        set(_imports ole32 ${_imports})
    else()
        list(APPEND _src ${XAUDIO_SRC}/x3daudio.c)
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/version.rc)
        list(APPEND _src version.rc)
    endif()

    add_library(${_name} MODULE ${_src})
    set_module_type(${_name} win32dll)
    target_link_libraries(${_name} faudio wine uuid)
    add_importlibs(${_name} ${_imports})
    if(TARGET ${_name}_idlheader)
        add_dependencies(${_name} ${_name}_idlheader)
    endif()
    # 2.0 - 2.7 are COM servers; their classes are registered from the IDL
    if(${_kind} STREQUAL "xaudio" AND ${_xaver} LESS 8)
        add_idl_reg_scripts(${_name} registry ${_idldir}xaudio_register.idl)
        target_link_libraries(${_name} wine_dll_register wine_dll_canunload)
    endif()
    if(NOT MSVC)
        target_compile_options(${_name} PRIVATE -Wno-unused-function)
    endif()
    add_cd_file(TARGET ${_name} DESTINATION reactos/system32 FOR all)
    set_wine_module(${_name})
endmacro()
