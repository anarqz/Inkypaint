# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
# Native Metal is independent of MoltenVK. Keep the dependency out of non-Apple builds.
option(SNX_METAL "Build the native Metal renderer (Apple silicon macOS)" ${APPLE})
if(SNX_METAL AND APPLE AND NOT IOS)
    enable_language(OBJC)
    CPMAddPackage(NAME spirv_cross_native VERSION 1.4.363.0
        URL https://github.com/KhronosGroup/SPIRV-Cross/archive/refs/tags/vulkan-sdk-1.4.363.0.tar.gz
        URL_HASH SHA256=f708982e88b763ef5b0394ed468fc2c3628f68cdab89f2e7a946cd628c04e721
        EXCLUDE_FROM_ALL YES
        OPTIONS "SPIRV_CROSS_CLI OFF" "SPIRV_CROSS_ENABLE_TESTS OFF" "SPIRV_CROSS_ENABLE_HLSL OFF"
                "SPIRV_CROSS_ENABLE_CPP OFF" "SPIRV_CROSS_ENABLE_REFLECT OFF" "SPIRV_CROSS_ENABLE_C_API ON")
    snx_quiet(spirv-cross-core spirv-cross-glsl spirv-cross-msl spirv-cross-c)
    snx_component(metal gpu/metal/device.m gpu/metal/format.m gpu/metal/shader.m gpu/metal/surface.m
                        gpu/metal/bindings.m gpu/metal/transfer.m gpu/metal/query.m gpu/metal/render.m gpu/metal/ui.m gpu/metal/renderer.m)
    target_link_libraries(snx_metal PRIVATE spirv-cross-c snx_xxhash SDL3::SDL3 "-framework Metal" "-framework QuartzCore" "-framework Foundation")
    target_compile_options(snx_metal PRIVATE -fno-objc-arc -Werror=missing-prototypes -Werror=missing-variable-declarations)
    target_include_directories(snx_metal PRIVATE "${CMAKE_BINARY_DIR}/generated")
    target_compile_definitions(snx_nx_flags INTERFACE SNX_HAVE_METAL=1)
    # Embed utility MSL so a deployed runtime has no dependency on the source tree or a .metal file beside it.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/gpu/metal/utility.metal")
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/gpu/metal/utility.metal" utility)
    string(REPLACE "\\" "\\\\" utility "${utility}")
    string(REPLACE "\"" "\\\"" utility "${utility}")
    string(REPLACE "\n" "\\n\"\n\"" utility "${utility}")
    file(WRITE "${CMAKE_BINARY_DIR}/generated/nx/gpu/metal/utility_source.h" "static const char mt_utility_source[] = \"${utility}\";\n")
    list(APPEND components metal)
endif()
