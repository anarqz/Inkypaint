// SPDX-License-Identifier: GPL-3.0-or-later
#include "shader_lib.h"

#include "dmsh_abi.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unordered_set>

namespace nvk {
namespace {

constexpr uint32_t SpvMagic = 0x07230203u;
constexpr uint16_t OpExtInstImport = 11;
constexpr uint16_t OpExtInst = 12;
constexpr uint16_t OpCapability = 17;
constexpr uint16_t OpTypeBool = 20;
constexpr uint16_t OpTypeInt = 21;
constexpr uint16_t OpTypeFloat = 22;
constexpr uint16_t OpTypeVector = 23;
constexpr uint16_t OpFAdd = 129;
constexpr uint16_t OpFSub = 131;
constexpr uint16_t OpFMul = 133;
constexpr uint16_t OpFDiv = 136;
constexpr uint16_t OpSelect = 169;
constexpr uint16_t OpFUnordNotEqual = 183;
constexpr uint16_t OpFOrdLessThanEqual = 188;
constexpr uint16_t OpTypeArray = 28;
constexpr uint16_t OpTypeStruct = 30;
constexpr uint16_t OpTypeImage = 25;
constexpr uint16_t OpTypeSampler = 26;
constexpr uint16_t OpTypeSampledImage = 27;
constexpr uint16_t OpTypePointer = 32;
constexpr uint16_t OpMemberName = 6;
constexpr uint16_t OpConstant = 43;
constexpr uint16_t OpFunction = 54;
constexpr uint16_t OpVariable = 59;
constexpr uint16_t OpLoad = 61;
constexpr uint16_t OpStore = 62;
constexpr uint16_t OpAccessChain = 65;
constexpr uint16_t OpInBoundsAccessChain = 66;
constexpr uint16_t OpDecorate = 71;
constexpr uint16_t OpMemberDecorate = 72;
constexpr uint16_t OpBitcast = 124;
constexpr uint32_t CapabilityFloat64 = 10;
constexpr uint32_t CapabilityCullDistance = 33;

constexpr uint32_t DecBlock = 2;
constexpr uint32_t DecBufferBlock = 3;
constexpr uint32_t DecBuiltIn = 11;
constexpr uint32_t DecBinding = 33;
constexpr uint32_t DecDescriptorSet = 34;
constexpr uint32_t DecLocation = 30;
constexpr uint32_t DecNoContraction = 42;
constexpr uint32_t BuiltInClipDistance = 3;
constexpr uint32_t BuiltInCullDistance = 4;

constexpr uint32_t StorageUniformConstant = 0;
constexpr uint32_t StorageInput = 1;
constexpr uint32_t StorageUniform = 2;
constexpr uint32_t StorageOutput = 3;
constexpr uint32_t StorageStorageBuffer = 12;

uint64_t hash_bindings(std::span<const ReflectedBinding> bindings) {
    uint64_t h = 14695981039346656037ull;
    auto mix = [&](uint32_t v) {
        h ^= v;
        h *= 1099511628211ull;
    };
    for (const auto &b : bindings) {
        mix(b.set);
        mix(b.binding);
        mix(static_cast<uint32_t>(b.type));
        mix(b.count);
        mix(static_cast<uint32_t>(b.stages));
        mix(static_cast<uint32_t>(b.kind));
        mix(static_cast<uint32_t>(b.slot));
        mix(b.byte_offset);
        mix(static_cast<uint32_t>(b.sampler_slot));
        mix(static_cast<uint32_t>(b.sampler_cbuf));
        mix(b.sampler_offset);
        mix(b.handle_type);
        mix(b.view_type);
    }
    return h;
}

uint32_t c0_ssbo_base_for_stage(VkShaderStageFlagBits stage) {
    switch (stage) {
    case VK_SHADER_STAGE_VERTEX_BIT: return DMSH_C0_SSBO_VS;
    case VK_SHADER_STAGE_FRAGMENT_BIT: return DMSH_C0_SSBO_PS;
    case VK_SHADER_STAGE_COMPUTE_BIT: return DMSH_C0_SSBO_CS;
    case VK_SHADER_STAGE_GEOMETRY_BIT: return DMSH_C0_SSBO_GS;
    default: return DMSH_C0_SSBO_VS;
    }
}

// dmsh_xlate assigns set=0, binding=1..N independently per shader stage (designed for Metal).
// In Vulkan graphics pipelines, all stages share descriptor set 0, so we remap each graphics
// stage's set-0 bindings into disjoint 256-binding bands directly in the SPIR-V bytecode.
uint32_t stage_binding_offset(VkShaderStageFlagBits stage) {
    switch (stage) {
    case VK_SHADER_STAGE_VERTEX_BIT: return 0u;
    case VK_SHADER_STAGE_FRAGMENT_BIT: return 256u;
    case VK_SHADER_STAGE_GEOMETRY_BIT: return 512u;
    case VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT: return 768u;
    case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT: return 1024u;
    case VK_SHADER_STAGE_COMPUTE_BIT: return 0u;
    default: return 0u;
    }
}

void patch_spirv_vertex_invariance(std::vector<uint32_t> &words, VkShaderStageFlagBits stage) {
    // Guarantee bit-exact gl_Position invariance across depth pre-pass and opaque-pass
    // vertex/geometry/tess-eval shaders on Vulkan drivers (notably Intel Arc IGC) where
    // OpMemberDecorate %gl_PerVertex 0 Invariant alone does not prevent FMA contraction
    // or GLSL.std.450 Fma fusion differences when a position is shared with varyings.
    if (stage != VK_SHADER_STAGE_VERTEX_BIT &&
        stage != VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT &&
        stage != VK_SHADER_STAGE_GEOMETRY_BIT)
        return;
    if (words.size() < 5 || words[0] != SpvMagic) return;

    uint32_t glsl_set_id = 0;
    uint32_t f32_type_id = 0;
    size_t insert_pos = 0;
    std::unordered_set<uint32_t> already_nc;
    std::vector<uint32_t> need_nc;
    size_t i = 5;
    while (i < words.size()) {
        const uint32_t wc = words[i] >> 16;
        const uint16_t op = static_cast<uint16_t>(words[i] & 0xffffu);
        if (!wc || i + wc > words.size()) break;
        if (!insert_pos && ((op >= 19 && op <= 53) || op == OpVariable || op == OpFunction))
            insert_pos = i;
        if (op == OpExtInstImport && wc >= 6 &&
            words[i + 2] == 0x4c534c47u &&
            words[i + 3] == 0x6474732eu &&
            words[i + 4] == 0x3035342eu) {
            glsl_set_id = words[i + 1];
        } else if (op == OpDecorate && wc >= 3 && words[i + 2] == DecNoContraction) {
            already_nc.insert(words[i + 1]);
        } else if (op == OpTypeFloat && wc == 3 && words[i + 2] == 32u && !f32_type_id) {
            f32_type_id = words[i + 1];
        } else if (f32_type_id && wc == 5 && words[i + 1] == f32_type_id &&
                   (op == OpFAdd || op == OpFSub || op == OpFMul)) {
            const uint32_t res_id = words[i + 2];
            if (!already_nc.contains(res_id)) need_nc.push_back(res_id);
        } else if (f32_type_id && glsl_set_id && op == OpExtInst && wc == 8 &&
                   words[i + 1] == f32_type_id && words[i + 3] == glsl_set_id &&
                   words[i + 4] == 50u) { // GLSL.std.450 Fma
            const uint32_t res_id = words[i + 2];
            if (!already_nc.contains(res_id)) need_nc.push_back(res_id);
        }
        i += wc;
    }
    if (!insert_pos || need_nc.empty()) return;

    std::vector<uint32_t> out;
    out.reserve(words.size() + need_nc.size() * 3);
    out.insert(out.end(), words.begin(), words.begin() + static_cast<ptrdiff_t>(insert_pos));
    for (uint32_t id : need_nc) {
        out.push_back((3u << 16) | OpDecorate);
        out.push_back(id);
        out.push_back(DecNoContraction);
    }
    out.insert(out.end(), words.begin() + static_cast<ptrdiff_t>(insert_pos), words.end());
    words.swap(out);
}

void patch_spirv_maxwell_nan(std::vector<uint32_t> &words, VkShaderStageFlagBits stage) {
    // Match Switch (Maxwell) floating-point NaN/Inf semantics on Vulkan GPUs without the massive
    // ALU overhead of guarding every scalar OpFMul:
    // 1. FMNMX returns the non-NaN operand (IEEE NMin/NMax/NClamp), zero extra cost.
    // 2. Guard NaN/Inf generators (OpFDiv, Pow, Exp2, Log2, Sqrt, InverseSqrt) in fragment shaders:
    //    replace NaN -> 0.0 and clamp +-Inf -> +-1e20f (preserving +Inf > 1.0 for min/clamp instead
    //    of turning grazing 1/0 or rsqrt(0) highlights black, while ensuring 0 * 1e20f == 0).
    // 3. Sanitize all fragment Output stores (NaN -> 0.0, clamp to finite FP16 range [-65504, 65504])
    //    so HDR targets (R11G11B10F / RGBA16F) never poison bloom/TAA with NaN or Inf.
    if (words.size() < 5 || words[0] != SpvMagic) return;
    uint32_t glsl_set_id = 0;
    uint32_t f32_type_id = 0;
    uint32_t bool_type_id = 0;
    size_t f32_insert_pos = 0;
    bool has_nan_source = false;
    std::unordered_map<uint32_t, uint32_t> ptr_pointee; // ptr_type_id -> pointee_type_id
    std::unordered_set<uint32_t> f32_out_ptrs;          // pointer IDs to scalar float32 StorageOutput
    std::unordered_set<uint32_t> out_vars;              // StorageOutput variable IDs (any type)

    size_t i = 5;
    while (i < words.size()) {
        const uint32_t wc = words[i] >> 16;
        const uint16_t op = static_cast<uint16_t>(words[i] & 0xffffu);
        if (!wc || i + wc > words.size()) break;
        if (op == OpExtInstImport && wc >= 6 &&
            words[i + 2] == 0x4c534c47u && // "GLSL"
            words[i + 3] == 0x6474732eu && // ".std"
            words[i + 4] == 0x3035342eu) { // ".450"
            glsl_set_id = words[i + 1];
        } else if (op == OpTypeBool && wc == 2 && !bool_type_id) {
            bool_type_id = words[i + 1];
        } else if (op == OpTypeFloat && wc == 3 && words[i + 2] == 32u && !f32_type_id) {
            f32_type_id = words[i + 1];
            f32_insert_pos = i + wc;
        } else if (op == OpTypePointer && wc == 4 && words[i + 2] == StorageOutput) {
            ptr_pointee[words[i + 1]] = words[i + 3];
        } else if (op == OpVariable && wc >= 4 && words[i + 3] == StorageOutput) {
            out_vars.insert(words[i + 2]);
            if (f32_type_id) {
                const auto pit = ptr_pointee.find(words[i + 1]);
                if (pit != ptr_pointee.end() && pit->second == f32_type_id)
                    f32_out_ptrs.insert(words[i + 2]);
            }
        } else if ((op == OpAccessChain || op == OpInBoundsAccessChain) && wc >= 5 && f32_type_id) {
            if (out_vars.contains(words[i + 3])) {
                const auto pit = ptr_pointee.find(words[i + 1]);
                if (pit != ptr_pointee.end() && pit->second == f32_type_id)
                    f32_out_ptrs.insert(words[i + 2]);
            }
        } else if (op == OpExtInst && glsl_set_id && wc >= 5 && words[i + 3] == glsl_set_id) {
            uint32_t &inst = words[i + 4];
            if (inst == 37u) inst = 79u;      // FMin -> NMin
            else if (inst == 40u) inst = 80u; // FMax -> NMax
            else if (inst == 43u) inst = 81u; // FClamp -> NClamp
            else if (inst == 26u || inst == 29u || inst == 30u || inst == 31u || inst == 32u)
                has_nan_source = true; // Pow, Exp2, Log2, Sqrt, InverseSqrt
        } else if (op == OpFDiv) {
            has_nan_source = true;
        }
        i += wc;
    }
    if (stage != VK_SHADER_STAGE_FRAGMENT_BIT || std::getenv("DM_PC_NO_FMUL_GUARD") ||
        (!has_nan_source && f32_out_ptrs.empty()) || !f32_type_id || !bool_type_id)
        return;

    uint32_t next_id = words[3];
    const uint32_t zero_id = next_id++;
    const uint32_t big_pos_id = next_id++;
    const uint32_t big_neg_id = next_id++;
    const uint32_t out_pos_id = next_id++;
    const uint32_t out_neg_id = next_id++;
    std::vector<uint32_t> out;
    out.reserve(words.size() + words.size() / 8);
    out.insert(out.end(), words.begin(), words.begin() + 5);

    auto emit_sanitize = [&](uint32_t raw_id, uint32_t dst_id, uint32_t lo_id, uint32_t hi_id) {
        const uint32_t nan_id = next_id++;
        const uint32_t nonan_id = glsl_set_id ? next_id++ : dst_id;
        // nan_id = (raw != raw) (true iff NaN)
        out.push_back((5u << 16) | OpFUnordNotEqual);
        out.push_back(bool_type_id);
        out.push_back(nan_id);
        out.push_back(raw_id);
        out.push_back(raw_id);
        // nonan_id = nan_id ? 0.0f : raw_id
        out.push_back((6u << 16) | OpSelect);
        out.push_back(f32_type_id);
        out.push_back(nonan_id);
        out.push_back(nan_id);
        out.push_back(zero_id);
        out.push_back(raw_id);
        if (glsl_set_id) {
            // dst_id = NClamp(nonan_id, lo_id, hi_id) — preserves +-Inf sign as finite bound
            out.push_back((8u << 16) | OpExtInst);
            out.push_back(f32_type_id);
            out.push_back(dst_id);
            out.push_back(glsl_set_id);
            out.push_back(81u); // GLSL.std.450 NClamp
            out.push_back(nonan_id);
            out.push_back(lo_id);
            out.push_back(hi_id);
        }
    };

    i = 5;
    while (i < words.size()) {
        const uint32_t wc = words[i] >> 16;
        const uint16_t op = static_cast<uint16_t>(words[i] & 0xffffu);
        if (!wc || i + wc > words.size()) break;

        const bool is_fdiv = (op == OpFDiv && wc == 5 && words[i + 1] == f32_type_id);
        const bool is_nan_ext = (op == OpExtInst && glsl_set_id && wc >= 6 &&
                                 words[i + 1] == f32_type_id && words[i + 3] == glsl_set_id &&
                                 (words[i + 4] == 26u || words[i + 4] == 29u ||
                                  words[i + 4] == 30u || words[i + 4] == 31u ||
                                  words[i + 4] == 32u));
        if (is_fdiv || is_nan_ext) {
            const uint32_t orig_res = words[i + 2];
            const uint32_t raw_id = next_id++;
            out.push_back(words[i]);
            out.push_back(words[i + 1]);
            out.push_back(raw_id);
            for (uint32_t k = 3; k < wc; ++k) out.push_back(words[i + k]);
            emit_sanitize(raw_id, orig_res, big_neg_id, big_pos_id);
        } else if (op == OpStore && wc >= 3 && f32_out_ptrs.contains(words[i + 1])) {
            const uint32_t clean_id = next_id++;
            emit_sanitize(words[i + 2], clean_id, out_neg_id, out_pos_id);
            out.push_back(words[i]);
            out.push_back(words[i + 1]);
            out.push_back(clean_id);
            for (uint32_t k = 3; k < wc; ++k) out.push_back(words[i + k]);
        } else {
            out.insert(out.end(), words.begin() + i, words.begin() + i + wc);
            if (i + wc == f32_insert_pos) {
                auto emit_f32_const = [&](uint32_t cid, float val) {
                    uint32_t bits = 0;
                    std::memcpy(&bits, &val, 4);
                    out.push_back((4u << 16) | OpConstant);
                    out.push_back(f32_type_id);
                    out.push_back(cid);
                    out.push_back(bits);
                };
                emit_f32_const(zero_id, 0.0f);
                emit_f32_const(big_pos_id, 1.0e20f);
                emit_f32_const(big_neg_id, -1.0e20f);
                emit_f32_const(out_pos_id, 65504.0f);
                emit_f32_const(out_neg_id, -65504.0f);
            }
        }
        i += wc;
    }
    out[3] = next_id;
    words.swap(out);
}

void remap_spirv_set0_bindings(std::vector<uint32_t> &words, uint32_t offset) {
    if (!offset || words.size() < 5 || words[0] != SpvMagic) return;
    std::unordered_map<uint32_t, uint32_t> set_of;
    size_t i = 5;
    while (i < words.size()) {
        const uint32_t wc = words[i] >> 16;
        const uint16_t op = static_cast<uint16_t>(words[i] & 0xffffu);
        if (!wc || i + wc > words.size()) break;
        if (op == OpDecorate && wc >= 4 && words[i + 2] == DecDescriptorSet)
            set_of[words[i + 1]] = words[i + 3];
        i += wc;
    }
    i = 5;
    while (i < words.size()) {
        const uint32_t wc = words[i] >> 16;
        const uint16_t op = static_cast<uint16_t>(words[i] & 0xffffu);
        if (!wc || i + wc > words.size()) break;
        if (op == OpDecorate && wc >= 4 && words[i + 2] == DecBinding) {
            const uint32_t target = words[i + 1];
            const auto it = set_of.find(target);
            if (it == set_of.end() || it->second == 0u)
                words[i + 3] += offset;
        }
        i += wc;
    }
}

// Maxwell fragment registers carry raw bits. The translator exports them as float,
// so a Vulkan integer attachment needs an integer output of the same bit pattern.
void trim_unused_float64(std::vector<uint32_t> &words) {
    size_t capability = 0;
    for (size_t i = 5; i < words.size();) {
        const uint32_t count = words[i] >> 16;
        const auto op = static_cast<uint16_t>(words[i]);
        if (!count || i + count > words.size()) return;
        if (op == OpCapability && count == 2 && words[i + 1] == CapabilityFloat64) capability = i;
        if (op == OpTypeFloat && count == 3 && words[i + 2] == 64) return;
        i += count;
    }
    // The exporter declares Float64 when its translation target supports it, even on shaders with no doubles.
    if (capability) words.erase(words.begin() + capability, words.begin() + capability + 2);
}

void trim_unused_cull_distance(std::vector<uint32_t> &words) {
    // The NVN translator emits a four-member per-vertex block with eight clip
    // distances and one cull distance. Vulkan counts the declared array sizes,
    // even when the shader never accesses the members. The NVN translator
    // never uses CullDistance. Leave ClipDistance available to existing
    // shaders and drop only the unused trailing member.
    std::unordered_set<uint32_t> clip_blocks;
    std::unordered_set<uint32_t> cull_blocks;
    std::unordered_set<uint32_t> trimmed;
    for (size_t i = 5; i < words.size();) {
        const uint32_t count = words[i] >> 16;
        const auto op = static_cast<uint16_t>(words[i]);
        if (!count || i + count > words.size()) return;
        if (op == OpFunction) break;
        if (op == OpCapability && count == 2) {
            if (words[i + 1] == CapabilityCullDistance) return;
        } else if (op == OpMemberDecorate && count == 5 && words[i + 3] == DecBuiltIn) {
            if (words[i + 2] == 2 && words[i + 4] == BuiltInClipDistance)
                clip_blocks.insert(words[i + 1]);
            if (words[i + 2] == 3 && words[i + 4] == BuiltInCullDistance)
                cull_blocks.insert(words[i + 1]);
        } else if (op == OpTypeStruct && count == 6 &&
                   clip_blocks.contains(words[i + 1]) && cull_blocks.contains(words[i + 1])) {
            trimmed.insert(words[i + 1]);
        }
        i += count;
    }
    if (trimmed.empty()) return;

    size_t out = 5;
    for (size_t i = 5; i < words.size();) {
        const uint32_t count = words[i] >> 16;
        const auto op = static_cast<uint16_t>(words[i]);
        if (op == OpFunction) {
            std::memmove(words.data() + out, words.data() + i, (words.size() - i) * sizeof(uint32_t));
            out += words.size() - i;
            break;
        } else if (op == OpTypeStruct && count == 6 && trimmed.contains(words[i + 1])) {
            constexpr uint32_t kept = 5;
            words[out++] = (kept << 16) | OpTypeStruct;
            for (uint32_t n = 1; n < kept; ++n) words[out++] = words[i + n];
        } else if (!((op == OpMemberDecorate || op == OpMemberName) && count >= 4 &&
                     trimmed.contains(words[i + 1]) && words[i + 2] == 3)) {
            for (uint32_t n = 0; n < count; ++n) words[out++] = words[i + n];
        }
        i += count;
    }
    words.resize(out);
}

std::vector<uint32_t> type_fragment_outputs(std::span<const uint32_t> words, uint32_t targets) {
    struct Type { uint16_t op; uint32_t first, second; };
    std::unordered_map<uint32_t, Type> types;
    std::unordered_map<uint32_t, uint32_t> locations;
    for (size_t i = 5; i < words.size();) {
        const uint32_t n = words[i] >> 16;
        const auto op = static_cast<uint16_t>(words[i]);
        if (!n || i + n > words.size()) return {};
        if ((op == OpTypePointer || op == OpTypeVector || op == OpTypeInt) && n == 4)
            types.emplace(words[i + 1], Type{op, words[i + 2], words[i + 3]});
        else if (op == OpTypeFloat && n == 3)
            types.emplace(words[i + 1], Type{op, words[i + 2], 0});
        else if (op == OpDecorate && n == 4 && words[i + 2] == DecLocation && words[i + 3] < 8)
            locations.emplace(words[i + 1], words[i + 3]);
        i += n;
    }

    uint32_t next_id = words[3];
    std::vector<uint32_t> declarations, variables;
    auto type_id = [&](uint16_t op, uint32_t first, uint32_t second) {
        for (const auto &[id, type] : types)
            if (type.op == op && type.first == first && type.second == second) return id;
        const uint32_t id = next_id++;
        types.emplace(id, Type{op, first, second});
        declarations.insert(declarations.end(), {(4u << 16) | op, id, first, second});
        return id;
    };
    struct OutputPointer { uint32_t signedness, value_type; };
    std::unordered_map<uint32_t, OutputPointer> outputs;
    std::vector<uint32_t> result(words.begin(), words.begin() + 5);
    result.reserve(words.size());
    bool in_functions = false;
    for (size_t i = 5; i < words.size();) {
        const uint32_t n = words[i] >> 16;
        const auto op = static_cast<uint16_t>(words[i]);
        auto ins = words.subspan(i, n);
        i += n;
        if (op == OpVariable && n == 4 && ins[3] == StorageOutput) {
            const auto location = locations.find(ins[2]);
            const auto pointer = types.find(ins[1]);
            if (location != locations.end() && pointer != types.end()) {
                const uint32_t target = (targets >> (2 * location->second)) & 3u;
                const auto value_it = types.find(pointer->second.second);
                if (value_it == types.end()) {
                    result.insert(result.end(), ins.begin(), ins.end());
                    continue;
                }
                const auto &value = value_it->second;
                const uint32_t components = value.op == OpTypeVector ? value.second : 1u;
                const auto scalar = value.op == OpTypeVector ? types.find(value.first) : value_it;
                if (target && scalar != types.end() && scalar->second.op == OpTypeFloat && scalar->second.first == 32) {
                    const auto integer = type_id(OpTypeInt, 32, target - 1);
                    const auto output = components == 1 ? integer : type_id(OpTypeVector, integer, components);
                    outputs.emplace(ins[2], OutputPointer{target - 1, output});
                    const auto ptr = type_id(OpTypePointer, StorageOutput, output);
                    variables.insert(variables.end(), {ins[0], ptr, ins[2], ins[3]});
                    continue;
                }
            }
        }
        if (op == OpFunction && !in_functions) {
            if (outputs.empty()) return {};
            for (const auto &[id, output] : outputs)
                type_id(OpTypePointer, StorageOutput, type_id(OpTypeInt, 32, output.signedness));
            result.insert(result.end(), declarations.begin(), declarations.end());
            result.insert(result.end(), variables.begin(), variables.end());
            in_functions = true;
        }
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && n == 5) {
            if (const auto parent = outputs.find(ins[3]); parent != outputs.end()) {
                const auto element = type_id(OpTypeInt, 32, parent->second.signedness);
                outputs.emplace(ins[2], OutputPointer{parent->second.signedness, element});
                result.insert(result.end(), {ins[0], type_id(OpTypePointer, StorageOutput, element), ins[2], ins[3], ins[4]});
                continue;
            }
        } else if (op == OpStore && n >= 3) {
            if (const auto output = outputs.find(ins[1]); output != outputs.end()) {
                const uint32_t integer = next_id++;
                result.insert(result.end(), {(4u << 16) | OpBitcast, output->second.value_type, integer, ins[2], ins[0], ins[1], integer});
                result.insert(result.end(), ins.begin() + 3, ins.end());
                continue;
            }
        } else if (op == OpLoad && n >= 4) {
            if (const auto output = outputs.find(ins[3]); output != outputs.end()) {
                const uint32_t integer = next_id++;
                result.insert(result.end(), {ins[0], output->second.value_type, integer, ins[3]});
                result.insert(result.end(), ins.begin() + 4, ins.end());
                result.insert(result.end(), {(4u << 16) | OpBitcast, ins[1], ins[2], integer});
                continue;
            }
        }
        result.insert(result.end(), ins.begin(), ins.end());
    }
    result[3] = next_id;
    return result;
}

// Minimal, strict JSON scanner for dmsh_xlate's flat array-of-objects sections
// ("cbufs", "sbufs", "textures", "images").
class MiniJson {
public:
    explicit MiniJson(std::string_view text) : s_(text) {}

