find_package(Catch2 3 QUIET)

if(NOT Catch2_FOUND)
    include(FetchContent)
    FetchContent_Declare(
        Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG v3.8.1
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(Catch2)
endif()

if(DEFINED catch2_SOURCE_DIR)
    list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
endif()
include(Catch)

function(koyuki_add_core_test target_name source_file)
    add_executable(${target_name} ${source_file})
    target_link_libraries(${target_name}
        PRIVATE
            koyuki::core
            Catch2::Catch2WithMain
            koyuki_warnings
    )
    catch_discover_tests(${target_name})
endfunction()

koyuki_add_core_test(test_spsc_ring_buffer test_spsc_ring_buffer.cpp)
koyuki_add_core_test(test_media_clock test_media_clock.cpp)
koyuki_add_core_test(test_core_primitives test_core_primitives.cpp)

add_executable(test_av_synchronizer test_av_synchronizer.cpp)
target_link_libraries(test_av_synchronizer
    PRIVATE
        koyuki::sync
        Catch2::Catch2WithMain
        koyuki_warnings
)
catch_discover_tests(test_av_synchronizer)

add_executable(test_phase1_pipeline test_phase1_pipeline.cpp)
target_link_libraries(test_phase1_pipeline
    PRIVATE
        koyuki::engine
        Catch2::Catch2WithMain
        koyuki_warnings
)
target_compile_definitions(test_phase1_pipeline
    PRIVATE
        KOYUKI_TEST_MEDIA_DIR="${CMAKE_SOURCE_DIR}/tests/media"
)
koyuki_copy_runtime_dlls(test_phase1_pipeline)
catch_discover_tests(test_phase1_pipeline)

add_executable(test_phase2_gpu_decode test_phase2_gpu_decode.cpp)
target_link_libraries(test_phase2_gpu_decode
    PRIVATE
        koyuki::engine
        koyuki::gpu
        koyuki_shaders
        Catch2::Catch2WithMain
        koyuki_warnings
)
target_compile_definitions(test_phase2_gpu_decode
    PRIVATE
        KOYUKI_TEST_MEDIA_DIR="${CMAKE_SOURCE_DIR}/tests/media"
)
koyuki_copy_runtime_dlls(test_phase2_gpu_decode)
catch_discover_tests(test_phase2_gpu_decode)

add_executable(test_phase3_anime test_phase3_anime.cpp)
target_link_libraries(test_phase3_anime
    PRIVATE
        koyuki::engine
        koyuki::sync
        koyuki::subtitles
        koyuki_shaders
        Catch2::Catch2WithMain
        koyuki_warnings
)
target_compile_definitions(test_phase3_anime
    PRIVATE
        KOYUKI_TEST_MEDIA_DIR="${CMAKE_SOURCE_DIR}/tests/media"
)
koyuki_copy_runtime_dlls(test_phase3_anime)
catch_discover_tests(test_phase3_anime)

add_executable(test_dsp_simd test_dsp_simd.cpp)
target_link_libraries(test_dsp_simd
    PRIVATE
        koyuki::dsp
        koyuki::gpu
        koyuki_shaders
        Catch2::Catch2WithMain
        koyuki_warnings
)
koyuki_copy_runtime_dlls(test_dsp_simd)
catch_discover_tests(test_dsp_simd)

# Tiny files with known content for the regression tests. Each audio track is a ramp of
# (seconds since its start) / 20, and sync.mkv has a single keyframe.
set(KOYUKI_REGRESSION_MEDIA_DIR "${CMAKE_CURRENT_BINARY_DIR}/regression_media")
file(MAKE_DIRECTORY "${KOYUKI_REGRESSION_MEDIA_DIR}")
find_program(KOYUKI_FFMPEG_EXECUTABLE ffmpeg HINTS "${FFMPEG_BIN_DIR}")
if(KOYUKI_FFMPEG_EXECUTABLE)
    set(_cues "${KOYUKI_REGRESSION_MEDIA_DIR}/cues.srt")
    file(CONFIGURE OUTPUT "${_cues}" @ONLY CONTENT [[
1
00:00:01,000 --> 00:00:02,000
<i>Bottom</i> line

2
00:00:02,500 --> 00:00:03,500
{\an8}Top line
]])
    set(_ffmpeg ${KOYUKI_FFMPEG_EXECUTABLE} -hide_banner -loglevel error -nostdin -y)
    set(_video -c:v mpeg4 -g 600 -bf 0 -sc_threshold 1000000000 -q:v 8)
    set(_audio -c:a flac)
    function(koyuki_regression_media name)
        add_custom_command(
            OUTPUT "${KOYUKI_REGRESSION_MEDIA_DIR}/${name}"
            COMMAND ${_ffmpeg} ${ARGN} "${KOYUKI_REGRESSION_MEDIA_DIR}/${name}"
            VERBATIM
        )
        set_property(GLOBAL APPEND PROPERTY KOYUKI_REGRESSION_MEDIA
            "${KOYUKI_REGRESSION_MEDIA_DIR}/${name}")
    endfunction()

    koyuki_regression_media(sync.mkv
        -f lavfi -i testsrc2=s=320x180:r=60:d=10
        -f lavfi -i aevalsrc=t/20:c=stereo:s=48000:d=10
        -i "${_cues}" ${_video} ${_audio} -c:s srt)
    koyuki_regression_media(short_audio.mkv
        -f lavfi -i testsrc2=s=320x180:r=25:d=3
        -f lavfi -i aevalsrc=t/20:c=stereo:s=48000:d=2 ${_video} ${_audio})
    koyuki_regression_media(late_audio.mkv
        -f lavfi -i testsrc2=s=320x180:r=60:d=8
        -itsoffset 6 -f lavfi -i aevalsrc=t/20:c=stereo:s=48000:d=2 ${_video} ${_audio})
    koyuki_regression_media(video_only.mkv
        -f lavfi -i testsrc2=s=320x180:r=25:d=5 -vf setsar=4/3 ${_video})
    koyuki_regression_media(long.mkv
        -f lavfi -i testsrc2=s=160x90:r=5:d=200 -c:v mpeg4 -g 10 -q:v 8)
    koyuki_regression_media(movtext.mp4
        -f lavfi -i testsrc2=s=320x180:r=25:d=5
        -f lavfi -i aevalsrc=t/20:c=stereo:s=48000:d=5
        -i "${_cues}" ${_video} -c:a aac -c:s mov_text)
    get_property(_regression_media GLOBAL PROPERTY KOYUKI_REGRESSION_MEDIA)
endif()
add_custom_target(koyuki_regression_media_files DEPENDS ${_regression_media})

add_executable(test_regressions test_regressions.cpp)
add_dependencies(test_regressions koyuki_regression_media_files)
target_link_libraries(test_regressions
    PRIVATE
        koyuki::engine
        koyuki::gpu
        koyuki::subtitles
        koyuki::sync
        koyuki::dsp
        Catch2::Catch2WithMain
        koyuki_warnings
)
target_compile_definitions(test_regressions
    PRIVATE
        KOYUKI_REGRESSION_MEDIA_DIR="${KOYUKI_REGRESSION_MEDIA_DIR}"
)
koyuki_copy_runtime_dlls(test_regressions)
catch_discover_tests(test_regressions)

if(TARGET koyuki::player)
    foreach(_test test_player test_player_model test_single_instance test_ui)
        add_executable(${_test} ${_test}.cpp)
        add_dependencies(${_test} koyuki_regression_media_files)
        target_link_libraries(${_test}
            PRIVATE
                koyuki::player
                Catch2::Catch2WithMain
                koyuki_warnings
        )
        target_compile_definitions(${_test}
            PRIVATE
                KOYUKI_REGRESSION_MEDIA_DIR="${KOYUKI_REGRESSION_MEDIA_DIR}"
                KOYUKI_TEST_MEDIA_DIR="${CMAKE_SOURCE_DIR}/tests/media"
                KOYUKI_UI_SHOTS_DIR="${CMAKE_CURRENT_BINARY_DIR}/ui_shots"
        )
        koyuki_copy_runtime_dlls(${_test})
    endforeach()
    catch_discover_tests(test_player)
    catch_discover_tests(test_player_model)
    catch_discover_tests(test_single_instance)
    # Windows of parallel runs would cover each other and compete for the GPU.
    catch_discover_tests(test_ui PROPERTIES LABELS ui RUN_SERIAL ON)
endif()

if(TARGET koyuki::shared)
    add_executable(test_c_api test_c_api.cpp)
    target_link_libraries(test_c_api
        PRIVATE
            koyuki::shared
            Catch2::Catch2WithMain
            koyuki_warnings
    )
    add_dependencies(test_c_api koyuki_regression_media_files)
    target_compile_definitions(test_c_api
        PRIVATE
            KOYUKI_TEST_MEDIA_DIR="${CMAKE_SOURCE_DIR}/tests/media"
            KOYUKI_REGRESSION_MEDIA_DIR="${KOYUKI_REGRESSION_MEDIA_DIR}"
    )
    if(WIN32)
        add_custom_command(TARGET test_c_api POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:koyukiplay_shared>
                $<TARGET_FILE_DIR:test_c_api>
            COMMENT "Copying koyukiplay.dll for test_c_api"
        )
    endif()
    koyuki_copy_runtime_dlls(test_c_api)
    catch_discover_tests(test_c_api)
endif()
