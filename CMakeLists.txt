cmake_minimum_required(VERSION 3.25)

project(koyukiplay
    VERSION 0.1.0
    DESCRIPTION "KoyukiPlay native C++20 media playback and SIMD audio DSP engine"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(KOYUKI_BUILD_TESTS "Build KoyukiPlay unit and stress tests" ON)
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
        /W4
        /permissive-
        /Zc:__cplusplus
        $<$<BOOL:${KOYUKI_WARNINGS_AS_ERRORS}>:/WX>
    )
else()
    target_compile_options(koyuki_warnings INTERFACE
        -Wall
        -Wextra
        -Wpedantic
        $<$<BOOL:${KOYUKI_WARNINGS_AS_ERRORS}>:-Werror>
    )
endif()

add_library(koyuki_sanitizers INTERFACE)
if(MSVC)
    if(KOYUKI_ENABLE_ASAN)
        target_compile_options(koyuki_sanitizers INTERFACE /fsanitize=address)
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
        target_compile_options(koyuki_sanitizers INTERFACE
            "-fsanitize=${_koyuki_san_csv}"
            -fno-omit-frame-pointer
        )
        target_link_options(koyuki_sanitizers INTERFACE
            "-fsanitize=${_koyuki_san_csv}"
        )
    endif()
endif()

# Core module: strictly free of FFmpeg, SDL3, and Vulkan dependencies (PRD §10.2).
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

target_link_libraries(koyuki_core
    PRIVATE
        koyuki_warnings
        koyuki_sanitizers
)

if(KOYUKI_BUILD_TESTS)
    include(CTest)
    enable_testing()
    add_subdirectory(tests)
endif()
