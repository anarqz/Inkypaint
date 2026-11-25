// SPDX-License-Identifier: GPL-3.0-or-later
#include "shader_lib.h"

#include "dmsh_abi.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <unordered_set>

namespace nvk {
namespace {

constexpr uint32_t SpvMagic = 0x07230203u;
constexpr uint16_t OpExtInstImport = 11;
constexpr uint16_t OpExtInst = 12;
constexpr uint16_t OpTypeBool = 20;
constexpr uint16_t OpTypeInt = 21;
constexpr uint16_t OpTypeFloat = 22;
constexpr uint16_t OpFMul = 133;
constexpr uint16_t OpSelect = 169;
constexpr uint16_t OpFUnordNotEqual = 183;
constexpr uint16_t OpTypeArray = 28;
constexpr uint16_t OpTypeStruct = 30;
constexpr uint16_t OpTypeImage = 25;
constexpr uint16_t OpTypeSampler = 26;
constexpr uint16_t OpTypeSampledImage = 27;
constexpr uint16_t OpTypePointer = 32;
constexpr uint16_t OpConstant = 43;
constexpr uint16_t OpVariable = 59;
constexpr uint16_t OpDecorate = 71;

constexpr uint32_t DecBlock = 2;
constexpr uint32_t DecBufferBlock = 3;
constexpr uint32_t DecBinding = 33;
constexpr uint32_t DecDescriptorSet = 34;

constexpr uint32_t StorageUniformConstant = 0;
constexpr uint32_t StorageUniform = 2;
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

void patch_spirv_maxwell_nan(std::vector<uint32_t> &words, VkShaderStageFlagBits stage) {
    // Match Switch (Maxwell) floating-point NaN semantics on Vulkan GPUs:
    // 1. FMNMX returns the non-NaN operand (IEEE NMin/NMax/NClamp), matching dmsh_rewrite.precise().
    // 2. FMUL.FMZ flushes 0.0 * +-Inf and 0.0 * NaN to 0.0; on Vulkan/ANV, IEEE OpFMul
    //    produces NaN (e.g. 0.0 * sentinel or 0.0 * (1.0 / 0.0)), turning terrain passes black.
    //    Guard scalar float32 OpFMul in fragment shaders with (res != res ? 0.0 : res).
    if (words.size() < 5 || words[0] != SpvMagic) return;
    uint32_t glsl_set_id = 0;
    uint32_t f32_type_id = 0;
    uint32_t bool_type_id = 0;
    size_t f32_insert_pos = 0;
    uint32_t frag_fmul_count = 0;
    bool has_log2_or_div = false;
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
        } else if (op == OpExtInst && glsl_set_id && wc >= 5 && words[i + 3] == glsl_set_id) {
            uint32_t &inst = words[i + 4];
            if (inst == 37u) inst = 79u;      // FMin -> NMin
            else if (inst == 40u) inst = 80u; // FMax -> NMax
            else if (inst == 43u) inst = 81u; // FClamp -> NClamp
            else if (inst == 30u) has_log2_or_div = true;
        } else if (op == 136u) { // OpFDiv
            has_log2_or_div = true;
        } else if (stage == VK_SHADER_STAGE_FRAGMENT_BIT && op == OpFMul && wc == 5 &&
                   f32_type_id && bool_type_id && words[i + 1] == f32_type_id) {
            ++frag_fmul_count;
        }
        i += wc;
    }
    // Only inject FMUL.FMZ NaN-to-zero guards in complex PBR/lighting fragment shaders
    // (skipping simple UI/post/shadow/copy shaders to preserve GPU headroom for 60 fps).
    if (std::getenv("DM_PC_NO_FMUL_GUARD") || !has_log2_or_div || frag_fmul_count < 40 || !f32_type_id || !bool_type_id) return;

