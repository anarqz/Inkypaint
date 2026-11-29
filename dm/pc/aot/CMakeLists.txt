cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(inkypaint_aot LANGUAGES C CXX)
    enable_testing()
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)

include(CMakePushCheckState)
include(CheckCXXSourceCompiles)
cmake_push_check_state(RESET)
set(CMAKE_REQUIRED_LIBRARIES OpenSSL::SSL OpenSSL::Crypto)
set(CMAKE_REQUIRED_QUIET TRUE)
# A distribution can install the common headers and libraries without the
# target architecture's generated OpenSSL configuration header.
unset(INKYPAINT_OPENSSL_USABLE CACHE)
check_cxx_source_compiles([=[
    #include <openssl/ssl.h>
    int main() { return TLS_method() == nullptr; }
]=] INKYPAINT_OPENSSL_USABLE)
cmake_pop_check_state()
if(NOT INKYPAINT_OPENSSL_USABLE)
    if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$"
       AND EXISTS "/etc/os-release")
        file(STRINGS "/etc/os-release" inkypaint_fedora_id REGEX "^ID=\"?fedora\"?$")
        if(inkypaint_fedora_id)
            message(FATAL_ERROR
                "OpenSSL headers or libraries are incomplete. Run: sudo dnf install openssl-devel.x86_64")
        endif()
    endif()
    message(FATAL_ERROR
        "OpenSSL headers or libraries are incomplete for ${CMAKE_SYSTEM_PROCESSOR}. Install or repair the matching OpenSSL development package.")
endif()

set(aot_input "${CMAKE_CURRENT_BINARY_DIR}/fixture")
set(aot_output "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(aot_sources "${aot_output}/fixture_000.cpp" "${aot_output}/fixture_table.cpp")
add_custom_command(OUTPUT ${aot_sources} "${aot_input}/fixture.img" "${aot_input}/romfs.img"
    COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tests/make_fixture.py" "${aot_input}"
    COMMAND "${CMAKE_COMMAND}" -E env PYTHONDONTWRITEBYTECODE=1
        "$<TARGET_FILE:Python3::Interpreter>" "${CMAKE_CURRENT_SOURCE_DIR}/tools/lift.py"
        "${aot_input}" fixture "${aot_output}" --only 0,1c --include-leaf-returns
    DEPENDS tests/make_fixture.py tools/lift.py tools/a64.py tools/neon.py tools/bootstrap_overrides.py
    VERBATIM)

set(nvn_names_file "${CMAKE_CURRENT_SOURCE_DIR}/../../gfx/nvn/names.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${nvn_names_file}")
file(STRINGS "${nvn_names_file}" nvn_names REGEX "^nvn[A-Za-z0-9_]+$")
list(JOIN nvn_names "\",\n    \"" nvn_name_rows)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/pc_nvn_names.inc"
    CONTENT "    \"${nvn_name_rows}\"\n")

add_library(inkypaint-aot-runtime STATIC
    runtime/account_local.cpp
    runtime/audio_service.cpp
    runtime/audio_sink.cpp
    runtime/crc.cpp
    runtime/grid0_net.cpp
    runtime/grid0_tls.cpp
    runtime/guest_arena.cpp
    runtime/guest_runtime.cpp
    runtime/hid_boot.cpp
    runtime/horizon_boot.cpp
    runtime/horizon_ipc.cpp
    runtime/horizon_services.cpp
    runtime/horizon_threads.cpp
    runtime/nvn_boot.cpp
    runtime/nvn_buffer.cpp
    runtime/nvn_command.cpp
    runtime/nvn_event.cpp
    runtime/nvn_pipeline.cpp
    runtime/nvn_program.cpp
    runtime/nvn_queue.cpp
    runtime/nvn_sampler.cpp
    runtime/nvn_vertex.cpp
    runtime/nvn_virtual_memory.cpp
    runtime/nvn_texture.cpp
    runtime/nvn_texels.cpp
    runtime/nvn_window.cpp
    runtime/romfs_service.cpp
    runtime/shared_font.cpp
    runtime/startup.cpp
    ../../gfx/nvn/nvn_tex.c
    ../../gfx/tex/nvn_deswizzle.c)