    bool find_array(std::string_view key, size_t &arr_start, size_t &arr_end) const {
        const std::string needle = "\"" + std::string(key) + "\"";
        size_t pos = s_.find(needle);
        while (pos != std::string_view::npos) {
            size_t i = pos + needle.size();
            while (i < s_.size() && std::isspace(static_cast<unsigned char>(s_[i]))) ++i;
            if (i < s_.size() && s_[i] == ':') {
                ++i;
                while (i < s_.size() && std::isspace(static_cast<unsigned char>(s_[i]))) ++i;
                if (i < s_.size() && s_[i] == '[') {
                    int depth = 0;
                    bool in_str = false;
                    for (size_t j = i; j < s_.size(); ++j) {
                        const char c = s_[j];
                        if (c == '"' && (j == 0 || s_[j - 1] != '\\')) in_str = !in_str;
                        if (in_str) continue;
                        if (c == '[') ++depth;
                        else if (c == ']' && --depth == 0) {
                            arr_start = i + 1;
                            arr_end = j;
                            return true;
                        }
                    }
                }
            }
            pos = s_.find(needle, pos + 1);
        }
        return false;
    }

    template<typename Fn>
    void for_each_object(std::string_view array_key, Fn &&fn) const {
        size_t start = 0, end = 0;
        if (!find_array(array_key, start, end)) return;
        size_t i = start;
        while (i < end) {
            while (i < end && s_[i] != '{') ++i;
            if (i >= end) break;
            int depth = 0;
            bool in_str = false;
            size_t j = i;
            for (; j < end; ++j) {
                const char c = s_[j];
                if (c == '"' && (j == 0 || s_[j - 1] != '\\')) in_str = !in_str;
                if (in_str) continue;
                if (c == '{') ++depth;
                else if (c == '}' && --depth == 0) break;
            }
            if (j < end) fn(s_.substr(i, j - i + 1));
            i = j + 1;
        }
    }

