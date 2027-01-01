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
# The shared library is linked from the static ones.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(KOYUKI_BUILD_APP "Build standalone SDL3 + Vulkan 1.3 koyukiplay executable" ON)
option(KOYUKI_BUILD_SHARED "Build koyukiplay shared library (koyukiplay.dll / libkoyukiplay.so)" ON)
option(KOYUKI_BUILD_TESTS "Build KoyukiPlay unit and integration tests" ON)
option(KOYUKI_BUILD_BENCHMARKS "Build KoyukiPlay SIMD benchmarks" ON)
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
        $<$<COMPILE_LANGUAGE:CXX>:/utf-8>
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

# Apply sanitizer flags globally to C++ targets so fetched C++ dependencies (Catch2, ImGui)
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

include(FetchContent)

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
    src/sync/frame_pacer.hpp
    src/sync/frame_pacer.cpp
    src/sync/wall_clock.hpp
)
add_library(koyuki::sync ALIAS koyuki_sync)
target_link_libraries(koyuki_sync
    PUBLIC koyuki::core
    PRIVATE koyuki_warnings
)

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
    src/audio/wasapi_sink.hpp
    src/audio/wasapi_sink.cpp
    src/audio/null_audio_sink.hpp
    src/audio/silent_audio_sink.hpp
)
add_library(koyuki::audio ALIAS koyuki_audio)
target_include_directories(koyuki_audio
    SYSTEM PRIVATE "${miniaudio_SOURCE_DIR}"
)
target_link_libraries(koyuki_audio
    PUBLIC koyuki::core
    PRIVATE koyuki_warnings
)
if(WIN32)
    target_link_libraries(koyuki_audio PRIVATE ole32 avrt)
elseif(UNIX AND NOT APPLE)
    target_link_libraries(koyuki_audio PRIVATE pthread dl m)
endif()

# ---------------------------------------------------------------------------
# Phase 4: Custom SIMD Audio DSP (strictly free of FFmpeg, SDL3, Vulkan — PRD §10.2)
# ---------------------------------------------------------------------------
add_library(koyuki_dsp STATIC
    src/dsp/dsp_node.hpp
    src/dsp/simd/simd_kernels.hpp
    src/dsp/simd/simd_scalar.cpp
    src/dsp/simd/simd_avx2.cpp
    src/dsp/dsp_nodes.hpp
    src/dsp/dsp_nodes.cpp
    src/dsp/dsp_chain.hpp
    src/dsp/dsp_chain.cpp
)
add_library(koyuki::dsp ALIAS koyuki_dsp)
target_link_libraries(koyuki_dsp
    PUBLIC koyuki::core
    PRIVATE koyuki_warnings
)
if(MSVC)
    set_source_files_properties(src/dsp/simd/simd_avx2.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|i[3-6]86)$")
    set_source_files_properties(src/dsp/simd/simd_avx2.cpp PROPERTIES COMPILE_OPTIONS "-mavx2;-mfma")
endif()

find_package(FFmpeg REQUIRED)
find_package(Libass REQUIRED)

add_library(koyuki_subtitles STATIC
    src/subtitles/ass_renderer.hpp
    src/subtitles/ass_renderer.cpp
    src/subtitles/text_subtitle.hpp
    src/subtitles/text_subtitle.cpp
)
add_library(koyuki::subtitles ALIAS koyuki_subtitles)
target_link_libraries(koyuki_subtitles
    PUBLIC
        koyuki::core
    PRIVATE
        Libass::Libass
        koyuki_warnings
)

add_library(koyuki_engine STATIC
    src/demux/ffmpeg_raii.hpp
    src/demux/packet_queue.hpp
    src/demux/media_source.hpp
    src/demux/media_source.cpp
    src/demux/subtitle_file.hpp
    src/demux/subtitle_file.cpp
    src/decode/video_frame.hpp
    src/decode/hw_context.hpp
    src/decode/hw_context.cpp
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
        koyuki::dsp
        koyuki::subtitles
        FFmpeg::FFmpeg
    PRIVATE
        koyuki_warnings
)
if(WIN32)
    target_link_libraries(koyuki_engine PRIVATE d3d11 dxgi)
