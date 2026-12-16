cmake_minimum_required(VERSION 3.24)
if(APPLE)
    project(inkypaint_pc LANGUAGES C CXX OBJCXX)
else()
    project(inkypaint_pc LANGUAGES C CXX)
endif()

find_package(Vulkan REQUIRED)
find_package(Vulkan QUIET COMPONENTS glslangValidator)
set(INKYPAINT_PC_RUNTIME_FINGERPRINT "" CACHE STRING "Content fingerprint from the PC title build driver")

add_library(inkypaint-pc-vulkan STATIC
    vulkan/astc.cpp
    vulkan/format.cpp
    vulkan/pipeline_state.cpp
    vulkan/topology.cpp
    vulkan/replay.c
    vulkan/sampler.cpp
    vulkan/shader_lib.cpp
    vulkan/shader_pack.cpp
    vulkan/vertex_input.cpp)
target_compile_features(inkypaint-pc-vulkan PUBLIC c_std_11 cxx_std_20)
target_include_directories(inkypaint-pc-vulkan PUBLIC ../gfx/nvn/include ../gfx/nvn aot/runtime)
target_link_libraries(inkypaint-pc-vulkan PUBLIC Vulkan::Vulkan)

add_executable(inkypaint-vulkan-probe vulkan_probe.cpp)
target_compile_features(inkypaint-vulkan-probe PRIVATE cxx_std_17)
target_link_libraries(inkypaint-vulkan-probe PRIVATE inkypaint-pc-vulkan)

option(INKYPAINT_PC_WINDOW "Enable desktop Vulkan presentation (GLFW or native Cocoa on macOS)" OFF)
option(INKYPAINT_PC_WINDOW_TEST "Exercise presentation and resize on the current display" OFF)
set(inkypaint_has_glfw OFF)
set(inkypaint_glfw_target "")
set(inkypaint_has_mac_window OFF)
if(INKYPAINT_PC_WINDOW)
    find_package(glfw3 3.3 CONFIG QUIET)
    if(glfw3_FOUND)
        set(inkypaint_has_glfw ON)
        set(inkypaint_glfw_target glfw)
    elseif(NOT WIN32 AND NOT APPLE)
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(GLFW3 QUIET IMPORTED_TARGET glfw3>=3.3)
            if(GLFW3_FOUND)
                set(inkypaint_has_glfw ON)
                set(inkypaint_glfw_target PkgConfig::GLFW3)
            endif()
        endif()
    endif()
    if(inkypaint_has_glfw)
        target_compile_definitions(inkypaint-vulkan-probe PRIVATE INKYPAINT_PC_WINDOW)
        target_link_libraries(inkypaint-vulkan-probe PRIVATE ${inkypaint_glfw_target})
    elseif(APPLE)
        set(inkypaint_has_mac_window ON)
    else()
        find_package(glfw3 3.3 CONFIG REQUIRED)
    endif()
elseif(INKYPAINT_PC_WINDOW_TEST)
    message(FATAL_ERROR "INKYPAINT_PC_WINDOW_TEST requires INKYPAINT_PC_WINDOW")
endif()

if(TARGET Vulkan::glslangValidator)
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
endif()

