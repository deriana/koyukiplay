# Compiles GLSL shaders to Vulkan 1.3 SPIR-V and generates embedded C++ headers.

find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(_shader_compiler_hints
    "${CMAKE_SOURCE_DIR}/build/_cache/glslang/bin"
)
if(DEFINED ENV{VULKAN_SDK} AND NOT "$ENV{VULKAN_SDK}" STREQUAL "")
    list(APPEND _shader_compiler_hints "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
endif()

find_program(KOYUKI_GLSLC NAMES glslc HINTS ${_shader_compiler_hints})
find_program(KOYUKI_GLSLANG NAMES glslangValidator glslang HINTS ${_shader_compiler_hints})

if(NOT KOYUKI_GLSLC AND NOT KOYUKI_GLSLANG)
    message(FATAL_ERROR
        "No GLSL-to-SPIR-V compiler found (glslc, glslangValidator, or glslang). "
        "Install LunarG Vulkan SDK or place glslang in build/_cache/glslang/bin."
    )
endif()

function(koyuki_compile_shader target_outputs_var shader_src symbol_name)
    get_filename_component(_fname "${shader_src}" NAME)
    set(_spv_file "${CMAKE_BINARY_DIR}/generated/shaders/${_fname}.spv")
    set(_hdr_file "${CMAKE_BINARY_DIR}/generated/shaders/${symbol_name}.hpp")

    if(KOYUKI_GLSLC)
        set(_compile_cmd
            "${KOYUKI_GLSLC}" --target-env=vulkan1.3 -O "${shader_src}" -o "${_spv_file}"
        )
    else()
        set(_compile_cmd
            "${KOYUKI_GLSLANG}" --target-env vulkan1.3 -V "${shader_src}" -o "${_spv_file}"
        )
    endif()

    add_custom_command(
        OUTPUT "${_spv_file}" "${_hdr_file}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/generated/shaders"
        COMMAND ${_compile_cmd}
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/cmake/embed_spv.py"
            "${_spv_file}" "${_hdr_file}" "${symbol_name}"
        DEPENDS "${shader_src}" "${CMAKE_SOURCE_DIR}/cmake/embed_spv.py"
        COMMENT "Compiling SPIR-V shader ${_fname} -> ${symbol_name}.hpp"
        VERBATIM
    )

    set(_list "${${target_outputs_var}}")
    list(APPEND _list "${_hdr_file}")
    set(${target_outputs_var} "${_list}" PARENT_SCOPE)
endfunction()