    uint32_t next_id = words[3];
    const uint32_t zero_id = next_id++;
    std::vector<uint32_t> out;
    out.reserve(words.size() + words.size() / 2);
    out.insert(out.end(), words.begin(), words.begin() + 5);
    i = 5;
    while (i < words.size()) {
        const uint32_t wc = words[i] >> 16;
        const uint16_t op = static_cast<uint16_t>(words[i] & 0xffffu);
        if (!wc || i + wc > words.size()) break;
        if (op == OpFMul && wc == 5 && words[i + 1] == f32_type_id) {
            const uint32_t raw_id = next_id++;
            const uint32_t nan_id = next_id++;
            out.push_back(words[i]);
            out.push_back(words[i + 1]);
            out.push_back(raw_id);
            out.push_back(words[i + 3]);
            out.push_back(words[i + 4]);
            // nan_id = (raw_id != raw_id) (unordered -> true iff NaN)
            out.push_back((5u << 16) | OpFUnordNotEqual);
            out.push_back(bool_type_id);
            out.push_back(nan_id);
            out.push_back(raw_id);
            out.push_back(raw_id);
            // res = nan_id ? 0.0 : raw_id (Maxwell FMUL.FMZ)
            out.push_back((6u << 16) | OpSelect);
            out.push_back(f32_type_id);
            out.push_back(words[i + 2]);
            out.push_back(nan_id);
            out.push_back(zero_id);
            out.push_back(raw_id);
        } else {
            out.insert(out.end(), words.begin() + i, words.begin() + i + wc);
            if (i + wc == f32_insert_pos) {
                out.push_back((4u << 16) | OpConstant);
                out.push_back(f32_type_id);
                out.push_back(zero_id);
                out.push_back(0x00000000u); // 0.0f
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
                                                     VkShaderStageFlagBits stage) {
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
        } else if (op == OpTypeStruct || op == OpTypeInt) {
        }
        i += wc;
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

ShaderLibrary::~ShaderLibrary() { destroy(false); }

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
                         bool supports_push_descriptor, uint32_t max_push_descriptors) {
    destroy(false);
    gpu_ = gpu;
    device_ = device;
    supports_push_descriptor_ = supports_push_descriptor;
    max_push_descriptors_ = max_push_descriptors;
    shader_dir_ = shader_dir;
    cache_path_ = pipeline_cache_path;

    std::vector<uint8_t> initial_cache;
    if (!cache_path_.empty() && std::filesystem::exists(cache_path_)) {
        std::ifstream file(cache_path_, std::ios::binary | std::ios::ate);
        const auto len = file.tellg();
        if (len > 0) {
            initial_cache.resize(static_cast<size_t>(len));
            file.seekg(0);
            if (!file.read(reinterpret_cast<char *>(initial_cache.data()), len))
                initial_cache.clear();
        }
    }

    VkPipelineCacheCreateInfo cache_info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    cache_info.initialDataSize = initial_cache.size();
    cache_info.pInitialData = initial_cache.empty() ? nullptr : initial_cache.data();
    if (vkCreatePipelineCache(device_, &cache_info, nullptr, &pipeline_cache_) != VK_SUCCESS)
        pipeline_cache_ = VK_NULL_HANDLE;
}

void ShaderLibrary::save_pipeline_cache(bool device_lost) const {
    if (device_lost || !device_ || !pipeline_cache_ || cache_path_.empty()) return;
    size_t bytes = 0;
    if (vkGetPipelineCacheData(device_, pipeline_cache_, &bytes, nullptr) != VK_SUCCESS || !bytes) return;
    std::vector<uint8_t> data(bytes);
    if (vkGetPipelineCacheData(device_, pipeline_cache_, &bytes, data.data()) != VK_SUCCESS) return;
    std::error_code ec;
    if (cache_path_.has_parent_path()) std::filesystem::create_directories(cache_path_.parent_path(), ec);
    const auto tmp = cache_path_.string() + ".tmp";
    std::ofstream out(tmp, std::ios::binary);
    out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(bytes));
    out.close();
    if (out) std::filesystem::rename(tmp, cache_path_, ec);
}

void ShaderLibrary::destroy(bool device_lost) {
    if (device_) {
        save_pipeline_cache(device_lost);
        for (const auto &[h, layout] : layouts_) {
            if (layout.pipeline_layout) vkDestroyPipelineLayout(device_, layout.pipeline_layout, nullptr);
            if (layout.set_layout) vkDestroyDescriptorSetLayout(device_, layout.set_layout, nullptr);
        }
        for (const auto &[k, shader] : shaders_) {
            if (shader.c1_buffer) vkDestroyBuffer(device_, shader.c1_buffer, nullptr);
            if (shader.c1_memory) vkFreeMemory(device_, shader.c1_memory, nullptr);
            if (shader.module) vkDestroyShaderModule(device_, shader.module, nullptr);
        }
        if (pipeline_cache_) vkDestroyPipelineCache(device_, pipeline_cache_, nullptr);
    }
    layouts_.clear();
    shaders_.clear();
    pipeline_cache_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    gpu_ = VK_NULL_HANDLE;
}

const CompiledShader *ShaderLibrary::register_spirv(const std::string &hex_key,
                                                    VkShaderStageFlagBits stage,
                                                    std::span<const uint32_t> words,
                                                    std::string_view res_json,
                                                    std::span<const uint8_t> c1_bytes) {
    if (!device_ || words.size() < 5 || words[0] != SpvMagic) return nullptr;
    if (const auto it = shaders_.find(hex_key); it != shaders_.end()) {
        if (it->second.c1_buffer) vkDestroyBuffer(device_, it->second.c1_buffer, nullptr);
        if (it->second.c1_memory) vkFreeMemory(device_, it->second.c1_memory, nullptr);
        vkDestroyShaderModule(device_, it->second.module, nullptr);
        shaders_.erase(it);
    }
    const uint32_t bind_offset = stage_binding_offset(stage);
    std::vector<uint32_t> patched(words.begin(), words.end());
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
    compiled.stage = stage;
    compiled.bindings = reflect_spirv_bindings(words, stage);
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
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = sz;
        bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(device_, &bi, nullptr, &compiled.c1_buffer) == VK_SUCCESS) {
            VkMemoryRequirements req{};
            vkGetBufferMemoryRequirements(device_, compiled.c1_buffer, &req);
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = find_host_mem_type(req.memoryTypeBits);
            if (vkAllocateMemory(device_, &ai, nullptr, &compiled.c1_memory) == VK_SUCCESS &&
                vkBindBufferMemory(device_, compiled.c1_buffer, compiled.c1_memory, 0) == VK_SUCCESS) {
                void *ptr = nullptr;
                if (vkMapMemory(device_, compiled.c1_memory, 0, sz, 0, &ptr) == VK_SUCCESS) {
                    std::memset(ptr, 0, sz);
                    std::memcpy(ptr, c1_bytes.data(), c1_bytes.size());
                    vkUnmapMemory(device_, compiled.c1_memory);
                }
            }
        }
    }

    const auto [it, inserted] = shaders_.emplace(hex_key, std::move(compiled));
    return &it->second;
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
    if (std::ifstream rf(shader_dir_ / (hex_key + ".res.json")); rf) {
        res_json.assign(std::istreambuf_iterator<char>(rf), std::istreambuf_iterator<char>());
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

    const uint64_t key = hash_bindings(list);
    if (const auto it = layouts_.find(key); it != layouts_.end()) return it->second;

    std::vector<VkDescriptorSetLayoutBinding> vk_bindings;
    vk_bindings.reserve(list.size());
    uint64_t total_descs = 0;
    for (const auto &b : list) {
        VkDescriptorSetLayoutBinding entry{};
        entry.binding = b.binding;
        entry.descriptorType = b.type;
        entry.descriptorCount = b.count;
        entry.stageFlags = b.stages;
        vk_bindings.push_back(entry);
        total_descs += b.count;
    }
    const bool use_push = supports_push_descriptor_ && total_descs > 0 && total_descs <= max_push_descriptors_;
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

    const auto [it, ok] = layouts_.emplace(key, ProgramLayout{set_layout, pipe_layout, std::move(list), use_push});
    return it->second;
}

} // namespace nvk
