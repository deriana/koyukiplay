cmake_minimum_required(VERSION 3.25)

project(koyukiplay
    VERSION 0.1.0
    DESCRIPTION "KoyukiPlay native C++20 media playback and SIMD audio DSP engine"
    LANGUAGES C CXX
)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(KOYUKI_BUILD_APP "Build standalone SDL3 koyukiplay executable" ON)
option(KOYUKI_BUILD_TESTS "Build KoyukiPlay unit and integration tests" ON)
option(KOYUKI_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)
option(KOYUKI_ENABLE_ASAN "Enable AddressSanitizer" OFF)
option(KOYUKI_ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer (Clang/GCC)" OFF)
option(KOYUKI_ENABLE_TSAN "Enable ThreadSanitizer (Clang/GCC)" OFF)

if(KOYUKI_ENABLE_ASAN AND KOYUKI_ENABLE_TSAN)
    message(FATAL_ERROR "KOYUKI_ENABLE_ASAN and KOYUKI_ENABLE_TSAN cannot be enabled simultaneously.")
endif()

add_library(koyuki_warnings INTERFACE)
if(MSVC)
    target_compile_options(koyuki_warnings INTERFACE
        $<$<COMPILE_LANGUAGE:CXX>:/W4>
        $<$<COMPILE_LANGUAGE:CXX>:/permissive->
        $<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus>
        $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<BOOL:${KOYUKI_WARNINGS_AS_ERRORS}>>:/WX>
    )
else()
    target_compile_options(koyuki_warnings INTERFACE
        $<$<COMPILE_LANGUAGE:CXX>:-Wall>
        $<$<COMPILE_LANGUAGE:CXX>:-Wextra>
        $<$<COMPILE_LANGUAGE:CXX>:-Wpedantic>
        $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<BOOL:${KOYUKI_WARNINGS_AS_ERRORS}>>:-Werror>
    )
endif()

# Apply sanitizer flags globally to C++ targets so fetched C++ dependencies (Catch2)
# share the same STL annotation ABI (MSVC /fsanitize=address) and instrumentation.
if(MSVC)
    if(KOYUKI_ENABLE_ASAN)
        add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/fsanitize=address>)
    endif()
    if(KOYUKI_ENABLE_UBSAN OR KOYUKI_ENABLE_TSAN)
        message(WARNING "UBSan/TSan presets require Clang or GCC; ignoring on MSVC.")
    endif()
else()
    set(_koyuki_san_flags "")
    if(KOYUKI_ENABLE_ASAN)
        list(APPEND _koyuki_san_flags address)
    endif()
    if(KOYUKI_ENABLE_UBSAN)
        list(APPEND _koyuki_san_flags undefined)
    endif()
    if(KOYUKI_ENABLE_TSAN)
        list(APPEND _koyuki_san_flags thread)
    endif()
    if(_koyuki_san_flags)
        string(JOIN "," _koyuki_san_csv ${_koyuki_san_flags})
        add_compile_options("-fsanitize=${_koyuki_san_csv}" -fno-omit-frame-pointer)
        add_link_options("-fsanitize=${_koyuki_san_csv}")
    endif()
endif()

# ---------------------------------------------------------------------------
# Phase 0: Core primitives (strictly free of FFmpeg, SDL3, and Vulkan — PRD §10.2)
# ---------------------------------------------------------------------------
add_library(koyuki_core STATIC
    src/core/result.hpp
    src/core/logger.hpp
    src/core/logger.cpp
    src/core/spsc_ring_buffer.hpp
    src/core/media_clock.hpp
    src/core/media_clock.cpp
    src/core/frame_pool.hpp
)
add_library(koyuki::core ALIAS koyuki_core)

target_include_directories(koyuki_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
)
target_link_libraries(koyuki_core PRIVATE koyuki_warnings)