    static bool get_int(std::string_view obj, std::string_view key, int64_t &out) {
        const std::string needle = "\"" + std::string(key) + "\"";
        const size_t pos = obj.find(needle);
        if (pos == std::string_view::npos) return false;
        size_t i = pos + needle.size();
        while (i < obj.size() && (std::isspace(static_cast<unsigned char>(obj[i])) || obj[i] == ':')) ++i;
        size_t j = i;
        if (j < obj.size() && obj[j] == '-') ++j;
        while (j < obj.size() && std::isdigit(static_cast<unsigned char>(obj[j]))) ++j;
        if (j == i) return false;
        const auto res = std::from_chars(obj.data() + i, obj.data() + j, out);
        return res.ec == std::errc{};
    }

    static bool get_bool(std::string_view obj, std::string_view key, bool &out) {
        const std::string needle = "\"" + std::string(key) + "\"";
        const size_t pos = obj.find(needle);
        if (pos == std::string_view::npos) return false;
        size_t i = pos + needle.size();
        while (i < obj.size() && (std::isspace(static_cast<unsigned char>(obj[i])) || obj[i] == ':')) ++i;
        if (obj.substr(i).starts_with("true")) { out = true; return true; }
        if (obj.substr(i).starts_with("false")) { out = false; return true; }
        return false;
    }

private:
    std::string_view s_;
};

ReflectedBinding *find_binding(std::vector<ReflectedBinding> &list, uint32_t binding) {
    for (auto &b : list)
        if (b.set == 0 && b.binding == binding) return &b;
    return nullptr;
}

} // namespace

