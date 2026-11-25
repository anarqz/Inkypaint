// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_program.h"

#include "nvn_guest.h"
#include "nvn_obj.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace pc_aot {
namespace {
using namespace nvn_guest;

constexpr uint32_t ProgramMagic = 0x474f5250; // 'PROG'
constexpr uint32_t ControlMagic = 0x98761234u;
constexpr uint32_t GfxCodeMagic = 0x12345678u;
constexpr uint32_t CsCodeMagic = 0x12345679u;
constexpr uint32_t Nvn2KeyCtl = 0x48;

struct GuestShaderData {
    uint64_t data;
    uint64_t control;
};
static_assert(sizeof(GuestShaderData) == 16);

struct GuestShaderDataExt {
    uint64_t data;
    uint64_t control;
    uint64_t ext;
};
static_assert(sizeof(GuestShaderDataExt) == 24);

struct GuestProgram {
    uint32_t magic;
    uint32_t nstage;
    GuestShaderData sd[6];
    uint64_t serial;
};
static_assert(sizeof(GuestProgram) <= sizeof(NVNprogram));

// Portable, dependency-free SHA-256 (works identically on Windows, Linux, and macOS).
class Sha256 {
public:
    void update(std::span<const uint8_t> data) {
        total_bits_ += uint64_t(data.size()) * 8;
        size_t i = 0;
        if (buffered_) {
            const size_t take = std::min(64 - buffered_, data.size());
            std::memcpy(block_.data() + buffered_, data.data(), take);
            buffered_ += take;
            i += take;
            if (buffered_ == 64) {
                compress(block_.data());
                buffered_ = 0;
            }
        }
        while (i + 64 <= data.size()) {
            compress(data.data() + i);
            i += 64;
        }
        if (i < data.size()) {
            buffered_ = data.size() - i;
            std::memcpy(block_.data(), data.data() + i, buffered_);
        }
    }

