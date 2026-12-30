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

function(koyuki_add_test target_name source_file)
    add_executable(${target_name} ${source_file})
    target_link_libraries(${target_name}
        PRIVATE
            koyuki::core
            Catch2::Catch2WithMain
            koyuki_warnings
            koyuki_sanitizers
    )
    catch_discover_tests(${target_name})
endfunction()

koyuki_add_test(test_spsc_ring_buffer test_spsc_ring_buffer.cpp)
koyuki_add_test(test_media_clock test_media_clock.cpp)
koyuki_add_test(test_core_primitives test_core_primitives.cpp)