std::vector<ReflectedBinding> reflect_spirv_bindings(std::span<const uint32_t> words,
                                                     VkShaderStageFlagBits stage,
                                                     uint32_t *vertex_locations) {
    std::vector<ReflectedBinding> out;
    if (words.size() < 5 || words[0] != SpvMagic) return out;

    struct PtrInfo { uint32_t storage = 0, pointee = 0; };
    struct ArrInfo { uint32_t elem = 0, len_id = 0; };
    struct ImgInfo { uint32_t dim = 0, arrayed = 0, sampled = 0; };
    struct VarInfo { uint32_t type_id = 0, storage = 0; };

    std::unordered_map<uint32_t, uint32_t> set_of, binding_of, const_u32;
    std::unordered_map<uint32_t, bool> is_buffer_block, is_sampler;
    std::unordered_map<uint32_t, uint32_t> sampled_image_of;
    std::unordered_map<uint32_t, ImgInfo> images;
    std::unordered_map<uint32_t, ArrInfo> arrays;
    std::unordered_map<uint32_t, PtrInfo> pointers;
    std::unordered_map<uint32_t, VarInfo> vars;
    std::unordered_map<uint32_t, uint32_t> locations;
    std::unordered_set<uint32_t> builtins, single_location_types;

    size_t i = 5;
    while (i < words.size()) {
        const uint32_t wc = words[i] >> 16;
        const uint16_t op = static_cast<uint16_t>(words[i] & 0xffffu);
        if (!wc || i + wc > words.size()) break;

        if (op == OpDecorate && wc >= 3) {
            const uint32_t target = words[i + 1];
            const uint32_t dec = words[i + 2];
            if (dec == DecBinding && wc >= 4) binding_of[target] = words[i + 3];
            else if (dec == DecDescriptorSet && wc >= 4) set_of[target] = words[i + 3];
            else if (dec == DecBufferBlock) is_buffer_block[target] = true;
            else if (dec == DecBlock) (void)target;
            else if (vertex_locations && dec == DecLocation && wc >= 4) locations[target] = words[i + 3];
            else if (vertex_locations && dec == DecBuiltIn) builtins.insert(target);
        } else if (op == OpTypeImage && wc >= 9) {
            images[words[i + 1]] = {words[i + 3], words[i + 5], words[i + 7]};
        } else if (op == OpTypeSampler && wc >= 2) {
            is_sampler[words[i + 1]] = true;
        } else if (op == OpTypeSampledImage && wc >= 3) {
            sampled_image_of[words[i + 1]] = words[i + 2];
        } else if (op == OpTypeArray && wc >= 4) {
            arrays[words[i + 1]] = {words[i + 2], words[i + 3]};
        } else if (op == OpTypePointer && wc >= 4) {
            pointers[words[i + 1]] = {words[i + 2], words[i + 3]};
        } else if (op == OpConstant && wc >= 4) {
            const_u32[words[i + 2]] = words[i + 3];
        } else if (op == OpVariable && wc >= 4) {
            vars[words[i + 2]] = {words[i + 1], words[i + 3]};
        } else if (vertex_locations) {
            if ((op == OpTypeInt || op == OpTypeFloat) && wc >= 3 && words[i + 2] <= 32)
                single_location_types.insert(words[i + 1]);
            else if (op == OpTypeVector && wc >= 4 && words[i + 3] <= 4 &&
                     single_location_types.contains(words[i + 2]))
                single_location_types.insert(words[i + 1]);
        }
        i += wc;
    }

    if (vertex_locations && i == words.size()) {
        uint32_t mask = 0;
        for (const auto &[id, var] : vars) {
            if (var.storage != StorageInput || builtins.contains(id)) continue;
            const auto loc = locations.find(id);
            const auto ptr = pointers.find(var.type_id);
            if (loc == locations.end() || loc->second >= 32 || ptr == pointers.end() ||
                !single_location_types.contains(ptr->second.pointee)) {
                // Keep the full description for blocks or wide inputs that can span locations.
                mask = UINT32_MAX;
                break;
            }
            mask |= 1u << loc->second;
        }
        *vertex_locations = mask;
    }

    for (const auto &[var_id, var] : vars) {
        const auto bind_it = binding_of.find(var_id);
        if (bind_it == binding_of.end()) continue;
        const auto ptr_it = pointers.find(var.type_id);
        if (ptr_it == pointers.end()) continue;

        uint32_t base_type = ptr_it->second.pointee;
        uint32_t count = 1;
        if (const auto arr_it = arrays.find(base_type); arr_it != arrays.end()) {
            base_type = arr_it->second.elem;
            if (const auto len_it = const_u32.find(arr_it->second.len_id); len_it != const_u32.end() && len_it->second)
                count = len_it->second;
        }

        auto img_to_view_type = [](const ImgInfo &im) -> VkImageViewType {
            switch (im.dim) {
            case 0: return im.arrayed ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
            case 1: return im.arrayed ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
            case 2: return VK_IMAGE_VIEW_TYPE_3D;
            case 3: return im.arrayed ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
            default: return VK_IMAGE_VIEW_TYPE_MAX_ENUM;
            }
        };

        VkDescriptorType dtype = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        VkImageViewType vtype = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
        if (var.storage == StorageStorageBuffer) {
            dtype = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        } else if (var.storage == StorageUniform) {
            dtype = is_buffer_block[base_type] ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        } else if (var.storage == StorageUniformConstant) {
            if (const auto si_it = sampled_image_of.find(base_type); si_it != sampled_image_of.end()) {
                dtype = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                if (const auto img_it = images.find(si_it->second); img_it != images.end())
                    vtype = img_to_view_type(img_it->second);
            } else if (is_sampler[base_type]) {
                dtype = VK_DESCRIPTOR_TYPE_SAMPLER;
            } else if (const auto img_it = images.find(base_type); img_it != images.end()) {
                const bool is_buffer = img_it->second.dim == 5;
                vtype = img_to_view_type(img_it->second);
                if (img_it->second.sampled == 2)
                    dtype = is_buffer ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                else
                    dtype = is_buffer ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            } else {
                continue;
            }
        } else {
            continue;
        }

        const uint32_t set = set_of.contains(var_id) ? set_of[var_id] : 0u;
        ReflectedBinding rb{};
        rb.set = set;
        rb.binding = bind_it->second;
        rb.type = dtype;
        rb.count = count;
        rb.stages = static_cast<VkShaderStageFlags>(stage);
        rb.slot = static_cast<int32_t>(rb.binding);
        rb.view_type = vtype;
        out.push_back(rb);
    }

    std::sort(out.begin(), out.end(), [](const ReflectedBinding &a, const ReflectedBinding &b) {
        return a.set != b.set ? a.set < b.set : a.binding < b.binding;
    });
    return out;
}