enable_testing()
option(INKYPAINT_PC_AOT "Build the x86-64 AArch64 recompiler and Vulkan NVN engine" OFF)
if(INKYPAINT_PC_AOT)
    add_subdirectory(aot)
    add_library(inkypaint-pc-vulkan-engine STATIC vulkan/engine.cpp vulkan/perf_overlay.cpp vulkan/game_overlay.cpp)
    target_compile_features(inkypaint-pc-vulkan-engine PUBLIC cxx_std_20)
    target_include_directories(inkypaint-pc-vulkan-engine PRIVATE ../gfx/tex)
    # engine.h includes game_overlay.h, which includes the launcher protocol header.
    target_include_directories(inkypaint-pc-vulkan-engine PUBLIC overlay)
    target_link_libraries(inkypaint-pc-vulkan-engine PUBLIC inkypaint-pc-vulkan inkypaint-aot-runtime)
    if(inkypaint_has_glfw)
        target_compile_definitions(inkypaint-pc-vulkan-engine PUBLIC INKYPAINT_PC_WINDOW)
        target_link_libraries(inkypaint-pc-vulkan-engine PUBLIC ${inkypaint_glfw_target})
        if(WIN32)
            target_link_libraries(inkypaint-pc-vulkan-engine PRIVATE windowscodecs ole32)
        elseif(NOT APPLE)
            find_package(JPEG QUIET)
            if(JPEG_FOUND)
                target_compile_definitions(inkypaint-pc-vulkan-engine PRIVATE INKYPAINT_HAS_LIBJPEG)
                target_link_libraries(inkypaint-pc-vulkan-engine PRIVATE JPEG::JPEG)
            endif()
        endif()
    elseif(inkypaint_has_mac_window)
        target_sources(inkypaint-pc-vulkan-engine PRIVATE vulkan/mac_window.mm)
        target_compile_definitions(inkypaint-pc-vulkan-engine PUBLIC INKYPAINT_PC_WINDOW INKYPAINT_PC_MAC_WINDOW)
        target_link_libraries(inkypaint-pc-vulkan-engine PUBLIC "-framework Cocoa" "-framework QuartzCore")
    endif()
    if(TARGET inkypaint-aot-run)
        if(INKYPAINT_PC_RUNTIME_FINGERPRINT)
            foreach(group IN ITEMS VULKAN ENGINE RUNTIME RUNNER)
                if(group STREQUAL "VULKAN")
                    set(runtime_target inkypaint-pc-vulkan)
                elseif(group STREQUAL "ENGINE")
                    set(runtime_target inkypaint-pc-vulkan-engine)
                elseif(group STREQUAL "RUNTIME")
                    set(runtime_target inkypaint-aot-runtime)
                else()
                    set(runtime_target inkypaint-aot-run)
                endif()
                set(stamp "${INKYPAINT_${group}_FINGERPRINT}")
                if(NOT stamp)
                    set(stamp "${INKYPAINT_PC_RUNTIME_FINGERPRINT}")
                endif()
                target_compile_definitions(${runtime_target} PRIVATE INKYPAINT_PC_RUNTIME_FINGERPRINT=${stamp})
            endforeach()
        endif()
        target_compile_definitions(inkypaint-aot-run PRIVATE INKYPAINT_AOT_VULKAN)
        target_link_libraries(inkypaint-aot-run PRIVATE inkypaint-pc-vulkan-engine)
    endif()
    if(TARGET Vulkan::glslangValidator)
        add_executable(inkypaint-vulkan-engine-test tests/vulkan_engine_test.cpp)
        target_link_libraries(inkypaint-vulkan-engine-test PRIVATE inkypaint-pc-vulkan-engine)
        set(feedback_spv "${CMAKE_CURRENT_BINARY_DIR}/feedback.frag.spv")
        set(feedback_glsl "${CMAKE_CURRENT_SOURCE_DIR}/tests/feedback.frag")
        add_custom_command(OUTPUT "${feedback_spv}"
            COMMAND Vulkan::glslangValidator -V --target-env vulkan1.1 "${feedback_glsl}" -o "${feedback_spv}"
            DEPENDS "${feedback_glsl}"
            VERBATIM)
        add_custom_target(pc-feedback-shader DEPENDS "${feedback_spv}")
        add_dependencies(inkypaint-vulkan-engine-test pc-probe-shaders pc-feedback-shader)
        add_test(NAME vulkan-nvn-engine COMMAND inkypaint-vulkan-engine-test
            "${CMAKE_CURRENT_BINARY_DIR}/probe.vert.spv"
            "${CMAKE_CURRENT_BINARY_DIR}/probe.frag.spv"
            "${CMAKE_CURRENT_BINARY_DIR}/engine-pipeline-cache.bin"
            "${feedback_spv}")
    endif()
endif()
add_executable(inkypaint-shader-pack-test aot/tests/shader_pack_test.cpp)
target_link_libraries(inkypaint-shader-pack-test PRIVATE inkypaint-pc-vulkan)
target_include_directories(inkypaint-shader-pack-test PRIVATE vulkan)
add_test(NAME shader-pack COMMAND inkypaint-shader-pack-test)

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