else()
    target_link_libraries(koyuki_engine PRIVATE ${CMAKE_DL_LIBS})
endif()

function(koyuki_copy_runtime_dlls target_name)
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
    if(WIN32 AND LIBASS_DLL AND EXISTS "${LIBASS_DLL}")
        add_custom_command(TARGET ${target_name} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${LIBASS_DLL}"
                $<TARGET_FILE_DIR:${target_name}>
            COMMENT "Copying libass runtime DLL for ${target_name}"
        )
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Phase 2: SDL3, Vulkan 1.3 (Vulkan-Headers + volk), SPIR-V Shaders, Dear ImGui
# ---------------------------------------------------------------------------
# Before 3.4.18, SDL divides by zero on Wayland when the scale of a display changes from below 1,
# such as 0.67, to 1.
find_package(SDL3 3.4.18 QUIET)
if(NOT SDL3_FOUND)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        SDL3
        GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
        GIT_TAG release-3.4.22
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(SDL3)
endif()

set(_koyuki_sdl3_target $<IF:$<TARGET_EXISTS:SDL3::SDL3-static>,SDL3::SDL3-static,SDL3::SDL3>)

FetchContent_Declare(
    vulkan_headers
    GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
    GIT_TAG vulkan-sdk-1.3.296.0
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(vulkan_headers)

set(VOLK_PULL_IN_VULKAN OFF CACHE BOOL "" FORCE)
set(VOLK_HEADERS_ONLY ON CACHE BOOL "" FORCE)
FetchContent_Declare(
    volk
    GIT_REPOSITORY https://github.com/zeux/volk.git
    GIT_TAG vulkan-sdk-1.3.296.0
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(volk)

FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.92.9b
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(imgui)

add_library(koyuki_imgui STATIC
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp"
)
target_include_directories(koyuki_imgui
    SYSTEM PUBLIC
        "${imgui_SOURCE_DIR}"
        "${imgui_SOURCE_DIR}/backends"
        "${vulkan_headers_SOURCE_DIR}/include"
        "${volk_SOURCE_DIR}"
)
target_compile_definitions(koyuki_imgui PUBLIC IMGUI_IMPL_VULKAN_USE_VOLK)
target_link_libraries(koyuki_imgui PUBLIC ${_koyuki_sdl3_target})

include(CompileShaders)
set(_koyuki_shader_headers "")
koyuki_compile_shader(_koyuki_shader_headers "${CMAKE_CURRENT_SOURCE_DIR}/shaders/yuv_to_rgb.comp" yuv_to_rgb_comp_spv)
koyuki_compile_shader(_koyuki_shader_headers "${CMAKE_CURRENT_SOURCE_DIR}/shaders/anime_upscale.comp" anime_upscale_comp_spv)
koyuki_compile_shader(_koyuki_shader_headers "${CMAKE_CURRENT_SOURCE_DIR}/shaders/present.vert" present_vert_spv)
koyuki_compile_shader(_koyuki_shader_headers "${CMAKE_CURRENT_SOURCE_DIR}/shaders/present.frag" present_frag_spv)
koyuki_compile_shader(_koyuki_shader_headers "${CMAKE_CURRENT_SOURCE_DIR}/shaders/subtitle_blend.frag" subtitle_blend_frag_spv)

add_library(koyuki_shaders INTERFACE ${_koyuki_shader_headers})
target_include_directories(koyuki_shaders
    INTERFACE "${CMAKE_BINARY_DIR}/generated/shaders"
)

add_library(koyuki_gpu STATIC
    src/gpu/vulkan_renderer.hpp
    src/gpu/vulkan_renderer.cpp
    ${_koyuki_shader_headers}
)
add_library(koyuki::gpu ALIAS koyuki_gpu)
target_include_directories(koyuki_gpu
    SYSTEM PRIVATE
        "${vulkan_headers_SOURCE_DIR}/include"
        "${volk_SOURCE_DIR}"
)
target_compile_definitions(koyuki_gpu PRIVATE KOYUKI_ENABLE_IMGUI=1)
target_link_libraries(koyuki_gpu
    PUBLIC
        koyuki::core
        koyuki::engine
        koyuki_shaders
    PRIVATE
        koyuki_warnings
        koyuki_imgui
        ${_koyuki_sdl3_target}
)
if(UNIX AND NOT APPLE)
    target_link_libraries(koyuki_gpu PRIVATE dl)
endif()

if(KOYUKI_BUILD_APP)
    # Everything except main(), so tests can drive the player.
    add_library(koyuki_player STATIC
        src/app/player_session.hpp
        src/app/player_session.cpp
        src/app/player_app.hpp
        src/app/player_app.cpp
        src/app/player_app_commands.cpp
        src/app/player_app_window.cpp
        src/app/commands.hpp
        src/app/commands.cpp
        src/app/key_map.hpp
        src/app/key_map.cpp
        src/app/settings.hpp
        src/app/settings.cpp
        src/app/text_file.hpp
        src/app/text_file.cpp
        src/app/media_files.hpp
        src/app/media_files.cpp
        src/app/playlist.hpp
        src/app/playlist.cpp
        src/app/history.hpp
        src/app/history.cpp
        src/app/thumbnailer.hpp
        src/app/thumbnailer.cpp
        src/app/screenshot.hpp
        src/app/screenshot.cpp
        src/app/fullscreen_switch.hpp
        src/app/fullscreen_switch.cpp
        src/app/taskbar_buttons.hpp
        src/app/taskbar_buttons.cpp
        src/app/file_types.hpp
        src/app/file_types.cpp
        src/app/file_dialog.hpp
        src/app/file_dialog.cpp
        src/app/single_instance.hpp
        src/app/single_instance.cpp
        src/app/single_instance_windows.cpp
        src/app/image_writer.hpp
        src/app/image_writer.cpp
        src/app/utf8_path.hpp
        src/app/time_text.hpp
        src/app/telemetry_hud.hpp
        src/app/telemetry_hud.cpp
        src/app/ui/imgui_include.hpp
        src/app/ui/system_fonts.hpp
        src/app/ui/system_fonts.cpp
        src/app/ui/theme.hpp
        src/app/ui/theme.cpp
        src/app/ui/vector_path.hpp
        src/app/ui/vector_path.cpp
        src/app/ui/icons.hpp
        src/app/ui/icons.cpp
        src/app/ui/widgets.hpp
        src/app/ui/widgets.cpp
        src/app/ui/player_ui.hpp
        src/app/ui/player_ui.cpp
        src/app/ui/control_bar.cpp
        src/app/ui/menus.cpp
        src/app/ui/panels.hpp
        src/app/ui/panels.cpp
        src/app/ui/playlist_panel.cpp
        src/app/ui/settings_panel.cpp
    )
    add_library(koyuki::player ALIAS koyuki_player)
    target_link_libraries(koyuki_player
        PUBLIC
            koyuki::engine
            koyuki::gpu
            koyuki_imgui
            ${_koyuki_sdl3_target}
        PRIVATE
            koyuki_warnings
    )

    target_compile_definitions(koyuki_player PRIVATE KOYUKI_VERSION="${PROJECT_VERSION}")
    if(WIN32)
        target_link_libraries(koyuki_player PRIVATE comctl32 dwmapi ole32)
    endif()
    if(UNIX AND NOT APPLE)
        find_package(Fontconfig)
        if(Fontconfig_FOUND)
            target_compile_definitions(koyuki_player PRIVATE KOYUKI_HAS_FONTCONFIG=1)
            target_link_libraries(koyuki_player PRIVATE Fontconfig::Fontconfig)
        else()
            message(WARNING "Fontconfig not found: the UI will show Latin letters only")
        endif()
    endif()

    add_executable(koyukiplay src/app/main.cpp)
    target_link_libraries(koyukiplay
        PRIVATE
            koyuki::player
            koyuki_warnings
    )
    if(WIN32)
        target_sources(koyukiplay PRIVATE assets/logo/koyukiplay.rc)
        set_target_properties(koyukiplay PROPERTIES WIN32_EXECUTABLE ON)
    endif()
    if(MSVC)
        target_link_options(koyukiplay PRIVATE /ENTRY:mainCRTStartup)
    endif()
    koyuki_copy_runtime_dlls(koyukiplay)
endif()

if(KOYUKI_BUILD_SHARED)
    add_library(koyukiplay_shared SHARED
        include/koyukiplay/c_api.h
        src/c_api/c_api.cpp
    )
    add_library(koyuki::shared ALIAS koyukiplay_shared)
    set_target_properties(koyukiplay_shared PROPERTIES
        OUTPUT_NAME "koyukiplay"
        PDB_NAME "koyukiplay_dll"
        C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
        WINDOWS_EXPORT_ALL_SYMBOLS OFF
        PUBLIC_HEADER "${CMAKE_CURRENT_SOURCE_DIR}/include/koyukiplay/c_api.h"
    )
    target_include_directories(koyukiplay_shared
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:include>
    )
    target_compile_definitions(koyukiplay_shared
        PRIVATE KOYUKI_BUILDING_DLL=1
        INTERFACE KOYUKI_SHARED=1
    )
    target_link_libraries(koyukiplay_shared
        PRIVATE
            koyuki::engine
            koyuki_warnings
    )
    koyuki_copy_runtime_dlls(koyukiplay_shared)
endif()

if(KOYUKI_BUILD_BENCHMARKS)
    add_executable(bench_dsp_simd benchmarks/bench_dsp_simd.cpp)
    target_link_libraries(bench_dsp_simd
        PRIVATE
            koyuki::dsp
            koyuki_warnings
    )
endif()

if(KOYUKI_BUILD_TESTS)
    include(CTest)
    enable_testing()
    add_subdirectory(tests)
endif()

# ---------------------------------------------------------------------------
# Phase 5: Install & Release Packaging (Windows x64 / Linux x64)
# ---------------------------------------------------------------------------
include(GNUInstallDirs)

if(KOYUKI_BUILD_APP)
    install(TARGETS koyukiplay
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    )
endif()

if(KOYUKI_BUILD_SHARED)
    install(TARGETS koyukiplay_shared
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        PUBLIC_HEADER DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/koyukiplay"
    )
endif()

if(WIN32)
    if(FFMPEG_BIN_DIR AND EXISTS "${FFMPEG_BIN_DIR}")
        file(GLOB _install_ffmpeg_dlls "${FFMPEG_BIN_DIR}/*.dll")
        if(_install_ffmpeg_dlls)
            install(FILES ${_install_ffmpeg_dlls} DESTINATION "${CMAKE_INSTALL_BINDIR}")
        endif()
    endif()
    if(LIBASS_DLL AND EXISTS "${LIBASS_DLL}")
        install(FILES "${LIBASS_DLL}" DESTINATION "${CMAKE_INSTALL_BINDIR}")
    endif()
endif()

if(UNIX AND NOT APPLE AND TARGET koyukiplay)
    install(FILES packaging/linux/koyukiplay.desktop DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
    install(FILES assets/logo/koyukiplay.svg
            DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps")
endif()

install(FILES LICENSE README.md DESTINATION ".")

set(CPACK_PACKAGE_NAME "koyukiplay")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${PROJECT_DESCRIPTION}")
if(WIN32)
    set(CPACK_GENERATOR "ZIP")
else()
    set(CPACK_GENERATOR "TGZ")
endif()
include(CPack)