void apply_res_json(std::string_view json, VkShaderStageFlagBits stage,
                    std::vector<ReflectedBinding> &bindings) {
    if (json.empty()) return;
    MiniJson parser(json);

    parser.for_each_object("cbufs", [&](std::string_view obj) {
        int64_t b = -1, slot = -1;
        if (!MiniJson::get_int(obj, "binding", b) || b < 0) return;
        MiniJson::get_int(obj, "slot", slot);
        auto *rb = find_binding(bindings, static_cast<uint32_t>(b));
        if (!rb) return;
        if (slot == 0) {
            rb->kind = BindingKind::CbufDriver0;
            rb->slot = 0;
        } else if (slot == 1) {
            rb->kind = BindingKind::CbufDriver1;
            rb->slot = 1;
        } else if (slot == 2) {
            rb->kind = BindingKind::CbufDriver2;
            rb->slot = 2;
        } else if (slot >= 3 && slot < 3 + 16) {
            rb->kind = BindingKind::CbufGame;
            rb->slot = static_cast<int32_t>(slot - 3);
        } else if (slot == DMSH_CBSIZE_BANK) {
            rb->kind = BindingKind::CbufSizes;
            rb->slot = static_cast<int32_t>(slot);
        } else if (slot == DMSH_TBIAS_BANK) {
            rb->kind = BindingKind::CbufTbias;
            rb->slot = static_cast<int32_t>(slot);
        } else if (slot == DMSH_SBLEN_BANK) {
            rb->kind = BindingKind::CbufSblen;
            rb->slot = static_cast<int32_t>(slot);
        } else {
            rb->kind = BindingKind::CbufSupport;
            rb->slot = static_cast<int32_t>(slot);
        }
    });

    // Ryujinx's SpirvGenerator always puts SupportBuffer at set=0, binding=0 without
    // listing it in dmsh_xlate's "cbufs" array (which starts assigning bindings at 1).
    for (auto &rb : bindings) {
        if (rb.set == 0 && rb.binding == 0 &&
            rb.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
            rb.kind == BindingKind::Auto) {
            rb.kind = BindingKind::CbufSupport;
            rb.slot = 0;
        }
    }

    const uint32_t ssbo_base = c0_ssbo_base_for_stage(stage);
    parser.for_each_object("sbufs", [&](std::string_view obj) {
        int64_t b = -1, slot = 0, cb_slot = 0, cb_off = 0;
        if (!MiniJson::get_int(obj, "binding", b) || b < 0) return;
        MiniJson::get_int(obj, "slot", slot);
        MiniJson::get_int(obj, "cb_slot", cb_slot);
        MiniJson::get_int(obj, "cb_offset", cb_off);
        auto *rb = find_binding(bindings, static_cast<uint32_t>(b));
        if (!rb) return;
        if (cb_slot >= 3) {
            rb->kind = BindingKind::SbufBindlessUbo;
            rb->slot = static_cast<int32_t>(cb_slot - 3);
            rb->byte_offset = static_cast<uint32_t>(cb_off * 4);
        } else {
            const int64_t off_bytes = cb_off * 4;
            if (stage == VK_SHADER_STAGE_COMPUTE_BIT &&
                off_bytes >= static_cast<int64_t>(DMSH_C0_CS_UBO) &&
                off_bytes < static_cast<int64_t>(DMSH_C0_CS_UBO + DMSH_C0_CS_UBO_SLOTS * DMSH_C0_ROW)) {
                rb->kind = BindingKind::SbufCsUbo;
                rb->slot = static_cast<int32_t>((off_bytes - DMSH_C0_CS_UBO) / DMSH_C0_ROW);
            } else {
                rb->kind = BindingKind::SbufSlot;
                if (off_bytes >= static_cast<int64_t>(ssbo_base) &&
                    off_bytes < static_cast<int64_t>(ssbo_base + DMSH_C0_SSBO_SLOTS * DMSH_C0_ROW)) {
                    rb->slot = static_cast<int32_t>((off_bytes - ssbo_base) / DMSH_C0_ROW);
                } else {
                    rb->slot = static_cast<int32_t>(slot);
                }
            }
        }
    });

    auto parse_tex_like = [&](std::string_view section, bool is_image) {
        parser.for_each_object(section, [&](std::string_view obj) {
            int64_t b = -1, cbuf_slot = -1, handle = 0;
            if (!MiniJson::get_int(obj, "binding", b) || b < 0) return;
            MiniJson::get_int(obj, "cbuf_slot", cbuf_slot);
            MiniJson::get_int(obj, "handle", handle);
            auto *rb = find_binding(bindings, static_cast<uint32_t>(b));
            if (!rb) return;

            // Decode Ryujinx TextureHandle::UnpackSlots and UnpackOffsets.
            const uint32_t uhandle = static_cast<uint32_t>(handle);
            const uint32_t off0 = (uhandle & 0x3fffu) * 4u;
            const uint32_t off1 = ((uhandle >> 14) & 0x3fffu) * 4u;
            const uint8_t htype = static_cast<uint8_t>(uhandle >> 28);
            int32_t tex_cb = 2, samp_cb = 2;
            if (cbuf_slot >= 0) {
                const uint32_t uslot = static_cast<uint32_t>(cbuf_slot);
                tex_cb = static_cast<int32_t>(uslot & 0xffffu);
                const uint32_t hi = uslot >> 16;
                samp_cb = hi ? static_cast<int32_t>(hi - 1) : tex_cb;
            }

            rb->handle_type = htype;
            rb->byte_offset = off0;
            rb->sampler_offset = off1;
            rb->sampler_cbuf = samp_cb;

            if (is_image) {
                if (tex_cb == 2 && off0 >= DMSH_C2_IMG && off0 < DMSH_C2_IMG + DMSH_C2_IMG_SLOTS * DMSH_C2_ROW) {
                    rb->kind = BindingKind::ImageSlot;
                    rb->slot = static_cast<int32_t>((off0 - DMSH_C2_IMG) / DMSH_C2_ROW);
                } else if (tex_cb >= 3) {
                    rb->kind = BindingKind::ImageBindless;
                    rb->slot = tex_cb - 3;
                }
                return;
            }

            if (tex_cb == 2) {
                if (off0 >= DMSH_C2_TEX && off0 < DMSH_C2_TEX + DMSH_C2_TEX_SLOTS * DMSH_C2_ROW) {
                    rb->kind = BindingKind::TextureCombined;
                    rb->slot = static_cast<int32_t>((off0 - DMSH_C2_TEX) / DMSH_C2_ROW);
                } else if (off0 >= DMSH_C2_SEPTEX && off0 < DMSH_C2_SEPTEX + DMSH_C2_SEP_SLOTS * DMSH_C2_ROW) {
                    rb->kind = BindingKind::TextureSeparate;
                    rb->slot = static_cast<int32_t>(DMSH_SEPTEX_SLOT0 + (off0 - DMSH_C2_SEPTEX) / DMSH_C2_ROW);
                    if (samp_cb == 2 && off1 >= DMSH_C2_SAMP && off1 < DMSH_C2_SAMP + DMSH_C2_SEP_SLOTS * DMSH_C2_ROW)
                        rb->sampler_slot = static_cast<int32_t>((off1 - DMSH_C2_SAMP) / DMSH_C2_ROW);
                }
            } else if (tex_cb >= 3) {
                rb->kind = BindingKind::TextureBindless;
                rb->slot = tex_cb - 3;
            }
        });
    };
    parse_tex_like("textures", false);
    parse_tex_like("images", true);
}