    std::array<uint8_t, 32> finish() {
        block_[buffered_++] = 0x80;
        if (buffered_ > 56) {
            std::fill(block_.begin() + buffered_, block_.end(), uint8_t{0});
            compress(block_.data());
            buffered_ = 0;
        }
        std::fill(block_.begin() + buffered_, block_.begin() + 56, uint8_t{0});
        for (int shift = 56, pos = 56; shift >= 0; shift -= 8, ++pos)
            block_[pos] = static_cast<uint8_t>(total_bits_ >> shift);
        compress(block_.data());

        std::array<uint8_t, 32> out{};
        for (size_t i = 0; i < 8; ++i) {
            out[i * 4 + 0] = static_cast<uint8_t>(state_[i] >> 24);
            out[i * 4 + 1] = static_cast<uint8_t>(state_[i] >> 16);
            out[i * 4 + 2] = static_cast<uint8_t>(state_[i] >> 8);
            out[i * 4 + 3] = static_cast<uint8_t>(state_[i]);
        }
        return out;
    }

private:
    static constexpr uint32_t rotr(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

    void compress(const uint8_t *chunk) {
        static constexpr uint32_t K[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
        };
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (uint32_t(chunk[i * 4]) << 24) | (uint32_t(chunk[i * 4 + 1]) << 16) |
                   (uint32_t(chunk[i * 4 + 2]) << 8) | uint32_t(chunk[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
        uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ (~e & g);
            const uint32_t t1 = h + s1 + ch + K[i] + w[i];
            const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = s0 + maj;
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
        state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
    }

    std::array<uint32_t, 8> state_{
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    std::array<uint8_t, 64> block_{};
    size_t buffered_ = 0;
    uint64_t total_bits_ = 0;
};

uint32_t read_u32_le(std::span<const uint8_t> bytes, size_t offset) {
    uint32_t value = 0;
    std::memcpy(&value, bytes.data() + offset, sizeof value);
    return value;
}

void initialize(Ctx *context) {
    GuestProgram program{};
    program.magic = ProgramMagic;
    write_guest(context, context->x[0], program);
    context->x[0] = 1;
}

void finalize(Ctx *context) {
    const auto program = read_guest<GuestProgram>(context, context->x[0]);
    if (program.magic == ProgramMagic && program.serial) {
        auto &host = horizon(context);
        NvnGpuBackend *backend = nullptr;
        {
            std::lock_guard lock(host.mutex);
            host.programs.erase(program.serial);
            backend = host.gpu_backend;
        }
        if (backend) backend->on_program_finalize(program.serial);
    }
    write_guest(context, context->x[0], GuestProgram{});
}

void set_debug_label(Ctx *) {}

void set_sample_shading(Ctx *context) {
    const auto program = read_guest<GuestProgram>(context, context->x[0]);
    if (program.magic != ProgramMagic || !program.serial) return;
    auto &host = horizon(context);
    std::lock_guard lock(host.mutex);
    if (const auto it = host.programs.find(program.serial); it != host.programs.end())
        it->second.sample_shading = static_cast<uint32_t>(context->x[1]);
}

void apply_shaders(Ctx *context, uint64_t program_addr, std::span<const GuestShaderData> stages) {
    if (stages.size() > 6) {
        context->x[0] = 0;
        return;
    }
    auto program = read_guest<GuestProgram>(context, program_addr);
    auto &host = horizon(context);
    const uint64_t old_serial = program.magic == ProgramMagic ? program.serial : 0;

    program.magic = ProgramMagic;
    program.nstage = static_cast<uint32_t>(stages.size());
    std::memset(program.sd, 0, sizeof program.sd);
    for (size_t i = 0; i < stages.size(); ++i) program.sd[i] = stages[i];
    program.serial = host.next_program_serial.fetch_add(1, std::memory_order_relaxed);
    write_guest(context, program_addr, program);

    NvnProgramInfo info{};
    info.serial = program.serial;
    info.stage_count = program.nstage;

    for (size_t i = 0; i < stages.size(); ++i) {
        auto &out_stage = info.stages[i];
        out_stage.code_address = stages[i].data;
        if (!stages[i].control) continue;

        const auto header_prefix = host.arena.readable_prefix(stages[i].control, 0x880);
        uint32_t nctl = 0, ncode = 0;
        bool is_nvn2 = false;
        if (!nvn_shader_control_lengths(header_prefix, nctl, ncode, is_nvn2) ||
            header_prefix.size() < nctl)
            continue;

        out_stage.code_size = ncode;
        std::vector<uint8_t> code_bytes;
        std::span<const uint8_t> code_span;
        if (stages[i].data && ncode && ncode < (1u << 24)) {
            const auto backing = host.virtual_memory.contiguous_backing(stages[i].data, ncode);
            if (backing) {
                const auto direct = host.arena.readable_prefix(backing, ncode);
                if (direct.size() == ncode) code_span = direct;
            }
            if (code_span.empty()) {
                code_bytes.resize(ncode);
                if (host.virtual_memory.download(host.arena, stages[i].data, code_bytes))
                    code_span = code_bytes;
            }
        }
        out_stage.stage = nvn_detect_shader_stage(header_prefix.subspan(0, nctl), code_span);
        // Cache SHA-256 shader keys by (control_addr, code_addr, lengths, head/tail signatures)
        // so repeated nvnProgramSetShaders calls on the same binaries skip Sha256::compress.
        struct ShaderKeyCacheKey {
            uint64_t ctl_addr, code_addr, ctl_head, ctl_tail, code_head, code_tail;
            uint32_t nctl, ncode;
            bool operator==(const ShaderKeyCacheKey &) const = default;
        };
        struct ShaderKeyCacheHash {
            size_t operator()(const ShaderKeyCacheKey &k) const noexcept {
                uint64_t h = k.ctl_addr ^ (k.code_addr * 0x9e3779b97f4a7c15ull);
                h ^= k.ctl_head * 0xbf58476d1ce4e5b9ull;
                h ^= k.ctl_tail * 0x94d049bb133111ebull;
                h ^= k.code_head ^ (k.code_tail << 1) ^ (uint64_t(k.nctl) << 32) ^ k.ncode;
                return static_cast<size_t>(h ^ (h >> 33));
            }
        };
        auto read_u64 = [](std::span<const uint8_t> s, size_t off) -> uint64_t {
            uint64_t v = 0;
            if (off + 8 <= s.size()) std::memcpy(&v, s.data() + off, 8);
            return v;
        };
        const auto ctl_sub = header_prefix.subspan(0, nctl);
        const ShaderKeyCacheKey ck{
            stages[i].control, stages[i].data,
            read_u64(ctl_sub, 0), read_u64(ctl_sub, nctl >= 8 ? nctl - 8 : 0),
            read_u64(code_span, 0), read_u64(code_span, code_span.size() >= 8 ? code_span.size() - 8 : 0),
            nctl, ncode};
        static std::mutex s_key_cache_mu;
        static std::unordered_map<ShaderKeyCacheKey, std::array<uint8_t, 8>, ShaderKeyCacheHash> s_key_cache;
        bool cache_hit = false;
        {
            std::lock_guard lock(s_key_cache_mu);
            if (const auto it = s_key_cache.find(ck); it != s_key_cache.end()) {
                out_stage.key = it->second;
                out_stage.has_key = true;
                cache_hit = true;
            }
        }
        if (!cache_hit) {
            out_stage.has_key = nvn_compute_shader_key(ctl_sub, code_span, out_stage.key);
            if (out_stage.has_key) {
                std::lock_guard lock(s_key_cache_mu);
                s_key_cache.emplace(ck, out_stage.key);
            }
        }
    }

    NvnGpuBackend *backend = nullptr;
    {
        std::lock_guard lock(host.mutex);
        if (old_serial) host.programs.erase(old_serial);
        host.programs.insert_or_assign(info.serial, info);
        backend = host.gpu_backend;
    }
    if (backend) {
        if (old_serial) backend->on_program_finalize(old_serial);
        backend->on_program_set_shaders(info);
    }
    context->x[0] = 1;
}

void set_shaders(Ctx *context) {
    const auto count = static_cast<int32_t>(context->x[1]);
    if (count < 0 || count > 6) {
        context->x[0] = 0;
        return;
    }
    std::array<GuestShaderData, 6> stages{};
    if (count > 0) {
        const size_t bytes = size_t(count) * sizeof(GuestShaderData);
        const auto input = horizon(context).arena.readable_prefix(context->x[2], bytes);
        if (input.size() != bytes) {
            context->x[0] = 0;
            return;
        }
        std::memcpy(stages.data(), input.data(), bytes);
    }
    apply_shaders(context, context->x[0], {stages.data(), size_t(count)});
}

void set_shaders_ext(Ctx *context) {
    const auto count = static_cast<int32_t>(context->x[1]);
    if (count < 0 || count > 6) {
        context->x[0] = 0;
        return;
    }
    std::array<GuestShaderData, 6> stages{};
    if (count > 0) {
        const size_t bytes = size_t(count) * sizeof(GuestShaderDataExt);
        const auto input = horizon(context).arena.readable_prefix(context->x[2], bytes);
        if (input.size() != bytes) {
            context->x[0] = 0;
            return;
        }
        for (int32_t i = 0; i < count; ++i) {
            GuestShaderDataExt ext{};
            std::memcpy(&ext, input.data() + size_t(i) * sizeof ext, sizeof ext);
            stages[i] = {ext.data, ext.control};
        }
    }
    apply_shaders(context, context->x[0], {stages.data(), size_t(count)});
}

void set_subroutine_linkage(Ctx *context) { context->x[0] = 1; }
void get_subtile_size(Ctx *context) { context->x[0] = 0; }

struct Entry { std::string_view name; GuestFn function; };
constexpr Entry Entries[] = {
    {"nvnProgramInitialize", initialize},
    {"nvnProgramFinalize", finalize},
    {"nvnProgramSetDebugLabel", set_debug_label},
    {"nvnProgramSetShaders", set_shaders},
    {"nvnProgramSetShadersExt", set_shaders_ext},
    {"nvnProgramSetSampleShading", set_sample_shading},
    {"nvnProgramSetSubroutineLinkage", set_subroutine_linkage},
    {"nvnProgramGetSubtileSize", get_subtile_size},
};
} // namespace

bool nvn_shader_control_lengths(std::span<const uint8_t> control, uint32_t &out_ctl_len,
                                uint32_t &out_code_len, bool &out_nvn2) {
    if (control.size() < Nvn2KeyCtl) return false;
    const uint32_t magic = read_u32_le(control, 0);
    const uint32_t ver = read_u32_le(control, 4);
    if (magic == ControlMagic && ver == 0xc9u) {
        out_nvn2 = true;
        out_ctl_len = Nvn2KeyCtl;
        out_code_len = read_u32_le(control, 0x44);
        return true;
    }
    if (control.size() < 0x708) return false;
    out_nvn2 = false;
    out_code_len = read_u32_le(control, 0x704);
    const uint32_t own = read_u32_le(control, 0x20);
    out_ctl_len = (own >= 0x760 && own < 0x880) ? own : 0x880;
    return true;
}

uint32_t nvn_detect_shader_stage(std::span<const uint8_t> control, std::span<const uint8_t> code) {
    if (control.size() >= Nvn2KeyCtl && read_u32_le(control, 0) == ControlMagic &&
        read_u32_le(control, 4) == 0xc9u && control.size() > 0x56) {
        if (control[0x56] == 5) return NVN_SHADER_STAGE_COMPUTE;
    }
    if (code.size() >= 4) {
        const uint32_t magic = read_u32_le(code, 0);
        if (magic == CsCodeMagic) return NVN_SHADER_STAGE_COMPUTE;
        if (magic == GfxCodeMagic && code.size() >= 0x34) {
            const uint32_t sph0 = read_u32_le(code, 0x30);
            const uint32_t type = (sph0 >> 10) & 0xfu;
            if (type == 0 && (sph0 & 0x1fu) == 1) return NVN_SHADER_STAGE_VERTEX;
            switch (type) {
            case 1: return NVN_SHADER_STAGE_VERTEX;
            case 2: return NVN_SHADER_STAGE_TESS_CONTROL;
            case 3: return NVN_SHADER_STAGE_TESS_EVALUATION;
            case 4: return NVN_SHADER_STAGE_GEOMETRY;
            case 5: return NVN_SHADER_STAGE_FRAGMENT;
            default: break;
            }
        }
    }
    return NVN_SHADER_STAGE_VERTEX;
}

bool nvn_compute_shader_key(std::span<const uint8_t> control, std::span<const uint8_t> code,
                            std::array<uint8_t, 8> &out_key) {
    uint32_t nctl = 0, ncode = 0;
    bool is_nvn2 = false;
    if (!nvn_shader_control_lengths(control, nctl, ncode, is_nvn2) || control.size() < nctl)
        return false;
    Sha256 sha;
    if (is_nvn2) {
        std::array<uint8_t, Nvn2KeyCtl> ctl{};
        std::memcpy(ctl.data(), control.data(), Nvn2KeyCtl);
        std::memset(ctl.data() + 0x30, 0, 4);
        sha.update(ctl);
    } else {
        sha.update(control.subspan(0, nctl));
    }
    if (!code.empty() && ncode && ncode < (1u << 24) && code.size() >= ncode)
        sha.update(code.subspan(0, ncode));
    const auto digest = sha.finish();
    std::memcpy(out_key.data(), digest.data(), out_key.size());
    return true;
}

GuestFn nvn_program_override(std::string_view name) {
    if (!name.starts_with("nvnProgram")) return nullptr;
    for (const auto &entry : Entries)
        if (name == entry.name) return entry.function;
    return nullptr;
}
} // namespace pc_aot