target_include_directories(inkypaint-aot-runtime
    PUBLIC runtime
        "${CMAKE_CURRENT_SOURCE_DIR}/../../gfx/nvn"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../gfx/nvn/include"
    PRIVATE "${CMAKE_CURRENT_BINARY_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../gfx/tex"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../host")
target_link_libraries(inkypaint-aot-runtime PUBLIC Threads::Threads OpenSSL::SSL OpenSSL::Crypto)
if(APPLE)
    target_link_libraries(inkypaint-aot-runtime PUBLIC "-framework AudioToolbox")
elseif(WIN32)
    target_link_libraries(inkypaint-aot-runtime PUBLIC winmm ole32 uuid ws2_32 iphlpapi crypt32 hid setupapi)
elseif(UNIX)
    target_link_libraries(inkypaint-aot-runtime PUBLIC ${CMAKE_DL_LIBS})
endif()
target_compile_features(inkypaint-aot-runtime PUBLIC cxx_std_20 PRIVATE c_std_11)
add_executable(inkypaint-aot-smoke tests/smoke.cpp ${aot_sources})
target_link_libraries(inkypaint-aot-smoke PRIVATE inkypaint-aot-runtime)
if(CMAKE_OSX_ARCHITECTURES)
    set(aot_host_arch "${CMAKE_OSX_ARCHITECTURES}")
else()
    set(aot_host_arch "${CMAKE_SYSTEM_PROCESSOR}")
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC"
   AND aot_host_arch MATCHES "^(x86_64|AMD64|amd64)$")
    target_compile_options(inkypaint-aot-runtime PUBLIC -mcx16 -mssse3 -msse4.1 -mpopcnt)