ShaderLibrary::~ShaderLibrary() { destroy(); }

uint32_t ShaderLibrary::find_host_mem_type(uint32_t bits) const {
    VkPhysicalDeviceMemoryProperties props{};
    vkGetPhysicalDeviceMemoryProperties(gpu_, &props);
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < props.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want) return i;
    throw std::runtime_error("No host-visible Vulkan memory type for c1 buffer");
}

void ShaderLibrary::init(VkPhysicalDevice gpu, VkDevice device, const std::filesystem::path &shader_dir,
                         const std::filesystem::path &pipeline_cache_path,
                         bool supports_push_descriptor, uint32_t max_push_descriptors,
                         uint32_t max_dynamic_ubos) {
    destroy();
    gpu_ = gpu;
    device_ = device;
    supports_push_descriptor_ = supports_push_descriptor;
    max_push_descriptors_ = max_push_descriptors;
    max_dynamic_ubos_ = max_dynamic_ubos;
    shader_dir_ = shader_dir;
    cache_path_ = pipeline_cache_path;

    std::vector<uint8_t> initial_cache;
    if (!cache_path_.empty()) {
        std::ifstream file(cache_path_, std::ios::binary | std::ios::ate);
        const auto len = file.tellg();
        if (len >= static_cast<std::streamoff>(sizeof(VkPipelineCacheHeaderVersionOne))) {
            file.seekg(0);
            VkPipelineCacheHeaderVersionOne header{};
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(gpu_, &props);
            if (file.read(reinterpret_cast<char *>(&header), sizeof header) &&
                header.headerSize == sizeof header && header.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
                header.vendorID == props.vendorID && header.deviceID == props.deviceID &&
                std::memcmp(header.pipelineCacheUUID, props.pipelineCacheUUID, VK_UUID_SIZE) == 0) {
                initial_cache.resize(static_cast<size_t>(len));
                file.seekg(0);
                if (!file.read(reinterpret_cast<char *>(initial_cache.data()), len)) initial_cache.clear();
            }
        }
    }

    VkPipelineCacheCreateInfo cache_info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    cache_info.initialDataSize = initial_cache.size();
    cache_info.pInitialData = initial_cache.empty() ? nullptr : initial_cache.data();
    if (vkCreatePipelineCache(device_, &cache_info, nullptr, &pipeline_cache_) == VK_SUCCESS) {
        cache_loaded_ = initial_cache.size() > sizeof(VkPipelineCacheHeaderVersionOne);
    } else {
        pipeline_cache_ = VK_NULL_HANDLE;
        if (!initial_cache.empty()) {
            cache_info.initialDataSize = 0;
            cache_info.pInitialData = nullptr;
            if (vkCreatePipelineCache(device_, &cache_info, nullptr, &pipeline_cache_) != VK_SUCCESS)
                pipeline_cache_ = VK_NULL_HANDLE;
        }
    }
    if (!cache_path_.empty())
        std::cerr << "[PC Vulkan] pipeline cache " << (cache_loaded_ ? "loaded " : "cold ")
                  << cache_path_.string() << " (" << (cache_loaded_ ? initial_cache.size() : 0) << " bytes)\n";
}

bool ShaderLibrary::save_pipeline_cache(bool device_lost) const {
    if (device_lost || !device_ || !pipeline_cache_ || cache_path_.empty()) return false;
    size_t bytes = 0;
    std::vector<uint8_t> data;
    VkResult result = VK_INCOMPLETE;
    for (unsigned attempt = 0; attempt < 3 && result == VK_INCOMPLETE; ++attempt) {
        if (vkGetPipelineCacheData(device_, pipeline_cache_, &bytes, nullptr) != VK_SUCCESS || !bytes) return false;
        data.resize(bytes);
        result = vkGetPipelineCacheData(device_, pipeline_cache_, &bytes, data.data());
    }
    if (result != VK_SUCCESS) return false;
    std::error_code ec;
    if (cache_path_.has_parent_path()) std::filesystem::create_directories(cache_path_.parent_path(), ec);
    auto tmp = cache_path_;
    tmp += "." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".tmp";
    std::ofstream out(tmp, std::ios::binary);
    out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(bytes));
    out.close();
    if (out) {
        std::filesystem::rename(tmp, cache_path_, ec);
        if (!ec) return true;
    }
    std::filesystem::remove(tmp, ec);
    return false;
}

