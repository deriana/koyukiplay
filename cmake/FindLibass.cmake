# Finds libass across Windows (LIBASS_ROOT / build/_cache/libass / vcpkg) and Linux (pkg-config).

set(_libass_hints "")
if(DEFINED LIBASS_ROOT AND NOT LIBASS_ROOT STREQUAL "")
    list(APPEND _libass_hints "${LIBASS_ROOT}")
endif()
if(DEFINED ENV{LIBASS_ROOT} AND NOT "$ENV{LIBASS_ROOT}" STREQUAL "")
    list(APPEND _libass_hints "$ENV{LIBASS_ROOT}")
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/build/_cache/libass")
    list(APPEND _libass_hints "${CMAKE_SOURCE_DIR}/build/_cache/libass")
endif()

find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
    pkg_check_modules(_PC_LIBASS QUIET libass)
endif()

find_path(LIBASS_INCLUDE_DIR
    NAMES ass/ass.h
    HINTS ${_libass_hints} ${_PC_LIBASS_INCLUDE_DIRS}
    PATH_SUFFIXES include
)

find_library(LIBASS_LIBRARY
    NAMES ass libass
    HINTS ${_libass_hints} ${_PC_LIBASS_LIBRARY_DIRS}
    PATH_SUFFIXES lib/x64 lib lib64
)

set(LIBASS_DLL "")
if(WIN32 AND LIBASS_INCLUDE_DIR)
    get_filename_component(_libass_prefix "${LIBASS_INCLUDE_DIR}" DIRECTORY)
    if(EXISTS "${_libass_prefix}/bin/x64/ass.dll")
        set(LIBASS_DLL "${_libass_prefix}/bin/x64/ass.dll")
    elseif(EXISTS "${_libass_prefix}/bin/ass.dll")
        set(LIBASS_DLL "${_libass_prefix}/bin/ass.dll")
    endif()
endif()

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(Libass
    REQUIRED_VARS LIBASS_INCLUDE_DIR LIBASS_LIBRARY
)

if(Libass_FOUND AND NOT TARGET Libass::Libass)
    add_library(Libass::Libass INTERFACE IMPORTED)
    set_target_properties(Libass::Libass PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${LIBASS_INCLUDE_DIR}"
        INTERFACE_LINK_LIBRARIES "${LIBASS_LIBRARY}"
    )
endif()
