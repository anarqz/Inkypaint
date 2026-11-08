/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
#include "nx/gpu/shader/ampere.h"
#include "nx/gpu/shader/ampere/program_capture.hpp"
extern "C" {
#include "snx_settings.h"
}
#include <cstdio>
#include <cstring>
#include <exception>

const char* shader_ampere_tensor_mode(void) {
    return g_settings.tensor_multiplies[0] ? g_settings.tensor_multiplies : nullptr;
}

static uint32_t read32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
static void write64(uint8_t* p, uint64_t value) {
    for (unsigned i = 0; i < 8; i++) p[i] = uint8_t(value >> (i * 8));
}
int shader_ampere_lower(const uint8_t* source, uint32_t source_size, uint32_t source_header,
                        uint8_t* destination, uint32_t capacity, ShAmpereInfo* info) {
    using namespace Shader::Ampere;
    if (!info) return 0;
    *info = {};
    info->texture_buffer = ~uint32_t{0};
    const auto fail = [&](const char* reason, uint32_t offset = 0) {
        info->error_offset = offset;
        std::snprintf(info->error, sizeof info->error, "%s", reason);
        return 0;
    };
    if (!source || !destination || (source_header != 0 && source_header != 128) ||
        source_size < source_header + 16 || (source_size - source_header) % 16 || capacity < 80)
        return fail("invalid native shader window");
    try {
        std::vector<Instruction> native;
        const uint32_t available = (source_size - source_header) / 16;
        ProgramCaptureState capture;
        bool complete = false;
        for (uint32_t index = 0; index < std::min(available, ProgramCaptureState::MaximumInstructions); index++) {
            Instruction instruction{};
            for (unsigned word = 0; word < 4; word++)
                instruction.words[word] = read32(source + source_header + index * 16 + word * 4);
            native.push_back(instruction);
            const auto status = capture.Observe(instruction, index);
            if (status == ProgramCaptureState::Result::InvalidTarget)
                return fail("native branch outside capture bounds", index * 16);
            if (status == ProgramCaptureState::Result::Complete) { complete = true; break; }
        }
        if (!complete) return fail("native program does not end inside the mapped window");
        auto lowered = LowerToMaxwell(native);
        if (!lowered) {
            std::snprintf(info->error, sizeof info->error, "%.*s", int(lowered.error.size()), lowered.error.data());
            info->error_offset = lowered.error_offset;
            info->tensor = lowered.error.rfind("native matrix multiply (", 0) == 0;
            return 0;
        }
        /* Task/mesh shared-memory pseudo-ops require a frontend extension.
           Keep them out of the existing Maxwell decoder until that exists. */
        for (const auto word : lowered.instructions)
            if ((word & UINT64_C(0xfffe000000000000)) == UINT64_C(0xefc0000000000000))
                return fail("native task/mesh shared-memory operations unsupported");
        size_t bytes = 80;
        for (size_t i = 0; i < lowered.instructions.size(); i++) {
            if ((bytes - 80) % 32 == 0) bytes += 8;
            bytes += 8;
        }
        bytes += 8; /* the existing shader scanner's trailing padding word */
        if (bytes > capacity) return fail("lowered native shader exceeds the shader window");
        std::array<uint8_t, 80> header{};
        if (source_header) std::memcpy(header.data(), source, header.size());
        std::memset(destination, 0, bytes);
        std::memcpy(destination, header.data(), header.size());
        size_t at = 80;
        for (const auto word : lowered.instructions) {
            if ((at - 80) % 32 == 0) at += 8;
            write64(destination + at, word);
            at += 8;
        }
        info->bytes = uint32_t(bytes);
        info->source_bytes = source_header + lowered.source_size;
        info->texture_buffer = lowered.required_texture_buffer;
        info->high_uniform_registers = lowered.high_uniform_registers;
        return 1;
    } catch (const std::exception&) {
        return fail("native shader lowering allocation failed");
    }
}