bool ShaderLibrary::allocate_c1(VkDeviceSize bytes, VkBuffer &out_buf, VkDeviceSize &out_off, uint8_t *&out_ptr) {
    if (!device_ || !gpu_) return false;
    const VkDeviceSize sz = std::max<VkDeviceSize>((bytes + 255ull) & ~255ull, 256ull);
    if (!c1_slabs_.empty()) {
        auto &slab = c1_slabs_.back();
        if (slab.cursor + sz <= slab.size) {
            out_buf = slab.buffer;
            out_off = slab.cursor;
            out_ptr = slab.mapped + slab.cursor;
            slab.cursor += sz;
            return true;
        }
    }
    constexpr VkDeviceSize kSlabBytes = 2 * 1024 * 1024;
    const VkDeviceSize alloc_sz = std::max<VkDeviceSize>(kSlabBytes, sz);
    C1Slab slab{};
    slab.size = alloc_sz;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = alloc_sz;
    bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device_, &bi, nullptr, &slab.buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, slab.buffer, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = find_host_mem_type(req.memoryTypeBits);
    void *ptr = nullptr;
    if (vkAllocateMemory(device_, &ai, nullptr, &slab.memory) != VK_SUCCESS ||
        vkBindBufferMemory(device_, slab.buffer, slab.memory, 0) != VK_SUCCESS ||
        vkMapMemory(device_, slab.memory, 0, alloc_sz, 0, &ptr) != VK_SUCCESS) {
        if (slab.memory) vkFreeMemory(device_, slab.memory, nullptr);
        if (slab.buffer) vkDestroyBuffer(device_, slab.buffer, nullptr);
        return false;
    }
    slab.mapped = static_cast<uint8_t *>(ptr);
    slab.cursor = sz;
    c1_slabs_.push_back(slab);
    out_buf = slab.buffer;
    out_off = 0;
    out_ptr = slab.mapped;
    return true;
}

void ShaderLibrary::destroy() {
    if (device_) {
        for (const auto &[h, layout] : layouts_) {
            if (layout.update_template) vkDestroyDescriptorUpdateTemplate(device_, layout.update_template, nullptr);
            if (layout.pipeline_layout) vkDestroyPipelineLayout(device_, layout.pipeline_layout, nullptr);
            if (layout.set_layout) vkDestroyDescriptorSetLayout(device_, layout.set_layout, nullptr);
        }
        for (const auto &[k, shader] : shaders_) {
            if (shader.c1_memory) {
                if (shader.c1_buffer) vkDestroyBuffer(device_, shader.c1_buffer, nullptr);
                vkFreeMemory(device_, shader.c1_memory, nullptr);
            }
            if (shader.module) vkDestroyShaderModule(device_, shader.module, nullptr);
            for (const auto &[mask, module] : shader.integer_outputs)
                vkDestroyShaderModule(device_, module, nullptr);
        }
        for (auto &slab : c1_slabs_) {
            if (slab.mapped && slab.memory) vkUnmapMemory(device_, slab.memory);
            if (slab.buffer) vkDestroyBuffer(device_, slab.buffer, nullptr);
            if (slab.memory) vkFreeMemory(device_, slab.memory, nullptr);
        }
        if (pipeline_cache_) vkDestroyPipelineCache(device_, pipeline_cache_, nullptr);
    }
    c1_slabs_.clear();
    layouts_.clear();
    shaders_.clear();
    pipeline_cache_ = VK_NULL_HANDLE;
    cache_loaded_ = false;
    device_ = VK_NULL_HANDLE;
    gpu_ = VK_NULL_HANDLE;
}

const CompiledShader *ShaderLibrary::register_spirv(const std::string &hex_key,
                                                    VkShaderStageFlagBits stage,
                                                    std::span<const uint32_t> words,
                                                    std::string_view res_json,
                                                    std::span<const uint8_t> c1_bytes) {
    if (!device_ || words.size() < 5 || words[0] != SpvMagic) return nullptr;
    // Keep the content-addressed module alive while programs and pipeline jobs reference it.
    if (const auto it = shaders_.find(hex_key); it != shaders_.end())
        return it->second.stage == stage ? &it->second : nullptr;
    const uint32_t bind_offset = stage_binding_offset(stage);
    std::vector<uint32_t> patched(words.begin(), words.end());
    trim_unused_float64(patched);
    if (stage & (VK_SHADER_STAGE_ALL_GRAPHICS & ~VK_SHADER_STAGE_FRAGMENT_BIT))
        trim_unused_cull_distance(patched);
    patch_spirv_vertex_invariance(patched, stage);
    // Keep pre-NaN-clamp fragment words for integer render target variants (type_fragment_outputs),
    // where Maxwell fragment registers carry raw integer bits bitcast to float.
    std::vector<uint32_t> raw_fragment_words;
    if (stage == VK_SHADER_STAGE_FRAGMENT_BIT) {
        raw_fragment_words = patched;
        if (bind_offset != 0) remap_spirv_set0_bindings(raw_fragment_words, bind_offset);
    }
    patch_spirv_maxwell_nan(patched, stage);
    if (bind_offset != 0)
        remap_spirv_set0_bindings(patched, bind_offset);
    std::span<const uint32_t> module_words = patched;

    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = module_words.size() * sizeof(uint32_t);
    info.pCode = module_words.data();
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device_, &info, nullptr, &mod) != VK_SUCCESS) return nullptr;

    CompiledShader compiled{};
    compiled.key = hex_key;
    compiled.module = mod;
    if (stage == VK_SHADER_STAGE_FRAGMENT_BIT) compiled.fragment_words = std::move(raw_fragment_words);
    compiled.stage = stage;
    compiled.bindings = reflect_spirv_bindings(words, stage,
        stage == VK_SHADER_STAGE_VERTEX_BIT ? &compiled.vertex_locations : nullptr);
    if (!res_json.empty()) {
        apply_res_json(res_json, stage, compiled.bindings);
        int64_t fom = 0;
        if (stage == VK_SHADER_STAGE_FRAGMENT_BIT && MiniJson::get_int(res_json, "frag_out_map", fom) && fom > 0)
            compiled.frag_out_map = static_cast<uint32_t>(fom);
    }
    if (bind_offset != 0) {
        for (auto &rb : compiled.bindings) {
            if (rb.set == 0) rb.binding += bind_offset;
        }
    }

    if (!c1_bytes.empty() && gpu_) {
        compiled.c1_bytes.assign(c1_bytes.begin(), c1_bytes.end());
        const VkDeviceSize sz = std::max<VkDeviceSize>((c1_bytes.size() + 255) & ~size_t(255), 256);
        uint8_t *dst_ptr = nullptr;
        if (allocate_c1(sz, compiled.c1_buffer, compiled.c1_offset, dst_ptr)) {
            std::memset(dst_ptr, 0, sz);
            std::memcpy(dst_ptr, c1_bytes.data(), c1_bytes.size());
        }
    }

    const auto [it, inserted] = shaders_.emplace(hex_key, std::move(compiled));
    return &it->second;
}

VkShaderModule ShaderLibrary::fragment_module(const CompiledShader &shader, uint32_t targets) const {
    if (!targets) return shader.module;
    if (const auto it = shader.integer_outputs.find(targets); it != shader.integer_outputs.end()) return it->second;
    const auto words = type_fragment_outputs(shader.fragment_words, targets);
    if (words.empty()) return shader.module;
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = words.size() * sizeof(uint32_t);
    info.pCode = words.data();
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device_, &info, nullptr, &module) != VK_SUCCESS)
        throw std::runtime_error("vkCreateShaderModule failed for integer fragment outputs: " + shader.key);
    shader.integer_outputs.emplace(targets, module);
    return module;
}