# ---------------------------------------------------------------------------
# Phase 1: Sync, Audio HAL (miniaudio bootstrap), FFmpeg Demux/Decode, Engine
# ---------------------------------------------------------------------------
add_library(koyuki_sync STATIC
    src/sync/av_synchronizer.hpp
    src/sync/av_synchronizer.cpp
)
add_library(koyuki::sync ALIAS koyuki_sync)
target_link_libraries(koyuki_sync
    PUBLIC koyuki::core
    PRIVATE koyuki_warnings
)

include(FetchContent)

# miniaudio (single-header Phase 1 bootstrap audio backend)
FetchContent_Declare(
    miniaudio
    GIT_REPOSITORY https://github.com/mackron/miniaudio.git
    GIT_TAG 0.11.21
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(miniaudio)

add_library(koyuki_audio STATIC
    src/audio/audio_sink.hpp
    src/audio/miniaudio_sink.hpp
    src/audio/miniaudio_sink.cpp
    src/audio/null_audio_sink.hpp
)
add_library(koyuki::audio ALIAS koyuki_audio)
target_include_directories(koyuki_audio
    SYSTEM PRIVATE "${miniaudio_SOURCE_DIR}"
)
target_link_libraries(koyuki_audio
    PUBLIC koyuki::core
    PRIVATE koyuki_warnings
)
if(UNIX AND NOT APPLE)
    target_link_libraries(koyuki_audio PRIVATE pthread dl m)
endif()

find_package(FFmpeg REQUIRED)

add_library(koyuki_engine STATIC
    src/demux/ffmpeg_raii.hpp
    src/demux/packet_queue.hpp
    src/demux/media_source.hpp
    src/demux/media_source.cpp
    src/decode/video_frame.hpp
    src/decode/video_decoder.hpp
    src/decode/video_decoder.cpp
    src/decode/audio_decoder.hpp
    src/decode/audio_decoder.cpp
    src/app/playback_engine.hpp
    src/app/playback_engine.cpp
)
add_library(koyuki::engine ALIAS koyuki_engine)
target_link_libraries(koyuki_engine
    PUBLIC
        koyuki::core
        koyuki::sync
        koyuki::audio
        FFmpeg::FFmpeg
    PRIVATE
        koyuki_warnings
)

function(koyuki_copy_ffmpeg_dlls target_name)
    if(WIN32 AND FFMPEG_BIN_DIR AND EXISTS "${FFMPEG_BIN_DIR}")
        file(GLOB _ffmpeg_dlls "${FFMPEG_BIN_DIR}/*.dll")
        if(_ffmpeg_dlls)
            add_custom_command(TARGET ${target_name} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${_ffmpeg_dlls}
                    $<TARGET_FILE_DIR:${target_name}>
                COMMENT "Copying FFmpeg runtime DLLs for ${target_name}"
            )
        endif()
    endif()
endfunction()

if(KOYUKI_BUILD_APP)
    find_package(SDL3 QUIET)
    if(NOT SDL3_FOUND)
        set(SDL_SHARED OFF CACHE BOOL "" FORCE)
        set(SDL_STATIC ON CACHE BOOL "" FORCE)
        set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
        set(SDL_TESTS OFF CACHE BOOL "" FORCE)
        set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(
            SDL3
            GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
            GIT_TAG release-3.2.10
            GIT_SHALLOW TRUE
        )
        FetchContent_MakeAvailable(SDL3)
    endif()

    add_executable(koyukiplay src/app/main.cpp)
    target_link_libraries(koyukiplay
        PRIVATE
            koyuki::engine
            koyuki_warnings
            $<IF:$<TARGET_EXISTS:SDL3::SDL3-static>,SDL3::SDL3-static,SDL3::SDL3>
    )
    koyuki_copy_ffmpeg_dlls(koyukiplay)
endif()

if(KOYUKI_BUILD_TESTS)
    include(CTest)
    enable_testing()
    add_subdirectory(tests)
endif()
