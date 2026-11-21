cmake_minimum_required(VERSION 3.24)
project(inkypaint_pc LANGUAGES C CXX)

find_package(Vulkan REQUIRED COMPONENTS glslangValidator)

add_library(inkypaint-pc-vulkan STATIC
    vulkan/format.cpp
    vulkan/topology.cpp
    vulkan/replay.c
    vulkan/vertex_input.cpp)
target_compile_features(inkypaint-pc-vulkan PUBLIC c_std_11 cxx_std_17)
target_include_directories(inkypaint-pc-vulkan PUBLIC ../gfx/nvn/include ../gfx/nvn)
target_link_libraries(inkypaint-pc-vulkan PUBLIC Vulkan::Vulkan)

add_executable(inkypaint-vulkan-probe vulkan_probe.cpp)
target_compile_features(inkypaint-vulkan-probe PRIVATE cxx_std_17)
target_link_libraries(inkypaint-vulkan-probe PRIVATE inkypaint-pc-vulkan)

option(INKYPAINT_PC_WINDOW "Enable desktop Vulkan presentation with GLFW" OFF)
option(INKYPAINT_PC_WINDOW_TEST "Exercise presentation and resize on the current display" OFF)
if(INKYPAINT_PC_WINDOW)
    find_package(glfw3 3.4 CONFIG REQUIRED)
    target_compile_definitions(inkypaint-vulkan-probe PRIVATE INKYPAINT_PC_WINDOW)
    target_link_libraries(inkypaint-vulkan-probe PRIVATE glfw)
elseif(INKYPAINT_PC_WINDOW_TEST)
    message(FATAL_ERROR "INKYPAINT_PC_WINDOW_TEST requires INKYPAINT_PC_WINDOW")
endif()

foreach(stage vert frag)
    set(input "${CMAKE_CURRENT_SOURCE_DIR}/probe.${stage}")
    set(output "${CMAKE_CURRENT_BINARY_DIR}/probe.${stage}.spv")
    add_custom_command(
        OUTPUT "${output}"
        COMMAND Vulkan::glslangValidator -V --target-env vulkan1.1 "${input}" -o "${output}"
        DEPENDS "${input}"
        VERBATIM
    )
    list(APPEND shader_outputs "${output}")
endforeach()
add_custom_target(pc-probe-shaders DEPENDS ${shader_outputs})
add_dependencies(inkypaint-vulkan-probe pc-probe-shaders)

enable_testing()
option(INKYPAINT_PC_AOT "Build the x86-64 AArch64 recompiler smoke test" OFF)
if(INKYPAINT_PC_AOT)
    add_subdirectory(aot)
endif()
add_test(NAME vulkan-frame COMMAND inkypaint-vulkan-probe
    "${CMAKE_CURRENT_BINARY_DIR}/probe.vert.spv"
    "${CMAKE_CURRENT_BINARY_DIR}/probe.frag.spv"
    "${CMAKE_CURRENT_BINARY_DIR}/frame.ppm")

foreach(mode indexed indirect indexed-indirect)
    add_test(NAME vulkan-${mode} COMMAND inkypaint-vulkan-probe --${mode}
        "${CMAKE_CURRENT_BINARY_DIR}/probe.vert.spv"
        "${CMAKE_CURRENT_BINARY_DIR}/probe.frag.spv"
        "${CMAKE_CURRENT_BINARY_DIR}/${mode}.ppm")
    add_test(NAME compare-${mode} COMMAND "${CMAKE_COMMAND}" -E compare_files
        "${CMAKE_CURRENT_BINARY_DIR}/frame.ppm"
        "${CMAKE_CURRENT_BINARY_DIR}/${mode}.ppm")
    set_tests_properties(compare-${mode} PROPERTIES DEPENDS "vulkan-frame;vulkan-${mode}")
endforeach()

if(INKYPAINT_PC_WINDOW_TEST)
    add_test(NAME vulkan-window COMMAND inkypaint-vulkan-probe --window
        "${CMAKE_CURRENT_BINARY_DIR}/probe.vert.spv"
        "${CMAKE_CURRENT_BINARY_DIR}/probe.frag.spv" 8)
    set_tests_properties(vulkan-window PROPERTIES TIMEOUT 20)
endif()

set(INKYPAINT_PROBE_FRAGMENT "" CACHE FILEPATH "Local Splatoon 3 probe fragment SPIR-V")
if(INKYPAINT_PROBE_FRAGMENT)
    add_test(NAME splatoon-fragment COMMAND inkypaint-vulkan-probe
        "${CMAKE_CURRENT_BINARY_DIR}/probe.vert.spv"
        "${INKYPAINT_PROBE_FRAGMENT}"
        "${CMAKE_CURRENT_BINARY_DIR}/splatoon.ppm")
    add_test(NAME compare-fragments COMMAND "${CMAKE_COMMAND}" -E compare_files
        "${CMAKE_CURRENT_BINARY_DIR}/frame.ppm"
        "${CMAKE_CURRENT_BINARY_DIR}/splatoon.ppm")
    set_tests_properties(compare-fragments PROPERTIES DEPENDS "vulkan-frame;splatoon-fragment")
endif()