const CompiledShader *ShaderLibrary::find_or_load(const std::string &hex_key, VkShaderStageFlagBits stage) {
    if (const auto it = shaders_.find(hex_key); it != shaders_.end()) return &it->second;
    if (shader_dir_.empty()) return nullptr;
    const auto path = shader_dir_ / (hex_key + ".spv");
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return nullptr;
    const auto length = file.tellg();
    if (length < 20 || length % 4 != 0) return nullptr;
    std::vector<uint32_t> words(static_cast<size_t>(length) / 4);
    file.seekg(0);
    if (!file.read(reinterpret_cast<char *>(words.data()), length)) return nullptr;

    std::string res_json;
    if (std::ifstream rf(shader_dir_ / (hex_key + ".res.json"), std::ios::binary | std::ios::ate); rf) {
        const auto rlen = rf.tellg();
        if (rlen > 0) {
            res_json.resize(static_cast<size_t>(rlen));
            rf.seekg(0);
            rf.read(res_json.data(), rlen);
        }
    }
    std::vector<uint8_t> c1;
    if (std::ifstream cf(shader_dir_ / (hex_key + ".c1"), std::ios::binary | std::ios::ate); cf) {
        const auto clen = cf.tellg();
        if (clen > 0) {
            c1.resize(static_cast<size_t>(clen));
            cf.seekg(0);
            cf.read(reinterpret_cast<char *>(c1.data()), clen);
        }
    }
    return register_spirv(hex_key, stage, words, res_json, c1);
}

const ProgramLayout &ShaderLibrary::layout_for(std::span<const CompiledShader *const> shaders) {
    std::unordered_map<uint32_t, ReflectedBinding> merged;
    for (const auto *sh : shaders) {
        if (!sh) continue;
        for (const auto &b : sh->bindings) {
            if (b.set != 0) continue;
            auto it = merged.find(b.binding);
            if (it == merged.end()) merged.emplace(b.binding, b);
            else {
                it->second.stages |= b.stages;
                it->second.count = std::max(it->second.count, b.count);
            }
        }
    }
    std::vector<ReflectedBinding> list;
    list.reserve(merged.size());
    for (const auto &[k, v] : merged) list.push_back(v);
    std::sort(list.begin(), list.end(), [](const ReflectedBinding &a, const ReflectedBinding &b) {
        return a.binding < b.binding;
    });

    uint64_t total_descs = 0;
    for (const auto &b : list) total_descs += b.count;
    const bool use_push = supports_push_descriptor_ && total_descs > 0 && total_descs <= max_push_descriptors_;
    uint32_t dyn_ubo_count = 0;
    if (!use_push && max_dynamic_ubos_ > 0) {
        for (auto &b : list) {
            if (b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && b.kind == BindingKind::CbufGame &&
                b.count == 1 && dyn_ubo_count < max_dynamic_ubos_) {
                b.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                ++dyn_ubo_count;
            }
        }
    }

    const uint64_t key = hash_bindings(list);
    const auto [first, last] = layouts_.equal_range(key);
    for (auto it = first; it != last; ++it)
        if (it->second.bindings == list) return it->second;

    std::vector<VkDescriptorSetLayoutBinding> vk_bindings;
    vk_bindings.reserve(list.size());
    for (const auto &b : list) {
        VkDescriptorSetLayoutBinding entry{};
        entry.binding = b.binding;
        entry.descriptorType = b.type;
        entry.descriptorCount = b.count;
        entry.stageFlags = b.stages;
        vk_bindings.push_back(entry);
    }
    VkDescriptorSetLayoutCreateInfo dsl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    if (use_push) dsl.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    dsl.bindingCount = static_cast<uint32_t>(vk_bindings.size());
    dsl.pBindings = vk_bindings.data();
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    if (vkCreateDescriptorSetLayout(device_, &dsl, nullptr, &set_layout) != VK_SUCCESS)
        throw std::runtime_error("vkCreateDescriptorSetLayout failed");

    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &set_layout;
    VkPipelineLayout pipe_layout = VK_NULL_HANDLE;
    if (vkCreatePipelineLayout(device_, &pl, nullptr, &pipe_layout) != VK_SUCCESS) {
        vkDestroyDescriptorSetLayout(device_, set_layout, nullptr);
        throw std::runtime_error("vkCreatePipelineLayout failed");
    }

    VkDescriptorUpdateTemplate update_template = VK_NULL_HANDLE;
    if (!use_push && !list.empty()) {
        std::vector<VkDescriptorUpdateTemplateEntry> entries;
        entries.reserve(list.size());
        for (size_t i = 0; i < list.size(); ++i) {
            VkDescriptorUpdateTemplateEntry e{};
            e.dstBinding = list[i].binding;
            e.dstArrayElement = 0;
            e.descriptorCount = 1;
            e.descriptorType = list[i].type;
            e.offset = i * sizeof(DescUpdateSlot);
            e.stride = sizeof(DescUpdateSlot);
            entries.push_back(e);
        }
        VkDescriptorUpdateTemplateCreateInfo tci{VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
        tci.descriptorUpdateEntryCount = static_cast<uint32_t>(entries.size());
        tci.pDescriptorUpdateEntries = entries.data();
        tci.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
        tci.descriptorSetLayout = set_layout;
        if (vkCreateDescriptorUpdateTemplate(device_, &tci, nullptr, &update_template) != VK_SUCCESS)
            update_template = VK_NULL_HANDLE;
    }

    ProgramLayout out{};
    out.set_layout = set_layout;
    out.pipeline_layout = pipe_layout;
    out.update_template = update_template;
    out.dynamic_ubo_count = dyn_ubo_count;
    out.uses_push_descriptor = use_push;
    for (const auto &b : list) {
        if (b.kind == BindingKind::TextureBindless || b.kind == BindingKind::ImageBindless ||
            b.kind == BindingKind::SbufBindlessUbo)
            out.has_bindless_ubo_refs = true;
        uint16_t slot_mask = 0;
        if ((b.kind == BindingKind::CbufGame || b.kind == BindingKind::SbufBindlessUbo ||
             b.kind == BindingKind::TextureBindless || b.kind == BindingKind::ImageBindless) &&
            b.slot >= 0 && b.slot < 16) {
            slot_mask |= static_cast<uint16_t>(1u << b.slot);
        }
        if (b.kind == BindingKind::TextureBindless && b.handle_type == 1 &&
            b.sampler_cbuf >= 3 && b.sampler_cbuf - 3 < 16) {
            slot_mask |= static_cast<uint16_t>(1u << (b.sampler_cbuf - 3));
        }
        if (b.kind == BindingKind::Auto && b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
            b.binding < 16) {
            slot_mask |= static_cast<uint16_t>(1u << b.binding);
        }
        if (!slot_mask) continue;
        if (b.stages & VK_SHADER_STAGE_VERTEX_BIT) out.ubo_slot_masks[0] |= slot_mask;
        if (b.stages & VK_SHADER_STAGE_FRAGMENT_BIT) out.ubo_slot_masks[1] |= slot_mask;
        if (b.stages & VK_SHADER_STAGE_GEOMETRY_BIT) out.ubo_slot_masks[2] |= slot_mask;
        if (b.stages & VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT) out.ubo_slot_masks[3] |= slot_mask;
        if (b.stages & VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT) out.ubo_slot_masks[4] |= slot_mask;
        if (b.stages & VK_SHADER_STAGE_COMPUTE_BIT) out.ubo_slot_masks[5] |= slot_mask;
    }
    out.bindings = std::move(list);
    const auto it = layouts_.emplace(key, std::move(out));
    return it->second;
}

} // namespace nvk