endif()
if(MINGW AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    # Lifted code uses MSVC intrinsics such as __umulh. MinGW's headers declare
    # them, and Clang lowers them to instructions with Microsoft extensions enabled.
    target_compile_options(inkypaint-aot-runtime PUBLIC $<$<COMPILE_LANGUAGE:CXX>:-fms-extensions>)
endif()
option(INKYPAINT_AOT_FORCE_INLINE "Force inline lifted CPU/NEON helpers for 60 fps Release builds" OFF)
if(INKYPAINT_AOT_FORCE_INLINE)
    target_compile_definitions(inkypaint-aot-runtime PUBLIC RT_FORCE_INLINE)
endif()
add_test(NAME aot-guest COMMAND inkypaint-aot-smoke "${aot_input}/fixture.img")
add_test(NAME aot-startup COMMAND inkypaint-aot-smoke --startup)
add_test(NAME aot-prelink COMMAND Python3::Interpreter -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_link_images.py")

add_executable(inkypaint-aot-romfs-test tests/romfs.cpp)
target_link_libraries(inkypaint-aot-romfs-test PRIVATE inkypaint-aot-runtime)
add_custom_target(aot-romfs-fixture DEPENDS "${aot_input}/romfs.img")
add_dependencies(inkypaint-aot-romfs-test aot-romfs-fixture)
add_test(NAME aot-romfs COMMAND inkypaint-aot-romfs-test "${aot_input}/romfs.img")

add_executable(inkypaint-aot-ipc-test tests/ipc.cpp)
target_link_libraries(inkypaint-aot-ipc-test PRIVATE inkypaint-aot-runtime)
add_test(NAME aot-ipc COMMAND inkypaint-aot-ipc-test)

add_executable(inkypaint-aot-nvn-frame-test tests/nvn_frame.cpp)
target_link_libraries(inkypaint-aot-nvn-frame-test PRIVATE inkypaint-aot-runtime)
add_test(NAME aot-nvn-frame COMMAND inkypaint-aot-nvn-frame-test)

add_executable(inkypaint-aot-grid0-test tests/grid0.cpp)
target_link_libraries(inkypaint-aot-grid0-test PRIVATE inkypaint-aot-runtime)
add_test(NAME aot-grid0 COMMAND inkypaint-aot-grid0-test)

set(INKYPAINT_AOT_RUN_MODULE "" CACHE STRING "Semicolon-separated modules generated by lift.py")
set(INKYPAINT_AOT_RUN_SOURCES "" CACHE PATH "Directory of generated C++ files")
if(INKYPAINT_AOT_RUN_MODULE)
    if(NOT INKYPAINT_AOT_RUN_SOURCES)
        message(FATAL_ERROR "Set the generated AOT source directory")
    endif()
    set(lifted_sources "")
    set(module_declarations "")
    set(module_rows "")
    foreach(module IN LISTS INKYPAINT_AOT_RUN_MODULE)
        if(NOT module MATCHES "^[a-zA-Z_][a-zA-Z0-9_]*$")
            message(FATAL_ERROR "Invalid AOT module identifier: ${module}")
        endif()
        file(GLOB sources CONFIGURE_DEPENDS "${INKYPAINT_AOT_RUN_SOURCES}/${module}_*.cpp")
        if(NOT sources)
            message(FATAL_ERROR "No lifted AOT sources for ${module}")
        endif()
        list(APPEND lifted_sources ${sources})
        string(APPEND module_declarations
            "uint64_t g_base_${module} = 0;\n"
            "extern const FnEntry ${module}_table[];\n"
            "extern const size_t ${module}_table_size;\n"
            "extern const char ${module}_build_id[];\n")
        string(APPEND module_rows
            "    {\"${module}\", g_base_${module}, ${module}_table, ${module}_table_size, ${module}_build_id},\n")
    endforeach()
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/run_modules.inc"
        CONTENT "${module_declarations}\nstatic const CompiledModule compiled_modules[] = {\n${module_rows}};\n")
    add_library(inkypaint-aot-lifted STATIC ${lifted_sources})
    target_link_libraries(inkypaint-aot-lifted PUBLIC inkypaint-aot-runtime)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU" AND NOT CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
        target_compile_options(inkypaint-aot-lifted PRIVATE -O2 -Wno-parentheses-equality -Wno-unused-label)
    endif()
    set(INKYPAINT_AOT_O0_FILES "" CACHE STRING "Semicolon-separated lifted .cpp basenames to compile at -O0")
    foreach(src_path IN LISTS lifted_sources)
        get_filename_component(src_name "${src_path}" NAME)
        if(src_name MATCHES "_o0_[0-9]+\\.cpp$" OR src_name MATCHES "_table\\.cpp$")
            set_source_files_properties("${src_path}" PROPERTIES COMPILE_OPTIONS "-O0;-URT_FORCE_INLINE")
        endif()
    endforeach()
    foreach(o0_name IN LISTS INKYPAINT_AOT_O0_FILES)
        set(o0_path "${INKYPAINT_AOT_RUN_SOURCES}/${o0_name}")
        if(EXISTS "${o0_path}")
            set_source_files_properties("${o0_path}" PROPERTIES COMPILE_OPTIONS "-O0;-URT_FORCE_INLINE")
        endif()
    endforeach()
    add_executable(inkypaint-aot-run runtime/run_module.cpp)
    target_include_directories(inkypaint-aot-run PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(inkypaint-aot-run PRIVATE inkypaint-aot-lifted inkypaint-aot-runtime)
    if(TARGET inkypaint-pc-vulkan-engine)
        target_compile_definitions(inkypaint-aot-run PRIVATE INKYPAINT_AOT_VULKAN)
        target_link_libraries(inkypaint-aot-run PRIVATE inkypaint-pc-vulkan-engine)
    endif()
endif()
