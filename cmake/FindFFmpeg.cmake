# Finds FFmpeg C libraries (avformat, avcodec, avutil, swresample, swscale)
# across Windows (FFMPEG_ROOT / LocalAppData / vcpkg) and Linux (pkg-config / system paths).

set(_ffmpeg_hints "")
if(DEFINED FFMPEG_ROOT AND NOT FFMPEG_ROOT STREQUAL "")
    list(APPEND _ffmpeg_hints "${FFMPEG_ROOT}")
endif()
if(DEFINED ENV{FFMPEG_ROOT} AND NOT "$ENV{FFMPEG_ROOT}" STREQUAL "")
    list(APPEND _ffmpeg_hints "$ENV{FFMPEG_ROOT}")
endif()
if(WIN32 AND DEFINED ENV{LOCALAPPDATA})
    list(APPEND _ffmpeg_hints "$ENV{LOCALAPPDATA}/Programs/ffmpeg")
endif()

find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
    pkg_check_modules(_PC_FFMPEG QUIET
        libavformat
        libavcodec
        libavutil
        libswresample
        libswscale
    )
endif()

find_path(FFMPEG_INCLUDE_DIR
    NAMES libavformat/avformat.h
    HINTS ${_ffmpeg_hints} ${_PC_FFMPEG_INCLUDE_DIRS}
    PATH_SUFFIXES include
)

set(_ffmpeg_components avformat avcodec avutil swresample swscale)
set(_ffmpeg_libs "")
set(_ffmpeg_missing "")

foreach(_comp IN LISTS _ffmpeg_components)
    string(TOUPPER "${_comp}" _comp_upper)
    find_library(FFMPEG_${_comp_upper}_LIBRARY
        NAMES ${_comp} lib${_comp}
        HINTS ${_ffmpeg_hints} ${_PC_FFMPEG_LIBRARY_DIRS}
        PATH_SUFFIXES lib lib64
    )
    if(FFMPEG_${_comp_upper}_LIBRARY)
        list(APPEND _ffmpeg_libs "${FFMPEG_${_comp_upper}_LIBRARY}")
    else()
        list(APPEND _ffmpeg_missing "${_comp}")
    endif()
endforeach()

set(FFMPEG_BIN_DIR "")
if(WIN32 AND FFMPEG_INCLUDE_DIR)
    get_filename_component(_ffmpeg_prefix "${FFMPEG_INCLUDE_DIR}" DIRECTORY)
    if(EXISTS "${_ffmpeg_prefix}/bin")
        set(FFMPEG_BIN_DIR "${_ffmpeg_prefix}/bin")
    endif()
endif()

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(FFmpeg
    REQUIRED_VARS FFMPEG_INCLUDE_DIR
        FFMPEG_AVFORMAT_LIBRARY
        FFMPEG_AVCODEC_LIBRARY
        FFMPEG_AVUTIL_LIBRARY
        FFMPEG_SWRESAMPLE_LIBRARY
        FFMPEG_SWSCALE_LIBRARY
)

if(FFmpeg_FOUND AND NOT TARGET FFmpeg::FFmpeg)
    add_library(FFmpeg::FFmpeg INTERFACE IMPORTED)
    set_target_properties(FFmpeg::FFmpeg PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${FFMPEG_INCLUDE_DIR}"
        INTERFACE_LINK_LIBRARIES "${_ffmpeg_libs}"
    )
endif()
