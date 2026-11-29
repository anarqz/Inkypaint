// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <vulkan/vulkan.h>

namespace nvk {

enum class BindingKind : uint8_t {
    Auto = 0,          // Pure SPIR-V reflection fallback (slot == binding)
    CbufGame,          // NVN uniform buffer slot (c[3 + slot])
    CbufDriver0,       // NVN driver c[0] table (SSBOs, dispatch dims, base instance)
    CbufDriver1,       // Shader's own c[1] constant segment
    CbufDriver2,       // NVN driver c[2] handle table (textures, samplers, images)
    CbufSupport,       // Ryujinx translator support buffer (binding 0)
    CbufSizes,         // DMSH_CBSIZE_BANK (slot 25): bound uniform buffer byte sizes
    CbufTbias,         // DMSH_TBIAS_BANK (slot 26): buffer texture element offsets
    CbufSblen,         // DMSH_SBLEN_BANK (slot 27): bounded storage buffer lengths
    SbufSlot,          // NVN storage buffer slot
    SbufCsUbo,         // Compute shader UBO slot read via c[0] DMSH_C0_CS_UBO as storage buffer
    SbufBindlessUbo,   // Bindless SSBO address at byte_offset inside UBO ubo_slot
    TextureCombined,   // Combined texture+sampler handle at NVN texture slot
    TextureSeparate,   // Separate texture + separate sampler slots
    TextureBindless,   // Bindless handle(s) in UBO slot at byte_offset (+ optional sampler UBO/c2)
    ImageSlot,         // NVN storage image slot
    ImageBindless,     // Bindless storage image handle in UBO slot at byte_offset
};

struct ReflectedBinding {
    uint32_t set = 0;
    uint32_t binding = 0;
    VkDescriptorType type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    uint32_t count = 1;
    VkShaderStageFlags stages = 0;

    // Extended semantics parsed from dmsh_xlate's <key>.res.json
    BindingKind kind = BindingKind::Auto;
    int32_t slot = 0;           // Game UBO/SSBO/texture/image slot (or UBO slot for bindless)
    int32_t sampler_slot = -1;  // Separate sampler slot (or constant sampler ID when handle_type==3)
    int32_t sampler_cbuf = -1;  // Cbuf slot holding separate sampler word (2 = c2, >=3 = UBO)
    uint32_t byte_offset = 0;   // Byte offset inside c[slot] for bindless handles/SSBOs
    uint32_t sampler_offset = 0;// Byte offset inside sampler_cbuf
    uint8_t handle_type = 0;    // Ryujinx TextureHandleType (0..4)
    VkImageViewType view_type = VK_IMAGE_VIEW_TYPE_MAX_ENUM; // Expected SPIR-V OpTypeImage view type
    bool operator==(const ReflectedBinding &) const = default;
};

struct CompiledShader {
    std::string key;
    VkShaderModule module = VK_NULL_HANDLE;
    std::vector<uint32_t> fragment_words;
    mutable std::unordered_map<uint32_t, VkShaderModule> integer_outputs;
    VkShaderStageFlagBits stage = VK_SHADER_STAGE_VERTEX_BIT;
    uint32_t vertex_locations = UINT32_MAX;
    uint32_t frag_out_map = 0; // Non-zero bitmask (4 bits/target) from .res.json
    std::vector<ReflectedBinding> bindings;
    std::vector<uint8_t> c1_bytes;
    VkBuffer c1_buffer = VK_NULL_HANDLE;
    VkDeviceSize c1_offset = 0;
    VkDeviceMemory c1_memory = VK_NULL_HANDLE;
};

union DescUpdateSlot {
    VkDescriptorBufferInfo buf;
    VkDescriptorImageInfo img;
};

struct ProgramLayout {
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    VkDescriptorUpdateTemplate update_template = VK_NULL_HANDLE;
    std::vector<ReflectedBinding> bindings; // set 0 bindings sorted by binding index
    uint16_t ubo_slot_masks[6]{};           // bitmask of NVN UBO slots read per stage (CbufGame + bindless)
    uint32_t dynamic_ubo_count = 0;
    bool has_bindless_ubo_refs = false;
    bool uses_push_descriptor = false;
};

// Reflect descriptor bindings directly from SPIR-V words (no external library needed).
std::vector<ReflectedBinding> reflect_spirv_bindings(std::span<const uint32_t> words,
                                                     VkShaderStageFlagBits stage,
                                                     uint32_t *vertex_locations = nullptr);

// Annotate reflected SPIR-V bindings with dmsh_xlate's <key>.res.json metadata.
void apply_res_json(std::string_view json, VkShaderStageFlagBits stage,
                    std::vector<ReflectedBinding> &bindings);

class ShaderLibrary {
public:
    ShaderLibrary() = default;
    ~ShaderLibrary();

    ShaderLibrary(const ShaderLibrary &) = delete;
    ShaderLibrary &operator=(const ShaderLibrary &) = delete;

    void init(VkPhysicalDevice gpu, VkDevice device, const std::filesystem::path &shader_dir = {},
              const std::filesystem::path &pipeline_cache_path = {},
              bool supports_push_descriptor = false, uint32_t max_push_descriptors = 0,
              uint32_t max_dynamic_ubos = 0);
    void destroy();

    // Register a SPIR-V shader directly in memory (with optional .res.json and c1 bytes).
    const CompiledShader *register_spirv(const std::string &hex_key,
                                         VkShaderStageFlagBits stage,
                                         std::span<const uint32_t> words,
                                         std::string_view res_json = {},
                                         std::span<const uint8_t> c1_bytes = {});

    // Resolve a shader by its 16-char lowercase hex key (memory registry or shader_dir/<key>.spv).
    const CompiledShader *find_or_load(const std::string &hex_key, VkShaderStageFlagBits stage);
    VkShaderModule fragment_module(const CompiledShader &shader, uint32_t integer_targets) const;

    // Build or retrieve a cached VkDescriptorSetLayout + VkPipelineLayout for a stage set.
    const ProgramLayout &layout_for(std::span<const CompiledShader *const> shaders);

    VkPipelineCache pipeline_cache() const { return pipeline_cache_; }
    bool pipeline_cache_loaded() const { return cache_loaded_; }
    bool save_pipeline_cache(bool device_lost) const;

private:
    uint32_t find_host_mem_type(uint32_t bits) const;
    struct C1Slab {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint8_t *mapped = nullptr;
        VkDeviceSize size = 0;
        VkDeviceSize cursor = 0;
    };
    bool allocate_c1(VkDeviceSize bytes, VkBuffer &out_buf, VkDeviceSize &out_off, uint8_t *&out_ptr);

    VkPhysicalDevice gpu_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    bool supports_push_descriptor_ = false;
    uint32_t max_push_descriptors_ = 0;
    uint32_t max_dynamic_ubos_ = 0;
    std::filesystem::path shader_dir_;
    std::filesystem::path cache_path_;
    VkPipelineCache pipeline_cache_ = VK_NULL_HANDLE;
    bool cache_loaded_ = false;
    std::vector<C1Slab> c1_slabs_;
    std::unordered_map<std::string, CompiledShader> shaders_;
    std::unordered_multimap<uint64_t, ProgramLayout> layouts_;
};

} // namespace nvk
