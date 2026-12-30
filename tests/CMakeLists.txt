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

if(TARGET koyuki::shared)
    add_executable(test_c_api test_c_api.cpp)
    target_link_libraries(test_c_api
        PRIVATE
            koyuki::shared
            Catch2::Catch2WithMain
            koyuki_warnings
    )
    target_compile_definitions(test_c_api
        PRIVATE
            KOYUKI_TEST_MEDIA_DIR="${CMAKE_SOURCE_DIR}/tests/media"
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
