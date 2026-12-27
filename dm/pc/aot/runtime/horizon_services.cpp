// SPDX-License-Identifier: GPL-3.0-or-later
#include "horizon_services.h"
#include "horizon_boot.h"
#include "grid0_net.h"
#include "ldn_service.h"
#include "plugin_host.h"
#include "png_writer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace pc_aot {
void start_call_trace(); // guest_runtime.cpp, DM_PC_CALL_TRACE
namespace {

constexpr uint32_t ResOk = 0;
constexpr uint32_t ResFail = 0x2a8; // generic Horizon failure matching nxnative RES_FAIL
constexpr uint32_t BcatNotFound = 122u | (80u << 9);
constexpr int32_t BcatStatusDone = 9;
constexpr uint32_t NfpResTagNotFound = 115u | (97u << 9);
constexpr uint32_t SwkbdResultCanceled = 0x29Fu;
constexpr int32_t SkEnetdown = 50;
constexpr int32_t SkEbadf = 9;
constexpr int32_t SkEagain = 35;
constexpr int32_t SkEinval = 22;
constexpr int32_t SkEaiFail = 4;

thread_local int32_t t_socket_errno = SkEnetdown;

HorizonBoot &boot(Ctx *ctx) {
    if (!ctx || !ctx->rt) throw std::logic_error("Missing HorizonBoot runtime context");
    return *static_cast<HorizonBoot *>(ctx->rt);
}

template<typename T>
bool read_mem(const HorizonBoot &h, uint64_t addr, T &out) {
    const auto bytes = h.arena.readable_prefix(addr, sizeof(T));
    if (bytes.size() != sizeof(T)) return false;
    std::memcpy(&out, bytes.data(), sizeof(T));
    return true;
}

template<typename T>
bool write_mem(const HorizonBoot &h, uint64_t addr, const T &val) {
    auto dst = h.arena.writable(addr, sizeof(T));
    if (dst.size() != sizeof(T)) return false;
    std::memcpy(dst.data(), &val, sizeof(T));
    return true;
}

std::string read_cstr(const HorizonBoot &h, uint64_t addr, size_t max_len = 256) {
    if (!addr) return {};
    const auto bytes = h.arena.readable_prefix(addr, max_len);
    size_t len = 0;
    while (len < bytes.size() && bytes[len] != 0) ++len;
    return std::string(reinterpret_cast<const char *>(bytes.data()), len);
}

// ============================================================================
// Pure C++20 MD5 (RFC 1321) for nn::bcat::DeliveryCacheDirectory::Read digests
// ============================================================================
struct Md5State {
    uint32_t s[4]{0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
    uint64_t bits = 0;
    uint8_t buf[64]{};
    size_t idx = 0;

    static uint32_t rotl(uint32_t x, uint32_t c) { return (x << c) | (x >> (32 - c)); }

    void block(const uint8_t in[64]) {
        static constexpr uint32_t K[64] = {
            0xd76aa478u,0xe8c7b756u,0x242070dbu,0xc1bdceeeu,0xf57c0fafu,0x4787c62au,0xa8304613u,0xfd469501u,
            0x698098d8u,0x8b44f7afu,0xffff5bb1u,0x895cd7beu,0x6b901122u,0xfd987193u,0xa679438eu,0x49b40821u,
            0xf61e2562u,0xc040b340u,0x265e5a51u,0xe9b6c7aau,0xd62f105du,0x02441453u,0xd8a1e681u,0xe7d3fbc8u,
            0x21e1cde6u,0xc33707d6u,0xf4d50d87u,0x455a14edu,0xa9e3e905u,0xfcefa3f8u,0x676f02d9u,0x8d2a4c8au,
            0xfffa3942u,0x8771f681u,0x6d9d6122u,0xfde5380cu,0xa4beea44u,0x4bdecfa9u,0xf6bb4b60u,0xbebfbc70u,
            0x289b7ec6u,0xeaa127fau,0xd4ef3085u,0x04881d05u,0xd9d4d039u,0xe6db99e5u,0x1fa27cf8u,0xc4ac5665u,
            0xf4292244u,0x432aff97u,0xab9423a7u,0xfc93a039u,0x655b59c3u,0x8f0ccc92u,0xffeff47du,0x85845dd1u,
            0x6fa87e4fu,0xfe2ce6e0u,0xa3014314u,0x4e0811a1u,0xf7537e82u,0xbd3af235u,0x2ad7d2bbu,0xeb86d391u,
        };
        static constexpr uint32_t R[64] = {
            7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
            5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
            4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
            6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21,
        };
        uint32_t m[16];
        std::memcpy(m, in, 64);
        uint32_t a = s[0], b = s[1], c = s[2], d = s[3];
        for (uint32_t i = 0; i < 64; ++i) {
            uint32_t f, g;
            if (i < 16) { f = (b & c) | ((~b) & d); g = i; }
            else if (i < 32) { f = (d & b) | ((~d) & c); g = (5 * i + 1) & 15; }
            else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) & 15; }
            else { f = c ^ (b | (~d)); g = (7 * i) & 15; }
            uint32_t tmp = d;
            d = c;
            c = b;
            b = b + rotl(a + f + K[i] + m[g], R[i]);
            a = tmp;
        }
        s[0] += a; s[1] += b; s[2] += c; s[3] += d;
    }

    void update(const uint8_t *data, size_t len) {
        bits += uint64_t(len) * 8u;
        for (size_t i = 0; i < len; ++i) {
            buf[idx++] = data[i];
            if (idx == 64) { block(buf); idx = 0; }
        }
    }

    void finish(uint8_t digest[16]) {
        buf[idx++] = 0x80;
        if (idx > 56) {
            while (idx < 64) buf[idx++] = 0;
            block(buf);
            idx = 0;
        }
        while (idx < 56) buf[idx++] = 0;
        std::memcpy(buf + 56, &bits, 8);
        block(buf);
        std::memcpy(digest, s, 16);
    }
};

// ============================================================================
// Generic return helpers
// ============================================================================
void ret_void(Ctx *) {}
void ret_ok(Ctx *ctx) { ctx->x[0] = ResOk; }
void ret_one(Ctx *ctx) { ctx->x[0] = 1; }
void ret_fail(Ctx *ctx) { ctx->x[0] = ResFail; }
void ret_neg1(Ctx *ctx) { ctx->x[0] = static_cast<uint64_t>(-1ll); }

// ============================================================================
// nn::codec::HardwareOpusDecoder / HardwareOpusMultiStreamDecoder -> SDK soft
// ============================================================================
void codec_hw_work_size(Ctx *ctx) {
    auto &h = boot(ctx);
    if (!h.services.opus.work_size) { ctx->x[0] = 0x10000; return; }
    call_indirect(ctx, h.services.opus.work_size);
}

void codec_hw_init(Ctx *ctx) {
    auto &h = boot(ctx);
    if (!h.services.opus.init) { ctx->x[0] = ResFail; return; }
    const uint64_t hw = ctx->x[0];
    ctx->x[0] = h.services.get_or_alloc_opus_soft(h, hw);
    call_indirect(ctx, h.services.opus.init);
}

void codec_hw_fini(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t soft = h.services.erase_opus_soft(ctx->x[0]);
    if (soft && h.services.opus.fini) {
        ctx->x[0] = soft;
        call_indirect(ctx, h.services.opus.fini);
    }
}

void codec_hw_rate(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t soft = h.services.find_opus_soft(ctx->x[0]);
    if (!soft || !h.services.opus.sample_rate) { ctx->x[0] = 48000; return; }
    ctx->x[0] = soft;
    call_indirect(ctx, h.services.opus.sample_rate);
}

void codec_hw_channels(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t soft = h.services.find_opus_soft(ctx->x[0]);
    if (!soft || !h.services.opus.channel_count) { ctx->x[0] = 2; return; }
    ctx->x[0] = soft;
    call_indirect(ctx, h.services.opus.channel_count);
}

void codec_hw_reset(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t soft = h.services.find_opus_soft(ctx->x[0]);
    if (soft && h.services.opus.reset) {
        ctx->x[0] = soft;
        call_indirect(ctx, h.services.opus.reset);
    }
}

void codec_hw_decode(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t soft = h.services.find_opus_soft(ctx->x[0]);
    if (!soft || !h.services.opus.decode_interleaved) { ctx->x[0] = ResFail; return; }
    ctx->x[0] = soft;
    call_indirect(ctx, h.services.opus.decode_interleaved);
}

void codec_ms_work_size(Ctx *ctx) {
    auto &h = boot(ctx);
    if (!h.services.opus.ms_work_size) { ctx->x[0] = 0x20000; return; }
    call_indirect(ctx, h.services.opus.ms_work_size);
}

void codec_ms_init(Ctx *ctx) {
    auto &h = boot(ctx);
    if (!h.services.opus.ms_init) { ctx->x[0] = ResFail; return; }
    const uint64_t hw = ctx->x[0];
    ctx->x[0] = h.services.get_or_alloc_opus_soft(h, hw);
    call_indirect(ctx, h.services.opus.ms_init);
}

void codec_ms_fini(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t soft = h.services.erase_opus_soft(ctx->x[0]);
    if (soft && h.services.opus.ms_fini) {
        ctx->x[0] = soft;
        call_indirect(ctx, h.services.opus.ms_fini);
    }
}

void codec_ms_rate(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t soft = h.services.find_opus_soft(ctx->x[0]);
    if (!soft || !h.services.opus.ms_sample_rate) { ctx->x[0] = 48000; return; }
    ctx->x[0] = soft;
    call_indirect(ctx, h.services.opus.ms_sample_rate);
}

void codec_ms_channels(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t soft = h.services.find_opus_soft(ctx->x[0]);
    if (!soft || !h.services.opus.ms_channel_count) { ctx->x[0] = 2; return; }
    ctx->x[0] = soft;
    call_indirect(ctx, h.services.opus.ms_channel_count);
}

void codec_ms_total(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t soft = h.services.find_opus_soft(ctx->x[0]);
    if (!soft || !h.services.opus.ms_total_streams) { ctx->x[0] = 1; return; }
    ctx->x[0] = soft;
    call_indirect(ctx, h.services.opus.ms_total_streams);
}

void codec_ms_stereo(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t soft = h.services.find_opus_soft(ctx->x[0]);
    if (!soft || !h.services.opus.ms_stereo_streams) { ctx->x[0] = 1; return; }
    ctx->x[0] = soft;
    call_indirect(ctx, h.services.opus.ms_stereo_streams);
}

void codec_ms_reset(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t soft = h.services.find_opus_soft(ctx->x[0]);
    if (soft && h.services.opus.ms_reset) {
        ctx->x[0] = soft;
        call_indirect(ctx, h.services.opus.ms_reset);
    }
}

void codec_ms_decode(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t soft = h.services.find_opus_soft(ctx->x[0]);
    if (!soft || !h.services.opus.ms_decode_interleaved) { ctx->x[0] = ResFail; return; }
    ctx->x[0] = soft;
    call_indirect(ctx, h.services.opus.ms_decode_interleaved);
}

template<const char *TargetSym>
void codec_cpp_forward(Ctx *ctx) {
    auto &h = boot(ctx);
    const auto it = h.services.opus.cpp_aliases.find(TargetSym);
    if (it == h.services.opus.cpp_aliases.end() || !it->second) {
        ctx->x[0] = ResFail;
        return;
    }
    call_indirect(ctx, it->second);
}

constexpr char kSoftOpusCtor[] = "_ZN2nn5codec11OpusDecoderC1Ev";
constexpr char kSoftOpusDtor0[] = "_ZN2nn5codec11OpusDecoderD0Ev";
constexpr char kSoftOpusDtor1[] = "_ZN2nn5codec11OpusDecoderD1Ev";
constexpr char kSoftOpusWorkSize[] = "_ZNK2nn5codec11OpusDecoder17GetWorkBufferSizeEii";
constexpr char kSoftOpusIsInit[] = "_ZNK2nn5codec11OpusDecoder13IsInitializedEv";
constexpr char kSoftOpusInit[] = "_ZN2nn5codec11OpusDecoder10InitializeEiiPvm";
constexpr char kSoftOpusFini[] = "_ZN2nn5codec11OpusDecoder8FinalizeEv";
constexpr char kSoftOpusRate[] = "_ZNK2nn5codec11OpusDecoder13GetSampleRateEv";
constexpr char kSoftOpusCh[] = "_ZNK2nn5codec11OpusDecoder15GetChannelCountEv";
constexpr char kSoftOpusReset[] = "_ZN2nn5codec11OpusDecoder5ResetEv";
constexpr char kSoftOpusDecInt[] = "_ZN2nn5codec11OpusDecoder17DecodeInterleavedEPmPiPsmPKvm";
constexpr char kSoftOpusDec[] = "_ZN2nn5codec11OpusDecoder6DecodeEPmPiPPsimPKvm";
constexpr char kSoftOpusSetCtx[] = "_ZN2nn5codec11OpusDecoder10SetContextEPKvm";

constexpr char kSoftMsCtor[] = "_ZN2nn5codec22OpusMultiStreamDecoderC1Ev";
constexpr char kSoftMsDtor0[] = "_ZN2nn5codec22OpusMultiStreamDecoderD0Ev";
constexpr char kSoftMsDtor1[] = "_ZN2nn5codec22OpusMultiStreamDecoderD1Ev";
constexpr char kSoftMsWorkSize[] = "_ZNK2nn5codec22OpusMultiStreamDecoder17GetWorkBufferSizeEiiii";
constexpr char kSoftMsIsInit[] = "_ZNK2nn5codec22OpusMultiStreamDecoder13IsInitializedEv";
constexpr char kSoftMsInit[] = "_ZN2nn5codec22OpusMultiStreamDecoder10InitializeEiiiiPKhPvm";
constexpr char kSoftMsFini[] = "_ZN2nn5codec22OpusMultiStreamDecoder8FinalizeEv";
constexpr char kSoftMsRate[] = "_ZNK2nn5codec22OpusMultiStreamDecoder13GetSampleRateEv";
constexpr char kSoftMsCh[] = "_ZNK2nn5codec22OpusMultiStreamDecoder15GetChannelCountEv";
constexpr char kSoftMsTotal[] = "_ZNK2nn5codec22OpusMultiStreamDecoder19GetTotalStreamCountEv";
constexpr char kSoftMsStereo[] = "_ZNK2nn5codec22OpusMultiStreamDecoder20GetStereoStreamCountEv";
constexpr char kSoftMsReset[] = "_ZN2nn5codec22OpusMultiStreamDecoder5ResetEv";
constexpr char kSoftMsDecInt[] = "_ZN2nn5codec22OpusMultiStreamDecoder17DecodeInterleavedEPmPiPsmPKvm";
constexpr char kSoftMsDec[] = "_ZN2nn5codec22OpusMultiStreamDecoder6DecodeEPmPiPPsimPKvm";
constexpr char kSoftMsSetCtx[] = "_ZN2nn5codec22OpusMultiStreamDecoder10SetContextEPKvm";

// ============================================================================
// nn::bcat (local delivery cache via DM_GRID0_BCAT, or offline empty/not-found)
// ============================================================================
bool bcat_valid_name(std::string_view name) {
    if (name.empty() || name.size() > 31 || name == "." || name == "..") return false;
    for (char c : name) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
        if (!ok) return false;
    }
    return true;
}

std::filesystem::path bcat_root_path() {
    std::filesystem::path p = plugins::delivery_folder();
    if (const char *dir = std::getenv("DM_GRID0_BCAT"); p.empty() && dir) p = dir;
    if (p.empty()) return {};
    std::error_code ec;
    if (!std::filesystem::is_directory(p, ec)) return {};
    return p;
}

void bcat_mount(Ctx *ctx) {
    auto &h = boot(ctx);
    const auto root = bcat_root_path();
    if (root.empty()) {
        ctx->x[0] = BcatNotFound;
        return;
    }
    h.services.bcat_mounted.store(true, std::memory_order_relaxed);
    ctx->x[0] = ResOk;
}

void bcat_unmount(Ctx *ctx) {
    boot(ctx).services.bcat_mounted.store(false, std::memory_order_relaxed);
}

void bcat_file_ctor(Ctx *ctx) {
    write_mem(boot(ctx), ctx->x[0], uint64_t{0});
}

void bcat_file_close(Ctx *ctx) {
    auto &h = boot(ctx);
    uint64_t token = 0;
    if (read_mem(h, ctx->x[0], token) && token) {
        std::lock_guard lock(h.services.mutex);
        h.services.bcat_files.erase(token);
        write_mem(h, ctx->x[0], uint64_t{0});
    }
}

uint32_t bcat_file_open_impl(HorizonBoot &h, uint64_t self_addr, std::string_view dir, std::string_view file) {
    uint64_t existing = 0;
    if (!read_mem(h, self_addr, existing) || existing) return ResFail;
    if (!h.services.bcat_mounted.load(std::memory_order_relaxed)) return BcatNotFound;
    if (!bcat_valid_name(dir) || !bcat_valid_name(file)) return BcatNotFound;
    const auto root = bcat_root_path();
    if (root.empty()) return BcatNotFound;
    const auto full = root / std::string(dir) / std::string(file);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(full, ec)) {
        if (h.grid0_account.ready())
            std::fprintf(stderr, "PC GRID0+ BCAT missing %.*s/%.*s\n",
                         int(dir.size()), dir.data(), int(file.size()), file.data());
        return BcatNotFound;
    }
    auto handle = std::make_unique<HorizonServices::BcatFileHandle>();
    handle->stream.open(full, std::ios::binary);
    if (!handle->stream) return BcatNotFound;
    handle->size = static_cast<int64_t>(std::filesystem::file_size(full, ec));
    if (ec) return ResFail;
    if (h.grid0_account.ready())
        std::fprintf(stderr, "PC GRID0+ BCAT opened %.*s/%.*s (%lld bytes)\n",
                     int(dir.size()), dir.data(), int(file.size()), file.data(), static_cast<long long>(handle->size));
    std::lock_guard lock(h.services.mutex);
    const uint64_t tok = h.services.next_bcat_token++;
    h.services.bcat_files.emplace(tok, std::move(handle));
    write_mem(h, self_addr, tok);
    return ResOk;
}

void bcat_file_open_path(Ctx *ctx) {
    auto &h = boot(ctx);
    const std::string path = read_cstr(h, ctx->x[1], 64);
    const auto slash = path.find('/');
    if (slash == std::string::npos) { ctx->x[0] = BcatNotFound; return; }
    ctx->x[0] = bcat_file_open_impl(h, ctx->x[0], std::string_view(path).substr(0, slash),
                                    std::string_view(path).substr(slash + 1));
}

void bcat_file_open_names(Ctx *ctx) {
    auto &h = boot(ctx);
    const std::string dir = read_cstr(h, ctx->x[1], 32);
    const std::string file = read_cstr(h, ctx->x[2], 32);
    ctx->x[0] = bcat_file_open_impl(h, ctx->x[0], dir, file);
}

void bcat_file_read(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t self_addr = ctx->x[0];
    const uint64_t out_addr = ctx->x[1];
    const int64_t offset = static_cast<int64_t>(ctx->x[2]);
    const uint64_t buf_addr = ctx->x[3];
    const uint64_t size = ctx->x[4];
    if (!out_addr) { ctx->x[0] = ResFail; return; }
    write_mem(h, out_addr, uint64_t{0});
    uint64_t token = 0;
    if (!read_mem(h, self_addr, token) || !token || offset < 0) { ctx->x[0] = ResFail; return; }
    if (!size) { ctx->x[0] = ResOk; return; }
    auto dst = h.arena.writable(buf_addr, static_cast<size_t>(size));
    if (dst.size() != size) { ctx->x[0] = ResFail; return; }
    std::lock_guard lock(h.services.mutex);
    const auto it = h.services.bcat_files.find(token);
    if (it == h.services.bcat_files.end()) { ctx->x[0] = ResFail; return; }
    auto &st = it->second->stream;
    st.clear();
    st.seekg(offset);
    if (!st) { ctx->x[0] = ResFail; return; }
    st.read(reinterpret_cast<char *>(dst.data()), static_cast<std::streamsize>(size));
    if (st.bad() || (st.fail() && !st.eof())) { ctx->x[0] = ResFail; return; }
    const uint64_t got = static_cast<uint64_t>(st.gcount());
    write_mem(h, out_addr, got);
    ctx->x[0] = ResOk;
}

void bcat_file_size(Ctx *ctx) {
    auto &h = boot(ctx);
    uint64_t token = 0;
    if (!read_mem(h, ctx->x[0], token) || !token) { ctx->x[0] = 0; return; }
    std::lock_guard lock(h.services.mutex);
    const auto it = h.services.bcat_files.find(token);
    ctx->x[0] = it != h.services.bcat_files.end() ? static_cast<uint64_t>(it->second->size) : 0;
}

void bcat_dir_ctor(Ctx *ctx) { write_mem(boot(ctx), ctx->x[0], uint64_t{0}); }

void bcat_dir_close(Ctx *ctx) {
    auto &h = boot(ctx);
    uint64_t token = 0;
    if (read_mem(h, ctx->x[0], token) && token) {
        std::lock_guard lock(h.services.mutex);
        h.services.bcat_dirs.erase(token);
        write_mem(h, ctx->x[0], uint64_t{0});
    }
}

void bcat_dir_open(Ctx *ctx) {
    auto &h = boot(ctx);
    uint64_t existing = 0;
    if (!read_mem(h, ctx->x[0], existing) || existing) { ctx->x[0] = ResFail; return; }
    if (!h.services.bcat_mounted.load(std::memory_order_relaxed)) { ctx->x[0] = BcatNotFound; return; }
    const std::string name = read_cstr(h, ctx->x[1], 32);
    if (!bcat_valid_name(name)) { ctx->x[0] = BcatNotFound; return; }
    const auto root = bcat_root_path();
    if (root.empty()) { ctx->x[0] = BcatNotFound; return; }
    const auto full = root / name;
    std::error_code ec;
    if (!std::filesystem::is_directory(full, ec)) { ctx->x[0] = BcatNotFound; return; }
    auto dir = std::make_unique<HorizonServices::BcatDirHandle>();
    for (const auto &ent : std::filesystem::directory_iterator(full, ec)) {
        if (ent.is_regular_file(ec) && bcat_valid_name(ent.path().filename().string()))
            dir->entries.push_back(ent.path());
    }
    std::lock_guard lock(h.services.mutex);
    const uint64_t tok = h.services.next_bcat_token++;
    h.services.bcat_dirs.emplace(tok, std::move(dir));
    write_mem(h, ctx->x[0], tok);
    ctx->x[0] = ResOk;
}

void bcat_dir_read(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t self_addr = ctx->x[0];
    const uint64_t count_addr = ctx->x[1];
    const uint64_t out_addr = ctx->x[2];
    const int32_t max_count = static_cast<int32_t>(ctx->x[3]);
    if (!count_addr || max_count < 0 || (max_count > 0 && !out_addr)) { ctx->x[0] = ResFail; return; }
    write_mem(h, count_addr, int32_t{0});
    uint64_t token = 0;
    if (!read_mem(h, self_addr, token) || !token) { ctx->x[0] = BcatNotFound; return; }
    std::lock_guard lock(h.services.mutex);
    const auto it = h.services.bcat_dirs.find(token);
    if (it == h.services.bcat_dirs.end()) { ctx->x[0] = BcatNotFound; return; }
    struct BcatEntry { char name[32]; int64_t size; uint8_t digest[16]; };
    static_assert(sizeof(BcatEntry) == 0x38);
    int32_t written = 0;
    auto &dh = *it->second;
    while (written < max_count && dh.index < dh.entries.size()) {
        const auto &p = dh.entries[dh.index++];
        std::ifstream f(p, std::ios::binary);
        if (!f) continue;
        Md5State md5;
        uint8_t chunk[8192];
        int64_t total = 0;
        while (f) {
            f.read(reinterpret_cast<char *>(chunk), sizeof chunk);
            const auto n = static_cast<size_t>(f.gcount());
            if (!n) break;
            md5.update(chunk, n);
            total += static_cast<int64_t>(n);
        }
        BcatEntry item{};
        const std::string fn = p.filename().string();
        std::memcpy(item.name, fn.data(), std::min<size_t>(fn.size(), 31));
        item.size = total;
        md5.finish(item.digest);
        if (!write_mem(h, out_addr + uint64_t(written) * sizeof(BcatEntry), item)) break;
        ++written;
    }
    write_mem(h, count_addr, written);
    ctx->x[0] = ResOk;
}

void bcat_enumerate(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t count_addr = ctx->x[0];
    const uint64_t out_addr = ctx->x[1];
    const int32_t max_count = static_cast<int32_t>(ctx->x[2]);
    if (!count_addr || max_count < 0 || (max_count > 0 && !out_addr)) { ctx->x[0] = ResFail; return; }
    write_mem(h, count_addr, int32_t{0});
    if (!h.services.bcat_mounted.load(std::memory_order_relaxed)) { ctx->x[0] = BcatNotFound; return; }
    const auto root = bcat_root_path();
    if (root.empty()) { ctx->x[0] = BcatNotFound; return; }
    std::error_code ec;
    int32_t written = 0;
    for (const auto &ent : std::filesystem::directory_iterator(root, ec)) {
        if (written >= max_count) break;
        const std::string fn = ent.path().filename().string();
        if (!ent.is_directory(ec) || !bcat_valid_name(fn)) continue;
        char slot[32]{};
        std::memcpy(slot, fn.data(), std::min<size_t>(fn.size(), 31));
        if (!write_mem(h, out_addr + uint64_t(written) * 32u, slot)) break;
        ++written;
    }
    write_mem(h, count_addr, written);
    ctx->x[0] = ResOk;
}

struct BcatProgress { uint32_t result = ResOk; int32_t status = 0; uint64_t downloaded = 0; };
void bcat_progress_ctor(Ctx *ctx) { write_mem(boot(ctx), ctx->x[0], BcatProgress{}); }
void bcat_progress_status(Ctx *ctx) {
    BcatProgress p{};
    read_mem(boot(ctx), ctx->x[0], p);
    ctx->x[0] = static_cast<uint64_t>(static_cast<uint32_t>(p.status));
}
void bcat_progress_result(Ctx *ctx) {
    BcatProgress p{ResFail};
    read_mem(boot(ctx), ctx->x[0], p);
    ctx->x[0] = p.result;
}
void bcat_progress_downloaded(Ctx *ctx) {
    BcatProgress progress{};
    read_mem(boot(ctx), ctx->x[0], progress);
    ctx->x[0] = progress.downloaded;
}
void bcat_request_sync(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t self_addr = ctx->x[0];
    if (!self_addr || (plugins::delivery_folder().empty() && !std::getenv("DM_GRID0_BCAT_SYNC"))) { ctx->x[0] = ResFail; return; }
    const auto root = bcat_root_path();
    if (root.empty()) { ctx->x[0] = BcatNotFound; return; }
    const std::string name = read_cstr(h, ctx->x[1], 32);
    if (!bcat_valid_name(name)) { ctx->x[0] = BcatNotFound; return; }
    std::error_code ec;
    uint64_t bytes = 0;
    uint32_t files = 0;
    for (std::filesystem::directory_iterator it(root / name, ec), end; !ec && it != end; it.increment(ec)) {
        const bool regular = it->is_regular_file(ec);
        if (ec) break;
        if (!regular || !bcat_valid_name(it->path().filename().string())) continue;
        const auto size = it->file_size(ec);
        if (ec) break;
        if (size > UINT64_MAX - bytes) { ec = std::make_error_code(std::errc::value_too_large); break; }
        bytes += size;
        ++files;
    }
    const bool available = !ec && files != 0;
    if (h.grid0_account.ready()) {
        if (available) std::fprintf(stderr, "PC GRID0+ BCAT %s ready (%u files, %llu bytes)\n",
                                   name.c_str(), files, static_cast<unsigned long long>(bytes));
        else std::fprintf(stderr, "PC GRID0+ BCAT %s unavailable\n", name.c_str());
    }
    if (!write_mem(h, self_addr, BcatProgress{available ? ResOk : BcatNotFound, BcatStatusDone, available ? bytes : 0})) {
        ctx->x[0] = ResFail;
        return;
    }
    ctx->x[0] = ResOk;
}

// ============================================================================
// nn::account AsyncContext & extras
// ============================================================================
void account_ensure_tok_async(Ctx *ctx) {
    auto &h = boot(ctx);
    ctx->x[0] = (ctx->x[0] && grid0_user_handle_ready(h, ctx->x[1])) ? ResOk : ResFail;
}
void account_ac_get_result(Ctx *ctx) {
    auto &h = boot(ctx);
    ctx->x[0] = (ctx->x[0] && h.grid0_account.ready()) ? ResOk : ResFail;
}
void account_ac_get_event(Ctx *ctx) {
    boot(ctx).services.bind_system_event(ctx, ctx->x[1], true, false);
    ctx->x[0] = ResOk;
}
void account_ac_has_done(Ctx *ctx) {
    write_mem(boot(ctx), ctx->x[1], uint8_t{1});
    ctx->x[0] = ResOk;
}
void account_ac_move(Ctx *ctx) {
    // Returns self (already in x0).
}
void account_na_get_buf(Ctx *ctx) {
    if (ctx->x[1]) write_mem(boot(ctx), ctx->x[1], uint64_t{0});
    ctx->x[0] = ResFail;
}

// ============================================================================
// nn::friends (serves atomic GRID0+ friend snapshots & avatars from launcher)
// ============================================================================
struct Grid0Friend {
    uint64_t id;
    uint64_t title;
    uint32_t state;
    uint8_t favorite;
    char nickname[33];
    uint8_t field[0xc0];
    uint8_t reserved[2];
};
static_assert(sizeof(Grid0Friend) == 248);

int read_grid0_friends(std::vector<Grid0Friend> &out) {
    out.clear();
    if (plugins::online()) {
        const auto list = plugins::online_friends();
        if (!list) return -1;
        for (const auto &entry : *list) {
            Grid0Friend f{};
            f.id = entry.account;
            f.title = 0x0100C2500FC20000ull;
            f.state = std::min(entry.state, 2u);
            f.favorite = entry.favorite != 0;
            std::memcpy(f.nickname, entry.name, sizeof f.nickname);
            out.push_back(f);
        }
        return static_cast<int>(out.size());
    }
    const char *path = std::getenv("DM_GRID0_FRIENDS");
    if (!path || !*path) return -1;
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec || (sz % sizeof(Grid0Friend)) != 0 || sz > 300 * sizeof(Grid0Friend)) return -1;
    const size_t count = static_cast<size_t>(sz / sizeof(Grid0Friend));
    out.resize(count);
    if (count > 0) {
        std::ifstream f(path, std::ios::binary);
        if (!f) { out.clear(); return -1; }
        f.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(sz));
        if (static_cast<uint64_t>(f.gcount()) != sz) { out.clear(); return -1; }
        for (auto &rec : out) rec.nickname[32] = '\0';
    }
    return static_cast<int>(count);
}

const Grid0Friend *find_grid0_friend(const std::vector<Grid0Friend> &list, uint64_t id) {
    for (const auto &f : list) {
        if (f.id == id) return &f;
    }
    return nullptr;
}

void write_friend_record(uint8_t out[0x200], const Grid0Friend &f, uint64_t game_program_id) {
    std::memset(out, 0, 0x200);
    std::memcpy(out + 0x00, &f.id, 8);
    const uint64_t prefix = 0x1100000000000000ull;
    std::memcpy(out + 0x08, &prefix, 8);
    std::memcpy(out + 0x10, &f.id, 8);
    std::memcpy(out + 0x18, f.nickname, 32);
    std::memcpy(out + 0x40, out, 16);
    const int64_t online_time = INT64_MAX;
    std::memcpy(out + 0x50, &online_time, 8);
    std::memcpy(out + 0x58, &f.state, 4);
    const uint64_t prog_id = game_program_id ? game_program_id : 0x0100C2500FC20000ull;
    out[0x5c] = (f.state == 2 && f.title == prog_id) ? 1u : 0u;
    std::memcpy(out + 0x60, f.field, 0xc0);
    out[0x120] = f.favorite;
    out[0x128] = 1;
}

void friends_ac_ctor(Ctx *ctx) { write_mem(boot(ctx), ctx->x[0], ResFail); }
void friends_ac_get_event(Ctx *ctx) {
    boot(ctx).services.bind_system_event(ctx, ctx->x[1], true, false);
    ctx->x[0] = ResOk;
}
void friends_ac_has_done(Ctx *ctx) {
    if (!ctx->x[0] || !ctx->x[1]) { ctx->x[0] = ResFail; return; }
    write_mem(boot(ctx), ctx->x[1], uint8_t{1});
    ctx->x[0] = ResOk;
}
void friends_ac_result(Ctx *ctx) {
    uint32_t res = ResFail;
    if (ctx->x[0]) read_mem(boot(ctx), ctx->x[0], res);
    ctx->x[0] = res;
}
void friends_ensure(Ctx *ctx) {
    if (!ctx->x[0]) { ctx->x[0] = ResFail; return; }
    std::vector<Grid0Friend> list;
    const uint32_t res = read_grid0_friends(list) < 0 ? ResFail : ResOk;
    write_mem(boot(ctx), ctx->x[0], res);
    ctx->x[0] = res;
}
void friends_list_ids(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t count_addr = ctx->x[0];
    const uint64_t out_addr = ctx->x[1];
    const int32_t off = static_cast<int32_t>(ctx->x[2]);
    const int32_t n = static_cast<int32_t>(ctx->x[3]);
    if (!count_addr || off < 0 || n < 0 || (n && !out_addr)) { ctx->x[0] = ResFail; return; }
    write_mem(h, count_addr, int32_t{0});
    std::vector<Grid0Friend> list;
    const int total = read_grid0_friends(list);
    if (total < 0) { ctx->x[0] = ResFail; return; }
    int32_t written = 0;
    for (int i = off; i < total && written < n; ++i) {
        write_mem(h, out_addr + uint64_t(written) * 8u, list[static_cast<size_t>(i)].id);
        ++written;
    }
    write_mem(h, count_addr, written);
    ctx->x[0] = ResOk;
}
void friends_profile_list_impl(Ctx *ctx, uint64_t ctx_addr, uint64_t out_addr, uint64_t ids_addr, int32_t n) {
    auto &h = boot(ctx);
    if (!ctx_addr || n < 0 || n > 300 || (n && (!out_addr || !ids_addr))) { ctx->x[0] = ResFail; return; }
    write_mem(h, ctx_addr, ResFail);
    std::vector<Grid0Friend> list;
    if (read_grid0_friends(list) < 0) { ctx->x[0] = ResFail; return; }
    for (int32_t i = 0; i < n; ++i) {
        uint64_t id = 0;
        read_mem(h, ids_addr + uint64_t(i) * 8u, id);
        uint8_t prof[0x100]{};
        if (const auto *f = find_grid0_friend(list, id)) {
            std::memcpy(prof, &f->id, 8);
            std::memcpy(prof + 8, f->nickname, 33);
            prof[0xd0] = 1;
        }
        auto dst = h.arena.writable(out_addr + uint64_t(i) * 0x100u, 0x100);
        if (dst.size() == 0x100) std::memcpy(dst.data(), prof, 0x100);
    }
    write_mem(h, ctx_addr, ResOk);
    ctx->x[0] = ResOk;
}
void friends_get_profile_list(Ctx *ctx) {
    friends_profile_list_impl(ctx, ctx->x[0], ctx->x[1], ctx->x[2], static_cast<int32_t>(ctx->x[3]));
}
void friends_get_profile_list_uid(Ctx *ctx) {
    friends_profile_list_impl(ctx, ctx->x[0], ctx->x[1], ctx->x[3], static_cast<int32_t>(ctx->x[4]));
}
void friends_update_info_impl(Ctx *ctx, uint64_t out_addr, uint64_t ids_addr, int32_t n) {
    auto &h = boot(ctx);
    if (n < 0 || n > 300 || (n && (!out_addr || !ids_addr))) { ctx->x[0] = ResFail; return; }
    std::vector<Grid0Friend> list;
    if (read_grid0_friends(list) < 0) { ctx->x[0] = ResFail; return; }
    for (int32_t i = 0; i < n; ++i) {
        uint64_t id = 0;
        read_mem(h, ids_addr + uint64_t(i) * 8u, id);
        uint8_t rec[0x200]{};
        if (const auto *f = find_grid0_friend(list, id)) write_friend_record(rec, *f, h.program_id);
        auto dst = h.arena.writable(out_addr + uint64_t(i) * 0x200u, 0x200);
        if (dst.size() == 0x200) std::memcpy(dst.data(), rec, 0x200);
    }
    ctx->x[0] = ResOk;
}
void friends_update_info(Ctx *ctx) {
    friends_update_info_impl(ctx, ctx->x[0], ctx->x[1], static_cast<int32_t>(ctx->x[2]));
}
void friends_update_info_uid(Ctx *ctx) {
    friends_update_info_impl(ctx, ctx->x[0], ctx->x[2], static_cast<int32_t>(ctx->x[3]));
}
void friends_list_empty_fail(Ctx *ctx) {
    if (ctx->x[0]) write_mem(boot(ctx), ctx->x[0], int32_t{0});
    ctx->x[0] = ResFail;
}
void friends_blocked_ok(Ctx *ctx) {
    if (ctx->x[0]) write_mem(boot(ctx), ctx->x[0], int32_t{0});
    ctx->x[0] = ResOk;
}
void friends_profile_image(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t self_addr = ctx->x[0];
    const uint64_t count_addr = ctx->x[1];
    const uint64_t out_addr = ctx->x[2];
    const uint64_t cap = ctx->x[3];
    if (!self_addr || !count_addr) { ctx->x[0] = ResFail; return; }
    write_mem(h, count_addr, uint64_t{0});
    const char *folder = std::getenv("DM_GRID0_IMAGES");
    if (!folder || !*folder) { ctx->x[0] = ResOk; return; }
    uint8_t valid_flag = 0;
    uint64_t id = 0;
    if (!read_mem(h, self_addr + 0x128, valid_flag) || !valid_flag || !read_mem(h, self_addr + 0x10, id)) {
        ctx->x[0] = ResOk;
        return;
    }
    char name[32]{};
    std::snprintf(name, sizeof(name), "%016llx.jpg", static_cast<unsigned long long>(id));
    const auto path = std::filesystem::path(folder) / name;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) { ctx->x[0] = ResOk; return; }
    const auto sz = std::filesystem::file_size(path, ec);
    if (!ec && sz > 0 && sz <= 0x40000 && sz <= cap && out_addr) {
        std::ifstream f(path, std::ios::binary);
        auto dst = h.arena.writable(out_addr, static_cast<size_t>(sz));
        if (f && dst.size() == sz) {
            f.read(reinterpret_cast<char *>(dst.data()), static_cast<std::streamsize>(sz));
            if (static_cast<uint64_t>(f.gcount()) == sz) write_mem(h, count_addr, static_cast<uint64_t>(sz));
        }
    }
    ctx->x[0] = ResOk;
}
void friends_list_avail(Ctx *ctx) {
    std::vector<Grid0Friend> list;
    const uint8_t avail = read_grid0_friends(list) >= 0 ? 1u : 0u;
    if (ctx->x[0]) write_mem(boot(ctx), ctx->x[0], avail);
    ctx->x[0] = ResOk;
}
void friends_nq_event(Ctx *ctx) {
    auto &h = boot(ctx);
    ctx->x[0] = h.services.get_or_create_event_object(ctx, h.services.ev_friends_notify, false);
}
void friends_inv_event(Ctx *ctx) {
    auto &h = boot(ctx);
    ctx->x[0] = h.services.get_or_create_event_object(ctx, h.services.ev_friends_invite, false);
}

// ============================================================================
// nn::nfp / nn::nfc (amiibo)
// ============================================================================
void nfc_init(Ctx *ctx) { boot(ctx).services.nfc_state.store(1, std::memory_order_relaxed); }
void nfc_fini(Ctx *ctx) { boot(ctx).services.nfc_state.store(0, std::memory_order_relaxed); }
void nfc_get_state(Ctx *ctx) { ctx->x[0] = static_cast<uint64_t>(boot(ctx).services.nfc_state.load(std::memory_order_relaxed)); }

void nfp_init(Ctx *ctx) { boot(ctx).services.nfp_lib_state.store(1, std::memory_order_relaxed); }
void nfp_fini(Ctx *ctx) { boot(ctx).services.nfp_lib_state.store(0, std::memory_order_relaxed); }
void nfp_lib_state(Ctx *ctx) { ctx->x[0] = static_cast<uint64_t>(boot(ctx).services.nfp_lib_state.load(std::memory_order_relaxed)); }
void nfp_attach_avail(Ctx *ctx) { boot(ctx).services.bind_system_event(ctx, ctx->x[0], false, false); }
void nfp_attach_tag_ev(Ctx *ctx) {
    boot(ctx).services.bind_system_event(ctx, ctx->x[0], false, false);
    ctx->x[0] = ResOk;
}
void nfp_list_devices(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t out = ctx->x[0], count_addr = ctx->x[1];
    const int32_t max_n = static_cast<int32_t>(ctx->x[2]);
    int32_t n = 0;
    if (max_n >= 1 && out) {
        const uint64_t dev = 0x4e465030ull; // 'NFP0'
        write_mem(h, out, dev);
        n = 1;
    }
    if (count_addr) write_mem(h, count_addr, n);
    ctx->x[0] = ResOk;
}
void nfp_get_npad_id(Ctx *ctx) {
    if (ctx->x[0]) write_mem(boot(ctx), ctx->x[0], uint32_t{0}); // Player 1
    ctx->x[0] = ResOk;
}
void nfp_start_detect(Ctx *ctx) {
    boot(ctx).services.nfp_dev_state.store(1, std::memory_order_relaxed);
    ctx->x[0] = ResOk;
}
void nfp_stop_detect(Ctx *ctx) {
    boot(ctx).services.nfp_dev_state.store(0, std::memory_order_relaxed);
    ctx->x[0] = ResOk;
}
void nfp_device_state(Ctx *ctx) {
    ctx->x[0] = static_cast<uint64_t>(boot(ctx).services.nfp_dev_state.load(std::memory_order_relaxed));
}
void nfp_no_tag(Ctx *ctx) { ctx->x[0] = NfpResTagNotFound; }
void nfp_get_area(Ctx *ctx) {
    if (ctx->x[1]) write_mem(boot(ctx), ctx->x[1], uint64_t{0});
    ctx->x[0] = NfpResTagNotFound;
}
void nfp_nick_settings(Ctx *ctx) {
    if (ctx->x[1]) write_mem(boot(ctx), ctx->x[1], uint8_t{0});
    ctx->x[0] = NfpResTagNotFound;
}

// ============================================================================
// nn::ldn (local wireless - offline)
// ============================================================================
void ldn_attach_event(Ctx *ctx) { boot(ctx).services.bind_system_event(ctx, ctx->x[0], false, false); }
void ldn_scan(Ctx *ctx) {
    if (ctx->x[1]) write_mem(boot(ctx), ctx->x[1], int32_t{0});
    ctx->x[0] = ResFail;
}
void ldn_get_ip(Ctx *ctx) {
    auto &h = boot(ctx);
    if (ctx->x[0]) write_mem(h, ctx->x[0], uint32_t{0});
    if (ctx->x[1]) write_mem(h, ctx->x[1], uint32_t{0});
    ctx->x[0] = ResFail;
}

// ============================================================================
// nn::nifm / nn::nsd
// ============================================================================
void nifm_submit(Ctx *ctx) { boot(ctx).services.nifm_hold.store(1, std::memory_order_relaxed); }
void nifm_cancel(Ctx *ctx) { boot(ctx).services.nifm_hold.store(0, std::memory_order_relaxed); }
void nifm_on_hold(Ctx *ctx) {
    auto &hold = boot(ctx).services.nifm_hold;
    int h = hold.load(std::memory_order_relaxed);
    while (h > 0 && !hold.compare_exchange_weak(h, h - 1, std::memory_order_relaxed)) {}
    ctx->x[0] = h > 0 ? 1 : 0;
}
void nifm_get_ip(Ctx *ctx) {
    if (ctx->x[0]) write_mem(boot(ctx), ctx->x[0], uint32_t{0});
    ctx->x[0] = ResFail;
}
void nifm_get_ip_config(Ctx *ctx) {
    auto &h = boot(ctx);
    for (int i = 0; i < 5; ++i)
        if (ctx->x[i]) write_mem(h, ctx->x[i], uint32_t{0});
    ctx->x[0] = ResFail;
}

void nsd_get_env_id(Ctx *ctx) {
    auto out = boot(ctx).arena.writable(ctx->x[0], 8);
    if (out.size() == 8) {
        std::fill(out.begin(), out.end(), uint8_t{0});
        std::memcpy(out.data(), "lp1", 3);
    }
    ctx->x[0] = ResOk;
}
void nsd_resolve(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t out_addr = ctx->x[0], in_addr = ctx->x[1];
    if (!out_addr || !in_addr) { ctx->x[0] = ResFail; return; }
    const std::string input = read_cstr(h, in_addr, 256);
    char resolved[256]{};
    size_t written = 0;
    for (char c : input) {
        if (written >= sizeof(resolved) - 1) break;
        if (c != '%') {
            resolved[written++] = c;
            continue;
        }
        constexpr std::string_view env = "lp1";
        const size_t n = std::min(env.size(), sizeof(resolved) - 1 - written);
        std::memcpy(resolved + written, env.data(), n);
        written += n;
    }
    auto out = h.arena.writable(out_addr, sizeof resolved);
    if (out.size() == sizeof resolved) std::memcpy(out.data(), resolved, sizeof resolved);
    ctx->x[0] = ResOk;
}

// ============================================================================
// nn::socket / nnsocket* (offline BSD + process-local EventFd)
// ============================================================================
void sk_get_errno(Ctx *ctx) { ctx->x[0] = static_cast<uint64_t>(static_cast<uint32_t>(t_socket_errno)); }
void sk_set_errno(Ctx *ctx) { t_socket_errno = static_cast<int32_t>(ctx->x[0]); }
void sk_fail_enetdown(Ctx *ctx) {
    t_socket_errno = SkEnetdown;
    ctx->x[0] = static_cast<uint64_t>(-1ll);
}
void sk_gai_fail(Ctx *ctx) {
    if (ctx->x[3]) write_mem(boot(ctx), ctx->x[3], uint64_t{0});
    t_socket_errno = SkEnetdown;
    ctx->x[0] = SkEaiFail;
}
void sk_gai_strerror(Ctx *ctx) {
    auto &h = boot(ctx);
    std::lock_guard lock(h.services.mutex);
    if (!h.services.str_gai_unavailable) {
        constexpr char msg[] = "network unavailable";
        const uint64_t a = h.services.alloc_guest(h, sizeof msg, 8);
        auto dst = h.arena.writable(a, sizeof msg);
        if (dst.size() == sizeof msg) std::memcpy(dst.data(), msg, sizeof msg);
        h.services.str_gai_unavailable = a;
    }
    ctx->x[0] = h.services.str_gai_unavailable;
}

void sk_eventfd(Ctx *ctx) {
    auto &h = boot(ctx);
    std::lock_guard lock(h.services.mutex);
    for (int i = 0; i < HorizonServices::MaxEventFds; ++i) {
        if (!h.services.eventfds[i].used) {
            h.services.eventfds[i] = {true, ctx->x[0], static_cast<uint32_t>(ctx->x[1])};
            ctx->x[0] = static_cast<uint64_t>(i);
            return;
        }
    }
    t_socket_errno = SkEinval;
    ctx->x[0] = static_cast<uint64_t>(-1ll);
}

void sk_eventfd_read(Ctx *ctx) {
    auto &h = boot(ctx);
    const int fd = static_cast<int>(ctx->x[0]);
    const uint64_t out_addr = ctx->x[1];
    std::lock_guard lock(h.services.mutex);
    if (fd < 0 || fd >= HorizonServices::MaxEventFds || !h.services.eventfds[fd].used) {
        t_socket_errno = SkEbadf;
        ctx->x[0] = static_cast<uint64_t>(-1ll);
        return;
    }
    auto &slot = h.services.eventfds[fd];
    if (slot.count == 0) {
        t_socket_errno = SkEagain;
        ctx->x[0] = static_cast<uint64_t>(-1ll);
        return;
    }
    const uint64_t val = slot.count;
    slot.count = 0;
    if (out_addr) write_mem(h, out_addr, val);
    ctx->x[0] = 0;
}

void sk_eventfd_write(Ctx *ctx) {
    auto &h = boot(ctx);
    const int fd = static_cast<int>(ctx->x[0]);
    const uint64_t add = ctx->x[1];
    std::lock_guard lock(h.services.mutex);
    if (fd < 0 || fd >= HorizonServices::MaxEventFds || !h.services.eventfds[fd].used) {
        t_socket_errno = SkEbadf;
        ctx->x[0] = static_cast<uint64_t>(-1ll);
        return;
    }
    h.services.eventfds[fd].count += add;
    ctx->x[0] = 0;
}

void sk_close(Ctx *ctx) {
    auto &h = boot(ctx);
    const int fd = static_cast<int>(ctx->x[0]);
    std::lock_guard lock(h.services.mutex);
    if (fd >= 0 && fd < HorizonServices::MaxEventFds && h.services.eventfds[fd].used) {
        h.services.eventfds[fd] = {};
        ctx->x[0] = 0;
        return;
    }
    t_socket_errno = SkEbadf;
    ctx->x[0] = static_cast<uint64_t>(-1ll);
}

void sk_poll(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t pfds_addr = ctx->x[0];
    const uint64_t nfds = ctx->x[1];
    const int32_t timeout_ms = static_cast<int32_t>(ctx->x[2]);
    struct PollFd { int32_t fd; int16_t events; int16_t revents; };
    int ready = 0;
    {
        std::lock_guard lock(h.services.mutex);
        for (uint64_t i = 0; i < nfds && i < 64; ++i) {
            PollFd p{};
            if (!read_mem(h, pfds_addr + i * sizeof(PollFd), p)) break;
            p.revents = 0;
            if (p.fd >= 0 && p.fd < HorizonServices::MaxEventFds && h.services.eventfds[p.fd].used) {
                if ((p.events & 1) && h.services.eventfds[p.fd].count > 0) p.revents |= 1;
                if (p.events & 4) p.revents |= 4;
            } else if (p.fd >= 0) {
                p.revents = 0x20; // POLLNVAL
            }
            if (p.revents) ++ready;
            write_mem(h, pfds_addr + i * sizeof(PollFd), p);
        }
    }
    if (!ready && timeout_ms != 0) {
        const int64_t ms = timeout_ms < 0 ? 10 : std::min<int32_t>(timeout_ms, 50);
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }
    ctx->x[0] = static_cast<uint64_t>(ready);
}

// ============================================================================
// nn::ssl
// ============================================================================
void ssl_imp_fail(Ctx *ctx) {
    if (ctx->x[1]) write_mem(boot(ctx), ctx->x[1], uint64_t{0});
    ctx->x[0] = ResFail;
}
void ssl_out_zero_fail(Ctx *ctx) {
    if (ctx->x[0]) write_mem(boot(ctx), ctx->x[0], uint64_t{0});
    ctx->x[0] = ResFail;
}
void ssl_bi_bufsize(Ctx *ctx) {
    if (ctx->x[0]) write_mem(boot(ctx), ctx->x[0], uint32_t{0});
    ctx->x[0] = ResFail;
}
void ssl_last_err(Ctx *ctx) {
    if (ctx->x[1]) write_mem(boot(ctx), ctx->x[1], ResFail);
    ctx->x[0] = ResFail;
}

// ============================================================================
// nn::time (complete)
// ============================================================================
int64_t host_posix_now() {
    if (const char *ft = std::getenv("DM_FIXED_TIME"); ft && *ft)
        return std::strtoll(ft, nullptr, 0);
    return static_cast<int64_t>(std::time(nullptr));
}

int64_t host_steady_sec() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - start).count();
}

struct SteadyTimePoint { int64_t sec; char uuid[16]; };
static_assert(sizeof(SteadyTimePoint) == 0x18);
constexpr char kSteadyUuid[16] = {'d','m','h','o','s','t','-','s','t','e','a','d','y','-','0','1'};

struct CalendarTime { int16_t year; int8_t mon, day, hour, min, sec, pad; };
struct CalendarAdditionalInfo { uint32_t wday, yday; char tzname[8]; uint32_t dst; int32_t offset; };
static_assert(sizeof(CalendarTime) == 8 && sizeof(CalendarAdditionalInfo) == 0x18);

void fill_local_calendar(int64_t posix, CalendarTime &ct, CalendarAdditionalInfo &ai) {
    std::time_t t = static_cast<std::time_t>(posix);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
    const char *zone = "LOC";
    int32_t gmtoff = 0;
#else
    localtime_r(&t, &tm);
    const char *zone = tm.tm_zone ? tm.tm_zone : "UTC";
    int32_t gmtoff = static_cast<int32_t>(tm.tm_gmtoff);
#endif
    ct = {static_cast<int16_t>(tm.tm_year + 1900), static_cast<int8_t>(tm.tm_mon + 1),
          static_cast<int8_t>(tm.tm_mday), static_cast<int8_t>(tm.tm_hour),
          static_cast<int8_t>(tm.tm_min), static_cast<int8_t>(tm.tm_sec), 0};
    ai = {};
    ai.wday = static_cast<uint32_t>(tm.tm_wday);
    ai.yday = static_cast<uint32_t>(tm.tm_yday);
    std::memcpy(ai.tzname, zone, std::min<size_t>(std::strlen(zone), sizeof(ai.tzname) - 1));
    ai.dst = tm.tm_isdst > 0 ? 1u : 0u;
    ai.offset = gmtoff;
}

void time_get_posix(Ctx *ctx) {
    write_mem(boot(ctx), ctx->x[0], host_posix_now());
    ctx->x[0] = ResOk;
}
void time_now(Ctx *ctx) { ctx->x[0] = static_cast<uint64_t>(host_posix_now()); }
void time_steady_now(Ctx *ctx) { ctx->x[0] = static_cast<uint64_t>(host_steady_sec()); }
void time_get_steady(Ctx *ctx) {
    SteadyTimePoint pt{host_steady_sec(), {}};
    std::memcpy(pt.uuid, kSteadyUuid, 16);
    write_mem(boot(ctx), ctx->x[0], pt);
    ctx->x[0] = ResOk;
}
void time_to_time_t(Ctx *ctx) {
    int64_t tp = 0;
    read_mem(boot(ctx), ctx->x[0], tp);
    ctx->x[0] = static_cast<uint64_t>(tp);
}
void time_get_timespec_real(Ctx *ctx) {
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const int64_t ts[2] = {ns / 1'000'000'000ll, ns % 1'000'000'000ll};
    write_mem(boot(ctx), ctx->x[0], ts);
    ctx->x[0] = 0;
}
void time_get_timespec_mono(Ctx *ctx) {
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const int64_t ts[2] = {ns / 1'000'000'000ll, ns % 1'000'000'000ll};
    write_mem(boot(ctx), ctx->x[0], ts);
    ctx->x[0] = 0;
}
void time_get_context(Ctx *ctx) {
    auto &h = boot(ctx);
    std::lock_guard lock(h.services.mutex);
    if (!h.services.clock_ctx_made) {
        const int64_t s = host_steady_sec();
        const int64_t off = host_posix_now() - s;
        std::memcpy(h.services.clock_ctx, &off, 8);
        std::memcpy(h.services.clock_ctx + 8, &s, 8);
        std::memcpy(h.services.clock_ctx + 16, kSteadyUuid, 16);
        h.services.clock_ctx_made = true;
    }
    if (auto dst = h.arena.writable(ctx->x[0], 0x20); dst.size() == 0x20)
        std::memcpy(dst.data(), h.services.clock_ctx, 0x20);
    ctx->x[0] = ResOk;
}
void time_get_location(Ctx *ctx) {
    auto out = boot(ctx).arena.writable(ctx->x[0], 0x24);
    if (out.size() == 0x24) {
        std::fill(out.begin(), out.end(), uint8_t{0});
        std::memcpy(out.data(), "UTC", 4);
    }
    ctx->x[0] = ResOk;
}
void time_to_calendar_utc(Ctx *ctx) {
    int64_t posix = 0;
    read_mem(boot(ctx), ctx->x[0], posix);
    std::time_t t = static_cast<std::time_t>(posix);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    ctx->x[0] = static_cast<uint64_t>(static_cast<uint16_t>(tm.tm_year + 1900))
        | (static_cast<uint64_t>(static_cast<uint8_t>(tm.tm_mon + 1)) << 16)
        | (static_cast<uint64_t>(static_cast<uint8_t>(tm.tm_mday)) << 24)
        | (static_cast<uint64_t>(static_cast<uint8_t>(tm.tm_hour)) << 32)
        | (static_cast<uint64_t>(static_cast<uint8_t>(tm.tm_min)) << 40)
        | (static_cast<uint64_t>(static_cast<uint8_t>(tm.tm_sec)) << 48);
}
void time_to_calendar(Ctx *ctx) {
    auto &h = boot(ctx);
    int64_t posix = 0;
    read_mem(h, ctx->x[2], posix);
    CalendarTime ct{};
    CalendarAdditionalInfo ai{};
    fill_local_calendar(posix, ct, ai);
    if (ctx->x[0]) write_mem(h, ctx->x[0], ct);
    if (ctx->x[1]) write_mem(h, ctx->x[1], ai);
    ctx->x[0] = ResOk;
}
void time_to_posix_local(Ctx *ctx) {
    auto &h = boot(ctx);
    CalendarTime ct{};
    read_mem(h, ctx->x[3], ct);
    std::tm tm{};
    tm.tm_year = ct.year - 1900;
    tm.tm_mon = ct.mon - 1;
    tm.tm_mday = ct.day;
    tm.tm_hour = ct.hour;
    tm.tm_min = ct.min;
    tm.tm_sec = ct.sec;
    tm.tm_isdst = -1;
    const int64_t t = static_cast<int64_t>(std::mktime(&tm));
    const int32_t max_n = static_cast<int32_t>(ctx->x[2]);
    if (ctx->x[0]) write_mem(h, ctx->x[0], int32_t{max_n > 0 ? 1 : 0});
    if (max_n > 0 && ctx->x[1]) write_mem(h, ctx->x[1], t);
    ctx->x[0] = ResOk;
}
void time_to_posix_utc(Ctx *ctx) {
    CalendarTime ct{};
    read_mem(boot(ctx), ctx->x[0], ct);
    std::tm tm{};
    tm.tm_year = ct.year - 1900;
    tm.tm_mon = ct.mon - 1;
    tm.tm_mday = ct.day;
    tm.tm_hour = ct.hour;
    tm.tm_min = ct.min;
    tm.tm_sec = ct.sec;
#ifdef _WIN32
    const int64_t t = static_cast<int64_t>(_mkgmtime(&tm));
#else
    const int64_t t = static_cast<int64_t>(timegm(&tm));
#endif
    ctx->x[0] = static_cast<uint64_t>(t);
}
template<uint8_t SnapType>
void time_create_snapshot(Ctx *ctx) {
    auto &h = boot(ctx);
    uint8_t s[0xd0]{};
    const int64_t now = host_posix_now();
    SteadyTimePoint tp{host_steady_sec(), {}};
    std::memcpy(tp.uuid, kSteadyUuid, 16);
    {
        std::lock_guard lock(h.services.mutex);
        if (!h.services.clock_ctx_made) {
            const int64_t off = now - tp.sec;
            std::memcpy(h.services.clock_ctx, &off, 8);
            std::memcpy(h.services.clock_ctx + 8, &tp, 0x18);
            h.services.clock_ctx_made = true;
        }
        std::memcpy(s + 0x00, h.services.clock_ctx, 0x20);
        std::memcpy(s + 0x20, h.services.clock_ctx, 0x20);
    }
    std::memcpy(s + 0x40, &now, 8);
    std::memcpy(s + 0x48, &now, 8);
    CalendarTime ct{};
    CalendarAdditionalInfo ai{};
    fill_local_calendar(now, ct, ai);
    std::memcpy(s + 0x50, &ct, 8);
    std::memcpy(s + 0x58, &ct, 8);
    std::memcpy(s + 0x60, &ai, 0x18);
    std::memcpy(s + 0x78, &ai, 0x18);
    std::memcpy(s + 0x90, &tp, 0x18);
    std::memcpy(s + 0xa8, "UTC", 4);
    s[0xcd] = SnapType;
    if (auto dst = h.arena.writable(ctx->x[0], 0xd0); dst.size() == 0xd0)
        std::memcpy(dst.data(), s, 0xd0);
    ctx->x[0] = ResOk;
}
void time_span_between(Ctx *ctx) {
    auto &h = boot(ctx);
    const auto a = h.arena.readable_prefix(ctx->x[1], 0xd0);
    const auto b = h.arena.readable_prefix(ctx->x[2], 0xd0);
    if (a.size() != 0xd0 || b.size() != 0xd0) { ctx->x[0] = 0; return; }
    auto i64 = [](std::span<const uint8_t> s, size_t off) {
        int64_t v = 0; std::memcpy(&v, s.data() + off, 8); return v;
    };
    int64_t sec = 0;
    if (std::memcmp(a.data() + 0x98, b.data() + 0x98, 16) == 0)
        sec = i64(b, 0x90) - i64(a, 0x90);
    else if (i64(a, 0x48) && i64(b, 0x48))
        sec = i64(b, 0x48) - i64(a, 0x48);
    else { ctx->x[0] = 0; return; }
    write_mem(h, ctx->x[0], sec * 1'000'000'000ll);
    ctx->x[0] = 1;
}
void time_user_diff(Ctx *ctx) {
    auto &h = boot(ctx);
    const auto a = h.arena.readable_prefix(ctx->x[0], 0xd0);
    const auto b = h.arena.readable_prefix(ctx->x[1], 0xd0);
    if (a.size() != 0xd0 || b.size() != 0xd0) { ctx->x[0] = 0; return; }
    if (std::memcmp(a.data() + 0x10, b.data() + 0x10, 16) != 0 || (a[0xcc] && b[0xcc])) {
        ctx->x[0] = 0; return;
    }
    int64_t oa = 0, ob = 0;
    std::memcpy(&oa, a.data(), 8);
    std::memcpy(&ob, b.data(), 8);
    ctx->x[0] = static_cast<uint64_t>((ob - oa) * 1'000'000'000ll);
}
void time_netclock_start(Ctx *ctx) {
    auto &h = boot(ctx);
    (void)h.services.get_or_create_event_object(ctx, h.services.ev_netclock, true);
    ctx->x[0] = ResOk;
}
void time_netclock_event(Ctx *ctx) {
    auto &h = boot(ctx);
    ctx->x[0] = h.services.get_or_create_event_object(ctx, h.services.ev_netclock, true);
}
void time_netclock_result(Ctx *ctx) {
    ctx->x[0] = grid0_online(boot(ctx)) ? ResOk : ResFail;
}
void time_netclock_accurate(Ctx *ctx) {
    ctx->x[0] = grid0_online(boot(ctx)) ? 1u : 0u;
}
void pctl_free_comm(Ctx *ctx) {
    ctx->x[0] = grid0_online(boot(ctx)) ? 1u : 0u;
}

// ============================================================================
// Native host libc memory/string accelerators (avoids AOT-lifted byte loops)
// ============================================================================
void libc_memmove(Ctx *ctx) {
    const uint64_t dst = ctx->x[0];
    const uint64_t src = ctx->x[1];
    const uint64_t n = ctx->x[2];
    if (!n || dst == src) return;
    const auto mem = boot(ctx).arena.bytes();
    if (dst < mem.size() && n <= mem.size() - dst && src < mem.size() && n <= mem.size() - src) {
        std::memmove(mem.data() + dst, mem.data() + src, static_cast<size_t>(n));
    }
}

void libc_memset(Ctx *ctx) {
    const uint64_t dst = ctx->x[0];
    const int val = static_cast<int>(ctx->x[1] & 0xffu);
    const uint64_t n = ctx->x[2];
    if (!n) return;
    const auto mem = boot(ctx).arena.bytes();
    if (dst < mem.size() && n <= mem.size() - dst) {
        std::memset(mem.data() + dst, val, static_cast<size_t>(n));
    }
}

void libc_memcmp(Ctx *ctx) {
    const uint64_t a = ctx->x[0];
    const uint64_t b = ctx->x[1];
    const uint64_t n = ctx->x[2];
    if (!n || a == b) { ctx->x[0] = 0; return; }
    const auto mem = boot(ctx).arena.bytes();
    if (a < mem.size() && n <= mem.size() - a && b < mem.size() && n <= mem.size() - b) {
        const int r = std::memcmp(mem.data() + a, mem.data() + b, static_cast<size_t>(n));
        ctx->x[0] = static_cast<uint64_t>(static_cast<int64_t>(r));
        return;
    }
    ctx->x[0] = 0;
}

void libc_strlen(Ctx *ctx) {
    const uint64_t s = ctx->x[0];
    const auto mem = boot(ctx).arena.bytes();
    if (s >= mem.size()) { ctx->x[0] = 0; return; }
    const auto *p = mem.data() + s;
    const size_t max_n = mem.size() - static_cast<size_t>(s);
    const void *z = std::memchr(p, 0, max_n);
    ctx->x[0] = z ? static_cast<uint64_t>(static_cast<const uint8_t *>(z) - p) : 0;
}

// ============================================================================
// nn::swkbd::ShowKeyboard (UTF-8 / UTF-16 + DM_KBD env var)
// ============================================================================
size_t utf8_to_utf16(const char *s, size_t max_units, uint16_t *out, size_t cap) {
    size_t o = 0;
    const auto *p = reinterpret_cast<const uint8_t *>(s);
    while (*p) {
        uint32_t c;
        int k = *p < 0x80 ? 1 : *p < 0xE0 ? 2 : *p < 0xF0 ? 3 : 4;
        c = k == 1 ? *p : k == 2 ? (*p & 31u) : k == 3 ? (*p & 15u) : (*p & 7u);
        for (int j = 1; j < k; ++j) {
            if ((p[j] & 0xC0) != 0x80) { k = j; break; }
            c = (c << 6) | (p[j] & 63u);
        }
        const size_t need = c >= 0x10000 ? 2 : 1;
        if (o + need > max_units || o + need + 1 > cap) break;
        if (need == 2) {
            c -= 0x10000;
            out[o++] = static_cast<uint16_t>(0xD800u | (c >> 10));
            out[o++] = static_cast<uint16_t>(0xDC00u | (c & 0x3FFu));
        } else {
            out[o++] = static_cast<uint16_t>(c);
        }
        p += k;
    }
    if (cap) out[o] = 0;
    return o;
}

size_t utf16_to_utf8(const uint16_t *s, size_t n, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; i < n && s[i]; ++i) {
        uint32_t c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
        char b[4];
        int k;
        if (c < 0x80) { b[0] = static_cast<char>(c); k = 1; }
        else if (c < 0x800) { b[0] = static_cast<char>(0xC0 | (c >> 6)); b[1] = static_cast<char>(0x80 | (c & 63)); k = 2; }
        else if (c < 0x10000) {
            b[0] = static_cast<char>(0xE0 | (c >> 12));
            b[1] = static_cast<char>(0x80 | ((c >> 6) & 63));
            b[2] = static_cast<char>(0x80 | (c & 63));
            k = 3;
        } else {
            b[0] = static_cast<char>(0xF0 | (c >> 18));
            b[1] = static_cast<char>(0x80 | ((c >> 12) & 63));
            b[2] = static_cast<char>(0x80 | ((c >> 6) & 63));
            b[3] = static_cast<char>(0x80 | (c & 63));
            k = 4;
        }
        if (o + size_t(k) + 1 > cap) break;
        std::memcpy(out + o, b, static_cast<size_t>(k));
        o += static_cast<size_t>(k);
    }
    if (cap) out[o] = 0;
    return o;
}

void swkbd_show(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t out_addr = ctx->x[0];
    const uint64_t arg_addr = ctx->x[1];
    const char *text = std::getenv("DM_KBD");
    if (!text) {
        // Default to player nickname when DM_KBD isn't set, or cancel if DM_KBD_CANCEL=1.
        if (std::getenv("DM_KBD_CANCEL")) {
            ctx->x[0] = SwkbdResultCanceled;
            return;
        }
        const char *nick = std::getenv("DM_NICK");
        text = (nick && *nick) ? nick : "Player";
    }
    int32_t maxlen = 0;
    uint8_t is_utf8 = 0;
    read_mem(h, arg_addr + 0x3ac, maxlen);
    read_mem(h, arg_addr + 0x3bd, is_utf8);
    uint64_t buf_addr = 0, cap = 0;
    read_mem(h, out_addr, buf_addr);
    read_mem(h, out_addr + 8, cap);
    if (buf_addr && cap) {
        auto dst = h.arena.writable(buf_addr, static_cast<size_t>(cap));
        if (dst.size() == cap) {
            std::fill(dst.begin(), dst.end(), uint8_t{0});
            uint16_t u16[1003]{};
            const size_t n = utf8_to_utf16(text, maxlen > 0 ? static_cast<size_t>(maxlen) : 1002u, u16, 1003);
            if (is_utf8) {
                utf16_to_utf8(u16, n, reinterpret_cast<char *>(dst.data()), static_cast<size_t>(cap));
            } else {
                const size_t copy_bytes = (n + 1) * 2 <= cap ? n * 2 : (cap >= 2 ? (cap / 2 - 1) * 2 : 0);
                if (copy_bytes) std::memcpy(dst.data(), u16, copy_bytes);
            }
        }
    }
    std::fprintf(stderr, "PC swkbd::ShowKeyboard -> '%s'\n", text);
    ctx->x[0] = ResOk;
}

// ============================================================================
// nn::hid::ShowControllerSupport / nn::ngc / nn::pdm / nn::err / nn::ec / nn::aoc
// ============================================================================
void hid_show_controller_support(Ctx *ctx) {
    auto &h = boot(ctx);
    if (ctx->x[0]) {
        const int32_t info[2] = {1, 0}; // 1 connected player, NpadId::No1 (0)
        write_mem(h, ctx->x[0], info);
    }
    ctx->x[0] = ResOk;
}

void ngc_check_profanity(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t masks_addr = ctx->x[1];
    const uint64_t count = ctx->x[4];
    if (masks_addr && count) {
        auto dst = h.arena.writable(masks_addr, static_cast<size_t>(count) * 4u);
        if (!dst.empty()) std::fill(dst.begin(), dst.end(), uint8_t{0});
    }
    ctx->x[0] = ResOk;
}

void ngc_mask_profanity(Ctx *ctx) {
    if (ctx->x[1]) write_mem(boot(ctx), ctx->x[1], int32_t{0});
    ctx->x[0] = ResOk;
}

void ngc_check_cn(Ctx *ctx) {
    if (ctx->x[0]) write_mem(boot(ctx), ctx->x[0], uint8_t{0});
    ctx->x[0] = ResOk;
}

void pdm_query_stats(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t out_addr = ctx->x[0];
    const uint64_t ids_addr = ctx->x[2];
    const int32_t count = static_cast<int32_t>(ctx->x[3]);
    for (int32_t i = 0; out_addr && ids_addr && i < count; ++i) {
        uint64_t id = 0;
        if (!read_mem(h, ids_addr + uint64_t(i) * 8u, id)) break;
        const uint64_t rec[3] = {id, 0, 0};
        write_mem(h, out_addr + uint64_t(i) * 24u, rec);
    }
    ctx->x[0] = ResOk;
}

void aoc_count(Ctx *ctx) {
    ctx->x[0] = static_cast<uint64_t>(boot(ctx).romfs.aoc_count());
}

void aoc_list(Ctx *ctx) {
    const uint64_t out_addr = ctx->x[0];
    const int32_t offset = static_cast<int32_t>(ctx->x[1]);
    const int32_t count = static_cast<int32_t>(ctx->x[2]);
    if (!out_addr || offset < 0 || count <= 0) {
        ctx->x[0] = 0;
        return;
    }
    const auto indices = boot(ctx).romfs.aoc_indices();
    if (static_cast<size_t>(offset) >= indices.size()) {
        ctx->x[0] = 0;
        return;
    }
    const int32_t avail = static_cast<int32_t>(indices.size()) - offset;
    const int32_t written = std::min(avail, count);
    auto out = boot(ctx).arena.writable(out_addr, static_cast<size_t>(written) * sizeof(int32_t));
    if (out.size() != static_cast<size_t>(written) * sizeof(int32_t)) {
        ctx->x[0] = 0;
        return;
    }
    for (int32_t i = 0; i < written; ++i) {
        const int32_t idx = indices[static_cast<size_t>(offset + i)];
        std::memcpy(out.data() + static_cast<size_t>(i) * sizeof(int32_t), &idx, sizeof(int32_t));
    }
    ctx->x[0] = static_cast<uint64_t>(written);
}

void aoc_list_changed_event(Ctx *ctx) {
    boot(ctx).services.bind_system_event(ctx, ctx->x[0], false, false);
}

void ec_get_purchased_event(Ctx *ctx) {
    auto &h = boot(ctx);
    ctx->x[0] = h.services.get_or_create_event_object(ctx, h.services.ev_ec_purchased, false);
}

void err_show_log(Ctx *ctx) {
    std::fprintf(stderr, "PC nn::err::ShowError suppressed (x0=0x%llx)\n",
                 static_cast<unsigned long long>(ctx->x[0]));
}

void err_show_result(Ctx *ctx) {
    const uint32_t res = static_cast<uint32_t>(ctx->x[0]);
    const uint32_t mod = res & 0x1ffu;
    const uint32_t desc = (res >> 9) & 0x1fffu;
    std::fprintf(stderr, "PC nn::err::ShowError(Result=0x%08x -> %04u-%04u) suppressed\n",
                 res, 2000u + mod, desc);
}

void err_show_code(Ctx *ctx) {
    const uint32_t cat = static_cast<uint32_t>(ctx->x[0] & 0xffffffffu);
    const uint32_t num = static_cast<uint32_t>(ctx->x[0] >> 32);
    std::fprintf(stderr, "PC nn::err::ShowError(ErrorCode=%04u-%04u, raw=0x%llx) suppressed\n",
                 cat, num, static_cast<unsigned long long>(ctx->x[0]));
}

void err_show_variant(Ctx *ctx) {
    auto &h = boot(ctx);
    uint32_t w[4]{};
    if (ctx->x[0]) read_mem(h, ctx->x[0], w);
    const uint32_t res = w[1];
    const uint32_t mod = res & 0x1ffu;
    const uint32_t desc = (res >> 9) & 0x1fffu;
    std::fprintf(stderr, "PC nn::err::ShowError(Variant @0x%llx: type=%u w1=0x%08x w2=0x%08x w3=0x%08x -> %04u-%04u) suppressed\n",
                 static_cast<unsigned long long>(ctx->x[0]), w[0], w[1], w[2], w[3], 2000u + mod, desc);
}

void err_show_app(Ctx *ctx) {
    auto &h = boot(ctx);
    uint32_t code = 0;
    if (ctx->x[0]) read_mem(h, ctx->x[0], code);
    const std::string msg = ctx->x[0] ? read_cstr(h, ctx->x[0] + 8, 256) : std::string{};
    std::fprintf(stderr, "PC nn::err::ShowApplicationError(code=%u, msg='%s') suppressed\n", code, msg.c_str());
}

// ============================================================================
// nn::crypto::GenerateCryptographicallyRandomBytes & nn::diag
// ============================================================================
void crypto_random_bytes(Ctx *ctx) {
    auto &h = boot(ctx);
    auto dst = h.arena.writable(ctx->x[0], static_cast<size_t>(ctx->x[1]));
    if (dst.empty()) return;
    std::random_device rd;
    size_t i = 0;
    while (i + 4 <= dst.size()) {
        const uint32_t v = rd();
        std::memcpy(dst.data() + i, &v, 4);
        i += 4;
    }
    if (i < dst.size()) {
        const uint32_t v = rd();
        std::memcpy(dst.data() + i, &v, dst.size() - i);
    }
}

void diag_put_impl(Ctx *ctx) {
    if (!std::getenv("DM_PC_GAME_LOG")) return;
    auto &h = boot(ctx);
    const size_t n = std::min<size_t>(static_cast<size_t>(ctx->x[2]), 1024);
    const auto bytes = h.arena.readable_prefix(ctx->x[1], n);
    size_t len = bytes.size();
    while (len > 0 && (bytes[len - 1] == '\n' || bytes[len - 1] == '\0')) --len;
    if (len) std::fprintf(stderr, "[game] %.*s\n", static_cast<int>(len), reinterpret_cast<const char *>(bytes.data()));
}

void diag_get_symbol_name(Ctx *ctx) {
    if (ctx->x[0] && ctx->x[1]) write_mem(boot(ctx), ctx->x[0], uint8_t{0});
    ctx->x[0] = 0;
}

void diag_abort_impl(Ctx *ctx) {
    auto &h = boot(ctx);
    uint32_t res = 0;
    if (ctx->x[0]) read_mem(h, ctx->x[0], res);
    std::ostringstream msg;
    msg << "[RED] Guest nn::diag::detail::AbortImpl (Result 0x" << std::hex << res
        << ", LR 0x" << ctx->x[30];
    uint64_t frame = ctx->x[29];
    for (unsigned depth = 0; frame && depth < 12; ++depth) {
        if (h.arena.writable(frame, 16).empty()) break;
        msg << " <- 0x" << ld<uint64_t>(frame + 8);
        const auto next = ld<uint64_t>(frame);
        if (next <= frame) break;
        frame = next;
    }
    msg << ')';
    throw std::runtime_error(msg.str());
}

void diag_abort_void(Ctx *ctx) {
    ctx->x[0] = 0;
    diag_abort_impl(ctx);
}

// nn::album::SaveScreenshot(const void* image, size_t size, ImageSize, [ImageOrientation,]
// AlbumReportOption) and SaveAndShareScreenshot (same first four, then the user and a comment).
// The 12.0.1 sdk's SaveScreenshot (sdk+0x1cd120) aborts unless ImageSize is 0 and size is at
// least width * height * 4 of that size, 1280x720: the image is linear RGBA8. It is written as a
// PNG to <save>/album/, named by the local time, and the call succeeds. The orientation is only
// logged: the image is kept as the game drew it.

template<bool HasOrientation> void album_save_screenshot(Ctx *ctx) {
    auto &h = boot(ctx);
    const uint64_t image = ctx->x[0];
    const uint64_t size = ctx->x[1];
    const uint32_t image_size = static_cast<uint32_t>(ctx->x[2]);
    const uint32_t orientation = HasOrientation ? static_cast<uint32_t>(ctx->x[3]) & 3u : 0u;
    constexpr uint32_t width = 1280, height = 720;
    constexpr uint64_t need = uint64_t(width) * height * 4;
    if (image_size != 0 || size < need) {
        std::fprintf(stderr, "[RED] nn::album::SaveScreenshot: image size %u with %llu bytes is not 1280x720 RGBA8\n",
                     image_size, static_cast<unsigned long long>(size));
        ctx->x[0] = ResFail;
        return;
    }
    const auto pixels = h.arena.readable_prefix(image, need);
    if (pixels.size() != need) {
        std::fprintf(stderr, "[RED] nn::album::SaveScreenshot: the image at 0x%llx is not readable\n",
                     static_cast<unsigned long long>(image));
        ctx->x[0] = ResFail;
        return;
    }
    const auto png = encode_png_rgba(pixels.data(), width, height);
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char name[64];
    std::snprintf(name, sizeof name, "%04d%02d%02d-%02d%02d%02d-%03d.png", tm.tm_year + 1900, tm.tm_mon + 1,
                  tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, int(ms));
    const auto dir = h.romfs.save_root() / "album";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const auto path = dir / name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(png.data()), static_cast<std::streamsize>(png.size()));
    if (png.empty() || !out.flush()) {
        out.close();
        std::filesystem::remove(path, ec);
        std::fprintf(stderr, "[RED] nn::album::SaveScreenshot: could not write %s\n", path.string().c_str());
        ctx->x[0] = ResFail;
        return;
    }
    start_call_trace();
    std::fprintf(stderr, "[PC album] screenshot saved to %s%s\n", path.string().c_str(),
                 orientation ? " (the game asked for a rotation; saved unrotated)" : "");
    ctx->x[0] = ResOk;
}

struct OverrideEntry {
    std::string_view name;
    GuestFn fn;
};

constexpr OverrideEntry kOverrides[] = {
    // nn::codec (HardwareOpusDecoder C interface -> SDK software OpusDecoder)
    {"_ZN2nn5codec36GetHardwareOpusDecoderWorkBufferSizeEiii", codec_hw_work_size},
    {"_ZN2nn5codec36GetHardwareOpusDecoderWorkBufferSizeEii", codec_hw_work_size},
    {"_ZN2nn5codec29InitializeHardwareOpusDecoderEPNS0_23HardwareOpusDecoderTypeEiiPvmi", codec_hw_init},
    {"_ZN2nn5codec27FinalizeHardwareOpusDecoderEPNS0_23HardwareOpusDecoderTypeE", codec_hw_fini},
    {"_ZN2nn5codec32GetHardwareOpusDecoderSampleRateEPKNS0_23HardwareOpusDecoderTypeE", codec_hw_rate},
    {"_ZN2nn5codec34GetHardwareOpusDecoderChannelCountEPKNS0_23HardwareOpusDecoderTypeE", codec_hw_channels},
    {"_ZN2nn5codec24ResetHardwareOpusDecoderEPNS0_23HardwareOpusDecoderTypeE", codec_hw_reset},
    {"_ZN2nn5codec33DecodeOpusInterleavedWithHardwareEPNS0_23HardwareOpusDecoderTypeEPmPiPsmPKvm", codec_hw_decode},
    // nn::codec (HardwareOpusMultiStreamDecoder C interface -> SDK software)
    {"_ZN2nn5codec47GetHardwareOpusMultiStreamDecoderWorkBufferSizeEiiii", codec_ms_work_size},
    {"_ZN2nn5codec47GetHardwareOpusMultiStreamDecoderWorkBufferSizeEiiiii", codec_ms_work_size},
    {"_ZN2nn5codec40InitializeHardwareOpusMultiStreamDecoderEPNS0_34HardwareOpusMultiStreamDecoderTypeEiiiiPKhPvmi", codec_ms_init},
    {"_ZN2nn5codec38FinalizeHardwareOpusMultiStreamDecoderEPNS0_34HardwareOpusMultiStreamDecoderTypeE", codec_ms_fini},
    {"_ZN2nn5codec43GetHardwareOpusMultiStreamDecoderSampleRateEPKNS0_34HardwareOpusMultiStreamDecoderTypeE", codec_ms_rate},
    {"_ZN2nn5codec45GetHardwareOpusMultiStreamDecoderChannelCountEPKNS0_34HardwareOpusMultiStreamDecoderTypeE", codec_ms_channels},
    {"_ZN2nn5codec49GetHardwareOpusMultiStreamDecoderTotalStreamCountEPKNS0_34HardwareOpusMultiStreamDecoderTypeE", codec_ms_total},
    {"_ZN2nn5codec50GetHardwareOpusMultiStreamDecoderStereoStreamCountEPKNS0_34HardwareOpusMultiStreamDecoderTypeE", codec_ms_stereo},
    {"_ZN2nn5codec35ResetHardwareOpusMultiStreamDecoderEPNS0_34HardwareOpusMultiStreamDecoderTypeE", codec_ms_reset},
    {"_ZN2nn5codec44DecodeOpusMultiStreamInterleavedWithHardwareEPNS0_34HardwareOpusMultiStreamDecoderTypeEPmPiPsmPKvm", codec_ms_decode},
    {"_ZN2nn5codec47GetHardwareOpusMultiStreamDecoderProcessingTimeEPKNS0_34HardwareOpusMultiStreamDecoderTypeE", ret_ok},
    // nn::codec C++ class aliases
    {"_ZN2nn5codec19HardwareOpusDecoderC1Ei", codec_cpp_forward<kSoftOpusCtor>},
    {"_ZN2nn5codec19HardwareOpusDecoderC2Ei", codec_cpp_forward<kSoftOpusCtor>},
    {"_ZN2nn5codec19HardwareOpusDecoderD0Ev", codec_cpp_forward<kSoftOpusDtor0>},
    {"_ZN2nn5codec19HardwareOpusDecoderD1Ev", codec_cpp_forward<kSoftOpusDtor1>},
    {"_ZN2nn5codec19HardwareOpusDecoderD2Ev", codec_cpp_forward<kSoftOpusDtor1>},
    {"_ZNK2nn5codec19HardwareOpusDecoder17GetWorkBufferSizeEii", codec_cpp_forward<kSoftOpusWorkSize>},
    {"_ZNK2nn5codec19HardwareOpusDecoder13IsInitializedEv", codec_cpp_forward<kSoftOpusIsInit>},
    {"_ZN2nn5codec19HardwareOpusDecoder10InitializeEiiPvm", codec_cpp_forward<kSoftOpusInit>},
    {"_ZN2nn5codec19HardwareOpusDecoder8FinalizeEv", codec_cpp_forward<kSoftOpusFini>},
    {"_ZNK2nn5codec19HardwareOpusDecoder13GetSampleRateEv", codec_cpp_forward<kSoftOpusRate>},
    {"_ZNK2nn5codec19HardwareOpusDecoder15GetChannelCountEv", codec_cpp_forward<kSoftOpusCh>},
    {"_ZN2nn5codec19HardwareOpusDecoder5ResetEv", codec_cpp_forward<kSoftOpusReset>},
    {"_ZN2nn5codec19HardwareOpusDecoder17DecodeInterleavedEPmPiPsmPKvm", codec_cpp_forward<kSoftOpusDecInt>},
    {"_ZN2nn5codec19HardwareOpusDecoder6DecodeEPmPiPPsimPKvm", codec_cpp_forward<kSoftOpusDec>},
    {"_ZN2nn5codec19HardwareOpusDecoder10SetContextEPKvm", codec_cpp_forward<kSoftOpusSetCtx>},
    {"_ZN2nn5codec30HardwareOpusMultiStreamDecoderC1Ei", codec_cpp_forward<kSoftMsCtor>},
    {"_ZN2nn5codec30HardwareOpusMultiStreamDecoderC2Ei", codec_cpp_forward<kSoftMsCtor>},
    {"_ZN2nn5codec30HardwareOpusMultiStreamDecoderD0Ev", codec_cpp_forward<kSoftMsDtor0>},
    {"_ZN2nn5codec30HardwareOpusMultiStreamDecoderD1Ev", codec_cpp_forward<kSoftMsDtor1>},
    {"_ZN2nn5codec30HardwareOpusMultiStreamDecoderD2Ev", codec_cpp_forward<kSoftMsDtor1>},
    {"_ZNK2nn5codec30HardwareOpusMultiStreamDecoder17GetWorkBufferSizeEiiii", codec_cpp_forward<kSoftMsWorkSize>},
    {"_ZNK2nn5codec30HardwareOpusMultiStreamDecoder13IsInitializedEv", codec_cpp_forward<kSoftMsIsInit>},
    {"_ZN2nn5codec30HardwareOpusMultiStreamDecoder10InitializeEiiiiPKhPvm", codec_cpp_forward<kSoftMsInit>},
    {"_ZN2nn5codec30HardwareOpusMultiStreamDecoder8FinalizeEv", codec_cpp_forward<kSoftMsFini>},
    {"_ZNK2nn5codec30HardwareOpusMultiStreamDecoder13GetSampleRateEv", codec_cpp_forward<kSoftMsRate>},
    {"_ZNK2nn5codec30HardwareOpusMultiStreamDecoder15GetChannelCountEv", codec_cpp_forward<kSoftMsCh>},
    {"_ZNK2nn5codec30HardwareOpusMultiStreamDecoder19GetTotalStreamCountEv", codec_cpp_forward<kSoftMsTotal>},
    {"_ZNK2nn5codec30HardwareOpusMultiStreamDecoder20GetStereoStreamCountEv", codec_cpp_forward<kSoftMsStereo>},
    {"_ZN2nn5codec30HardwareOpusMultiStreamDecoder5ResetEv", codec_cpp_forward<kSoftMsReset>},
    {"_ZN2nn5codec30HardwareOpusMultiStreamDecoder17DecodeInterleavedEPmPiPsmPKvm", codec_cpp_forward<kSoftMsDecInt>},
    {"_ZN2nn5codec30HardwareOpusMultiStreamDecoder6DecodeEPmPiPPsimPKvm", codec_cpp_forward<kSoftMsDec>},
    {"_ZN2nn5codec30HardwareOpusMultiStreamDecoder10SetContextEPKvm", codec_cpp_forward<kSoftMsSetCtx>},

    // nn::bcat
    {"_ZN2nn4bcat10InitializeEv", ret_void},
    {"_ZN2nn4bcat25MountDeliveryCacheStorageEv", bcat_mount},
    {"_ZN2nn4bcat27UnmountDeliveryCacheStorageEv", bcat_unmount},
    {"_ZN2nn4bcat17DeliveryCacheFileC1Ev", bcat_file_ctor},
    {"_ZN2nn4bcat17DeliveryCacheFileD1Ev", bcat_file_close},
    {"_ZN2nn4bcat17DeliveryCacheFile5CloseEv", bcat_file_close},
    {"_ZN2nn4bcat17DeliveryCacheFile4OpenEPKc", bcat_file_open_path},
    {"_ZN2nn4bcat17DeliveryCacheFile4OpenERKNS0_13DirectoryNameERKNS0_8FileNameE", bcat_file_open_names},
    {"_ZN2nn4bcat17DeliveryCacheFile4ReadEPmlPvm", bcat_file_read},
    {"_ZN2nn4bcat17DeliveryCacheFile7GetSizeEv", bcat_file_size},
    {"_ZN2nn4bcat22DeliveryCacheDirectoryC1Ev", bcat_dir_ctor},
    {"_ZN2nn4bcat22DeliveryCacheDirectoryD1Ev", bcat_dir_close},
    {"_ZN2nn4bcat22DeliveryCacheDirectory5CloseEv", bcat_dir_close},
    {"_ZN2nn4bcat22DeliveryCacheDirectory4OpenEPKc", bcat_dir_open},
    {"_ZN2nn4bcat22DeliveryCacheDirectory4ReadEPiPNS0_27DeliveryCacheDirectoryEntryEi", bcat_dir_read},
    {"_ZN2nn4bcat31EnumerateDeliveryCacheDirectoryEPiPNS0_13DirectoryNameEi", bcat_enumerate},
    {"_ZN2nn4bcat21DeliveryCacheProgressC1Ev", bcat_progress_ctor},
    {"_ZN2nn4bcat21DeliveryCacheProgressD1Ev", ret_void},
    {"_ZN2nn4bcat24RequestSyncDeliveryCacheEPNS0_21DeliveryCacheProgressEPKc", bcat_request_sync},
    {"_ZN2nn4bcat21DeliveryCacheProgress6UpdateEv", ret_void},
    {"_ZNK2nn4bcat21DeliveryCacheProgress9GetStatusEv", bcat_progress_status},
    {"_ZNK2nn4bcat21DeliveryCacheProgress9GetResultEv", bcat_progress_result},
    {"_ZNK2nn4bcat21DeliveryCacheProgress18GetWholeDownloadedEv", bcat_progress_downloaded},

    // nn::account AsyncContext & extras
    {"_ZN2nn7account44EnsureNetworkServiceAccountIdTokenCacheAsyncEPNS0_12AsyncContextERKNS0_10UserHandleE", account_ensure_tok_async},
    {"_ZN2nn7account12AsyncContext14GetSystemEventEPNS_2os11SystemEventE", account_ac_get_event},
    {"_ZN2nn7account12AsyncContext9GetResultEv", account_ac_get_result},
    {"_ZN2nn7account12AsyncContext6CancelEv", ret_ok},
    {"_ZN2nn7account12AsyncContext7HasDoneEPb", account_ac_has_done},
    {"_ZN2nn7account12AsyncContextD1Ev", ret_void},
    {"_ZN2nn7account12AsyncContextaSEOS1_", account_ac_move},
    {"_ZN2nn7account40ShowLicenseRequirementsForNetworkServiceERKNS0_10UserHandleE", ret_fail},
    {"_ZN2nn7account27StoreSaveDataThumbnailImageERKNS0_3UidEPKvm", ret_ok},
    {"_ZN2nn7account28DeleteSaveDataThumbnailImageERKNS0_3UidE", ret_ok},
    {"_ZN2nn7account42NintendoAccountAuthorizationRequestContextC1Ev", ret_void},
    {"_ZN2nn7account42NintendoAccountAuthorizationRequestContextD1Ev", ret_void},
    {"_ZN2nn7account41CreateNintendoAccountAuthorizationRequestEPNS0_42NintendoAccountAuthorizationRequestContextERKNS0_10UserHandleERKNS0_45NintendoAccountAuthorizationRequestParametersEPvm", ret_fail},
    {"_ZN2nn7account42NintendoAccountAuthorizationRequestContext14GetSystemEventEPNS_2os11SystemEventE", account_ac_get_event},
    {"_ZN2nn7account42NintendoAccountAuthorizationRequestContext34GetResultWithInteractionIfRequiredEv", ret_fail},
    {"_ZN2nn7account42NintendoAccountAuthorizationRequestContext10GetIdTokenEPmPcm", account_na_get_buf},
    {"_ZN2nn7account42NintendoAccountAuthorizationRequestContext20GetAuthorizationCodeEPmPcm", account_na_get_buf},
    {"_ZN2nn7account42NintendoAccountAuthorizationRequestContext8GetStateEPmPcm", account_na_get_buf},

    // nn::friends
    {"_ZN2nn7friends10InitializeEv", ret_void},
    {"_ZN2nn7friends12SetAllocatorEPFPvmEPFvS1_mE", ret_void},
    {"_ZN2nn7friends12AsyncContextC1Ev", friends_ac_ctor},
    {"_ZN2nn7friends12AsyncContextD1Ev", ret_void},
    {"_ZN2nn7friends12AsyncContext14GetSystemEventEPNS_2os11SystemEventE", friends_ac_get_event},
    {"_ZN2nn7friends12AsyncContext7HasDoneEPb", friends_ac_has_done},
    {"_ZNK2nn7friends12AsyncContext9GetResultEv", friends_ac_result},
    {"_ZN2nn7friends25EnsureFriendListAvailableEPNS0_12AsyncContextE", friends_ensure},
    {"_ZN2nn7friends25EnsureFriendListAvailableEPNS0_12AsyncContextERKNS_7account3UidE", friends_ensure},
    {"_ZN2nn7friends13GetFriendListEPiPNS_7account23NetworkServiceAccountIdEiiRKNS0_12FriendFilterE", friends_list_ids},
    {"_ZN2nn7friends13GetFriendListEPiPNS0_6FriendEiiRKNS0_12FriendFilterE", friends_list_empty_fail},
    {"_ZN2nn7friends13GetFriendListEPiPNS0_6FriendERKNS_7account3UidEiiRKNS0_12FriendFilterE", friends_list_empty_fail},
    {"_ZN2nn7friends18GetBlockedUserListEPiPNS_7account23NetworkServiceAccountIdEii", friends_blocked_ok},
    {"_ZN2nn7friends18GetBlockedUserListEPiPNS_7account23NetworkServiceAccountIdERKNS2_3UidEii", friends_list_empty_fail},
    {"_ZN2nn7friends14GetProfileListEPNS0_12AsyncContextEPNS0_7ProfileEPKNS_7account23NetworkServiceAccountIdEi", friends_get_profile_list},
    {"_ZN2nn7friends14GetProfileListEPNS0_12AsyncContextEPNS0_7ProfileERKNS_7account3UidEPKNS5_23NetworkServiceAccountIdEi", friends_get_profile_list_uid},
    {"_ZN2nn7friends16UpdateFriendInfoEPNS0_6FriendEPKNS_7account23NetworkServiceAccountIdEi", friends_update_info},
    {"_ZN2nn7friends16UpdateFriendInfoEPNS0_6FriendERKNS_7account3UidEPKNS3_23NetworkServiceAccountIdEi", friends_update_info_uid},
    {"_ZNK2nn7friends6Friend15GetProfileImageEPmPvm", friends_profile_image},
    {"_ZN2nn7friends27CheckFriendListAvailabilityEPbRKNS_7account3UidE", friends_list_avail},
    {"_ZN2nn7friends14AddPlayHistoryERKNS0_26PlayHistoryRegistrationKeyERKNS0_15InAppScreenNameES6_", ret_fail},
    {"_ZN2nn7friends14AddPlayHistoryERKNS_7account3UidERKNS0_26PlayHistoryRegistrationKeyERKNS0_15InAppScreenNameESA_", ret_fail},
    {"_ZN2nn7friends29GetPlayHistoryRegistrationKeyEPNS0_26PlayHistoryRegistrationKeyERKNS_7account3UidEb", ret_fail},
    {"_ZN2nn7friends29GetPlayHistoryRegistrationKeyEPNS0_26PlayHistoryRegistrationKeyEb", ret_fail},
    {"_ZN2nn7friends17NotificationQueueC1Ev", ret_void},
    {"_ZN2nn7friends17NotificationQueueD1Ev", ret_void},
    {"_ZN2nn7friends17NotificationQueue10InitializeERKNS_7account3UidE", ret_fail},
    {"_ZN2nn7friends17NotificationQueue14GetSystemEventEv", friends_nq_event},
    {"_ZN2nn7friends17NotificationQueue3PopEPNS0_16NotificationInfoE", ret_fail},
    {"_ZN2nn7friends36GetFriendInvitationNotificationEventEv", friends_inv_event},
    {"_ZN2nn7friends38TryPopFriendInvitationNotificationInfoEPNS_7account3UidEPmPvm", ret_ok},
    {"_ZN2nn7friends21StartFriendInvitationERKNS_7account3UidEiRKNS0_35FriendInvitationGameModeDescriptionEPKvm", ret_fail},
    {"_ZN2nn7friends28StartSendingFriendInvitationERKNS_7account3UidEPKNS1_23NetworkServiceAccountIdEiRKNS0_35FriendInvitationGameModeDescriptionEPKvm", ret_fail},
    {"_ZN2nn7friends18ShowUserDetailInfoERKNS_7account3UidERKNS1_23NetworkServiceAccountIdERKNS0_15InAppScreenNameESA_", ret_fail},
    {"_ZN2nn7friends14ShowFriendListERKNS_7account3UidE", ret_fail},
    {"_ZN2nn7friends19ShowBlockedUserListERKNS_7account3UidE", ret_fail},
    {"_ZN2nn7friends29ShowReceivedFriendRequestListERKNS_7account3UidE", ret_fail},
    {"_ZN2nn7friends23StartFacedFriendRequestERKNS_7account3UidE", ret_fail},
    {"_ZN2nn7friends25StartSendingFriendRequestERKNS_7account3UidERKNS1_23NetworkServiceAccountIdERKNS0_15InAppScreenNameESA_", ret_fail},
    {"_ZN2nn7friends33ShowMethodsOfSendingFriendRequestERKNS_7account3UidE", ret_fail},
    {"_ZN2nn7friends28DeclareOpenOnlinePlaySessionERKNS_7account3UidE", ret_fail},
    {"_ZN2nn7friends29DeclareCloseOnlinePlaySessionERKNS_7account3UidE", ret_fail},
    {"_ZN2nn7friends12UserPresence10InitializeERKNS_7account3UidE", ret_ok},
    {"_ZN2nn7friends12UserPresence14SetDescriptionEPKc", ret_ok},
    {"_ZN2nn7friends12UserPresence6CommitEv", ret_ok},

    // nn::nfc & nn::nfp
    {"_ZN2nn3nfc10InitializeEv", nfc_init},
    {"_ZN2nn3nfc8FinalizeEv", nfc_fini},
    {"_ZN2nn3nfc8GetStateEv", nfc_get_state},
    {"_ZN2nn3nfc12IsNfcEnabledEv", ret_ok},
    {"_ZN2nn3nfp10InitializeEv", nfp_init},
    {"_ZN2nn3nfp37InitializeWithExtendedApplicationAreaEv", nfp_init},
    {"_ZN2nn3nfp8FinalizeEv", nfp_fini},
    {"_ZN2nn3nfp8GetStateEv", nfp_lib_state},
    {"_ZN2nn3nfp29AttachAvailabilityChangeEventEPNS_2os15SystemEventTypeE", nfp_attach_avail},
    {"_ZN2nn3nfp19AttachActivateEventEPNS_2os15SystemEventTypeERKNS0_12DeviceHandleE", nfp_attach_tag_ev},
    {"_ZN2nn3nfp21AttachDeactivateEventEPNS_2os15SystemEventTypeERKNS0_12DeviceHandleE", nfp_attach_tag_ev},
    {"_ZN2nn3nfp11ListDevicesEPNS0_12DeviceHandleEPii", nfp_list_devices},
    {"_ZN2nn3nfp9GetNpadIdEPjRKNS0_12DeviceHandleE", nfp_get_npad_id},
    {"_ZN2nn3nfp14StartDetectionERKNS0_12DeviceHandleE", nfp_start_detect},
    {"_ZN2nn3nfp13StopDetectionERKNS0_12DeviceHandleE", nfp_stop_detect},
    {"_ZN2nn3nfp14GetDeviceStateERKNS0_12DeviceHandleE", nfp_device_state},
    {"_ZN2nn3nfp10GetTagInfoEPNS0_7TagInfoERKNS0_12DeviceHandleE", nfp_no_tag},
    {"_ZN2nn3nfp12GetModelInfoEPNS0_9ModelInfoERKNS0_12DeviceHandleE", nfp_no_tag},
    {"_ZN2nn3nfp5MountERKNS0_12DeviceHandleENS0_9ModelTypeENS0_11MountTargetE", nfp_no_tag},
    {"_ZN2nn3nfp5MountERKNS0_12DeviceHandleENS0_9ModelTypeE", nfp_no_tag},
    {"_ZN2nn3nfp7UnmountERKNS0_12DeviceHandleE", nfp_no_tag},
    {"_ZN2nn3nfp13GetCommonInfoEPNS0_10CommonInfoERKNS0_12DeviceHandleE", nfp_no_tag},
    {"_ZN2nn3nfp15GetRegisterInfoEPNS0_12RegisterInfoERKNS0_12DeviceHandleE", nfp_no_tag},
    {"_ZN2nn3nfp5FlushERKNS0_12DeviceHandleE", nfp_no_tag},
    {"_ZN2nn3nfp19OpenApplicationAreaERKNS0_12DeviceHandleEj", nfp_no_tag},
    {"_ZN2nn3nfp18GetApplicationAreaEPvPmRKNS0_12DeviceHandleEm", nfp_get_area},
    {"_ZN2nn3nfp18SetApplicationAreaERKNS0_12DeviceHandleEPKvm", nfp_no_tag},
    {"_ZN2nn3nfp21CreateApplicationAreaERKNS0_12DeviceHandleERKNS0_25ApplicationAreaCreateInfoE", nfp_no_tag},
    {"_ZN2nn3nfp23RecreateApplicationAreaERKNS0_12DeviceHandleERKNS0_25ApplicationAreaCreateInfoE", nfp_no_tag},
    {"_ZN2nn3nfp26GetExtendedApplicationAreaEPvPmRKNS0_12DeviceHandleEm", nfp_get_area},
    {"_ZN2nn3nfp26SetExtendedApplicationAreaERKNS0_12DeviceHandleEPKvm", nfp_no_tag},
    {"_ZN2nn3nfp30GetExtendedApplicationAreaInfoEPNS0_27ExtendedApplicationAreaInfoERKNS0_12DeviceHandleE", nfp_no_tag},
    {"_ZN2nn3nfp7RestoreERKNS0_12DeviceHandleE", nfp_no_tag},
    {"_ZN2nn3nfp13StartRestorerEPNS0_12DeviceHandleERKNS0_24AmiiboSettingsStartParamERKNS0_7TagInfoE", nfp_no_tag},
    {"_ZN2nn3nfp19StartGameDataEraserEPNS0_12DeviceHandleERKNS0_24AmiiboSettingsStartParamERKNS0_7TagInfoE", nfp_no_tag},
    {"_ZN2nn3nfp29StartNicknameAndOwnerSettingsEPNS0_12DeviceHandleEPbPNS0_12RegisterInfoERKNS0_24AmiiboSettingsStartParamERKNS0_7TagInfoE", nfp_nick_settings},
    {"_ZN2nn3nfp29StartNicknameAndOwnerSettingsEPNS0_12DeviceHandleEPbPNS0_12RegisterInfoERKNS0_24AmiiboSettingsStartParamERKNS0_7TagInfoERKS4_", nfp_nick_settings},

    // nn::ldn
    {"_ZN2nn3ldn10InitializeEv", ret_fail},
    {"_ZN2nn3ldn8FinalizeEv", ret_void},
    {"_ZN2nn3ldn8GetStateEv", ret_ok},
    {"_ZN2nn3ldn22AttachStateChangeEventEPNS_2os15SystemEventTypeE", ldn_attach_event},
    {"_ZN2nn3ldn11OpenStationEv", ret_fail},
    {"_ZN2nn3ldn12CloseStationEv", ret_fail},
    {"_ZN2nn3ldn15OpenAccessPointEv", ret_fail},
    {"_ZN2nn3ldn16CloseAccessPointEv", ret_fail},
    {"_ZN2nn3ldn10DisconnectEv", ret_fail},
    {"_ZN2nn3ldn14DestroyNetworkEv", ret_fail},
    {"_ZN2nn3ldn4ScanEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi", ldn_scan},
    {"_ZN2nn3ldn11ScanPrivateEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi", ldn_scan},
    {"_ZN2nn3ldn13CreateNetworkERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_10UserConfigE", ret_fail},
    {"_ZN2nn3ldn20CreateNetworkPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiPKNS0_12AddressEntryE", ret_fail},
    {"_ZN2nn3ldn7ConnectERKNS0_11NetworkInfoERKNS0_14SecurityConfigERKNS0_10UserConfigEiNS0_13ConnectOptionE", ret_fail},
    {"_ZN2nn3ldn14ConnectPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiNS0_13ConnectOptionE", ret_fail},
    {"_ZN2nn3ldn14GetNetworkInfoEPNS0_11NetworkInfoE", ret_fail},
    {"_ZN2nn3ldn14GetIpv4AddressEPNS0_11Ipv4AddressEPNS0_10SubnetMaskE", ldn_get_ip},
    {"_ZN2nn3ldn20GetSecurityParameterEPNS0_17SecurityParameterE", ret_fail},
    {"_ZN2nn3ldn16SetAdvertiseDataEPKvm", ret_fail},
    {"_ZN2nn3ldn19GetDisconnectReasonEv", ret_ok},
    {"_ZN2nn3ldn20AddAcceptFilterEntryENS0_10MacAddressE", ret_fail},
    {"_ZN2nn3ldn22SetStationAcceptPolicyENS0_12AcceptPolicyE", ret_fail},
    {"_ZN2nn3ldn6RejectENS0_11Ipv4AddressE", ret_fail},
    {"_ZN2nn3ldn16GetNetworkConfigEPNS0_13NetworkConfigE", ret_fail},

    // nn::nifm & nn::nsd
    {"_ZN2nn4nifm10InitializeEv", ret_ok},
    {"_ZN2nn4nifm19SetLocalNetworkModeEb", ret_void},
    {"_ZN2nn4nifm20SubmitNetworkRequestEv", nifm_submit},
    {"_ZN2nn4nifm20CancelNetworkRequestEv", nifm_cancel},
    {"_ZN2nn4nifm22IsNetworkRequestOnHoldEv", nifm_on_hold},
    {"_ZN2nn4nifm18IsNetworkAvailableEv", ret_ok},
    {"_ZN2nn4nifm27SubmitNetworkRequestAndWaitEv", ret_void},
    {"_ZN2nn4nifm31HandleNetworkRequestErrorResultEv", ret_ok},
    {"_ZN2nn4nifm26GetCurrentPrimaryIpAddressEPNS_6socket6InAddrE", nifm_get_ip},
    {"_ZN2nn4nifm26GetCurrentPrimaryIpAddressEP7in_addr", nifm_get_ip},
    {"_ZN2nn4nifm22GetCurrentIpConfigInfoEP7in_addrS2_S2_S2_S2_", nifm_get_ip_config},
    {"_ZN2nn4nifm22GetCurrentIpConfigInfoEPNS_6socket6InAddrES3_S3_S3_S3_", nifm_get_ip_config},
    {"_ZN2nn4nifm22GetCurrentProxySettingEPNS0_12ProxySettingE", ret_fail},
    {"_ZN2nn3nsd24GetEnvironmentIdentifierEPNS0_21EnvironmentIdentifierE", nsd_get_env_id},
    {"_ZN2nn3nsd9ResolveExEPNS0_4FqdnERKS1_", nsd_resolve},
    {"_ZN2nn3nsd7ResolveEPNS0_4FqdnERKS1_", nsd_resolve},
    {"_ZN2nn3nsd35GetApplicationServerEnvironmentTypeEv", ret_one},

    // nn::socket & nnsocket*
    {"_ZN2nn6socket10InitializeERKNS0_6ConfigE", ret_ok},
    {"_ZN2nn6socket10InitializeEPvmmi", ret_ok},
    {"_ZN2nn6socket8internal10InitializeEi", ret_ok},
    {"_ZN2nn6socket8FinalizeEv", ret_ok},
    {"_ZN2nn6socket12GetLastErrnoEv", sk_get_errno},
    {"_ZN2nn6socket12GetLastErrorEv", sk_get_errno},
    {"_ZN2nn6socket7EventFdEmNS0_12EventFdFlagsE", sk_eventfd},
    {"_ZN2nn6socket11EventFdReadEiPm", sk_eventfd_read},
    {"_ZN2nn6socket12EventFdWriteEim", sk_eventfd_write},
    {"_ZN2nn6socket5CloseEi", sk_close},
    {"_ZN2nn6socket4PollEP6pollfdmi", sk_poll},
    {"_ZN2nn6socket4PollEPNS0_6PollFdEmi", sk_poll},
    {"_ZN2nn6socket6SocketEiii", sk_fail_enetdown},
    {"_ZN2nn6socket8ShutdownEii", sk_fail_enetdown},
    {"_ZN2nn6socket4BindEiPK8sockaddrj", sk_fail_enetdown},
    {"_ZN2nn6socket7ConnectEiPK8sockaddrj", sk_fail_enetdown},
    {"_ZN2nn6socket6AcceptEiP8sockaddrPj", sk_fail_enetdown},
    {"_ZN2nn6socket11GetSockNameEiP8sockaddrPj", sk_fail_enetdown},
    {"_ZN2nn6socket10GetSockOptEiiiPvPj", sk_fail_enetdown},
    {"_ZN2nn6socket10SetSockOptEiiiPKvj", sk_fail_enetdown},
    {"_ZN2nn6socket5FcntlEiiz", sk_fail_enetdown},
    {"_ZN2nn6socket4RecvEiPvmi", sk_fail_enetdown},
    {"_ZN2nn6socket4SendEiPKvmi", sk_fail_enetdown},
    {"_ZN2nn6socket6SendToEiPKvmiPK8sockaddrj", sk_fail_enetdown},
    {"_ZN2nn6socket6SendToEiPKvmNS0_7MsgFlagEPKNS0_8SockAddrEj", sk_fail_enetdown},
    {"_ZN2nn6socket8RecvFromEiPvmiP8sockaddrPj", sk_fail_enetdown},
    {"_ZN2nn6socket8RecvFromEiPvmNS0_7MsgFlagEPNS0_8SockAddrEPj", sk_fail_enetdown},
    {"_ZN2nn6socket6SelectEiP6fd_setS2_S2_P7timeval", ret_ok},
    {"_ZN2nn6socket11GetAddrInfoEPKcS2_PK8addrinfoPPS3_", sk_gai_fail},
    {"_ZN2nn6socket11GetAddrInfoEPKcS2_PKNS0_8AddrInfoEPPS3_", sk_gai_fail},
    {"_ZN2nn6socket12FreeAddrInfoEP8addrinfo", ret_void},
    {"_ZN2nn6socket12FreeAddrInfoEPNS0_8AddrInfoE", ret_void},
    {"_ZN2nn6socket11GAIStrErrorENS0_7AiErrnoE", sk_gai_strerror},
    {"_ZN2nn6socket16GetHostEntByNameEPKcPKNS0_14ResolverOptionEm", ret_ok},
    {"nnsocketSocket", sk_fail_enetdown},
    {"nnsocketBind", sk_fail_enetdown},
    {"nnsocketConnect", sk_fail_enetdown},
    {"nnsocketAccept", sk_fail_enetdown},
    {"nnsocketListen", sk_fail_enetdown},
    {"nnsocketShutdown", sk_fail_enetdown},
    {"nnsocketClose", sk_close},
    {"nnsocketPoll", sk_poll},
    {"nnsocketGetPeerName", sk_fail_enetdown},
    {"nnsocketGetSockName", sk_fail_enetdown},
    {"nnsocketGetSockOpt", sk_fail_enetdown},
    {"nnsocketSetSockOpt", sk_fail_enetdown},
    {"nnsocketFcntl", sk_fail_enetdown},
    {"nnsocketRecv", sk_fail_enetdown},
    {"nnsocketSend", sk_fail_enetdown},
    {"nnsocketRecvMsg", sk_fail_enetdown},
    {"nnsocketSendMsg", sk_fail_enetdown},
    {"nnsocketSendTo", sk_fail_enetdown},
    {"nnsocketRecvFrom", sk_fail_enetdown},
    {"nnsocketRead", sk_fail_enetdown},
    {"nnsocketWrite", sk_fail_enetdown},
    {"nnsocketGetAddrInfo", sk_gai_fail},
    {"nnsocketGetAddrInfoWithOptions", sk_gai_fail},
    {"nnsocketFreeAddrInfo", ret_void},
    {"nnsocketGAIStrError", sk_gai_strerror},
    {"nnsocketGetHostByNameWithOptions", ret_ok},
    {"nnsocketGetLastErrno", sk_get_errno},
    {"nnsocketSetLastErrno", sk_set_errno},

    // nn::ssl & nnssl*
    {"_ZN2nn3ssl10InitializeEv", ret_ok},
    {"_ZN2nn3ssl8FinalizeEv", ret_ok},
    {"nnsslInitialize", ret_ok},
    {"nnsslFinalize", ret_ok},
    {"_ZN2nn3ssl7Context6CreateENS1_10SslVersionE", ret_ok},
    {"_ZN2nn3ssl7Context7DestroyEv", ret_ok},
    {"_ZN2nn3ssl7Context15ImportClientPkiEPmPKcS4_jj", ssl_imp_fail},
    {"_ZN2nn3ssl7Context15ImportServerPkiEPmPKcjNS0_17CertificateFormatE", ssl_imp_fail},
    {"_ZN2nn3ssl7Context9ImportCrlEPmPKcj", ssl_imp_fail},
    {"_ZN2nn3ssl7Context19RegisterInternalPkiEPmNS1_11InternalPkiE", ssl_imp_fail},
    {"_ZN2nn3ssl7Context9RemovePkiEm", ret_fail},
    {"_ZN2nn3ssl14BuiltInManager28GetBuiltInCertificateBufSizeEPjPNS0_15CaCertificateIdEj", ssl_bi_bufsize},
    {"_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS0_26BuiltInCertificateInfoBaseEPhjPNS0_15CaCertificateIdEj", ssl_out_zero_fail},
    {"_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS1_22BuiltInCertificateInfoEPhjPNS0_15CaCertificateIdEj", ssl_out_zero_fail},
    {"_ZN2nn3ssl10Connection6CreateEPNS0_7ContextE", ret_fail},
    {"_ZN2nn3ssl10Connection7DestroyEv", ret_fail},
    {"_ZN2nn3ssl10Connection11DoHandshakeEv", ret_fail},
    {"_ZN2nn3ssl10Connection11SetHostNameEPKcj", ret_fail},
    {"_ZN2nn3ssl10Connection9SetIoModeENS1_6IoModeE", ret_fail},
    {"_ZN2nn3ssl10Connection19SetSessionCacheModeENS1_16SessionCacheModeE", ret_fail},
    {"_ZN2nn3ssl10Connection19SetSocketDescriptorEi", ret_fail},
    {"_ZN2nn3ssl10Connection12GetLastErrorEPNS_6ResultE", ssl_last_err},
    {"_ZN2nn3ssl10Connection18GetVerifyCertErrorEPNS_6ResultE", ssl_last_err},
    {"_ZN2nn3ssl10Connection4PeekEPcPij", ret_fail},
    {"_ZN2nn3ssl10Connection4PollEPNS1_9PollEventES3_j", ret_fail},
    {"_ZN2nn3ssl10Connection4ReadEPcj", ret_neg1},
    {"_ZN2nn3ssl10Connection5WriteEPKcj", ret_neg1},
    {"nnsslConnectionCreate", ret_fail},
    {"nnsslConnectionDestroy", ret_fail},
    {"nnsslConnectionDoHandshakeWithCertBuffer", ret_fail},
    {"nnsslConnectionGetConnectionId", ret_fail},
    {"nnsslConnectionGetNextAlpnProto", ret_fail},
    {"nnsslConnectionGetVerifyCertError", ret_fail},
    {"nnsslConnectionPeek", ret_fail},
    {"nnsslConnectionPending", ret_fail},
    {"nnsslConnectionRead", ret_fail},
    {"nnsslConnectionSetHostName", ret_fail},
    {"nnsslConnectionSetIoMode", ret_fail},
    {"nnsslConnectionSetNextAlpnProto", ret_fail},
    {"nnsslConnectionSetOption", ret_fail},
    {"nnsslConnectionSetSessionCacheMode", ret_fail},
    {"nnsslConnectionSetSocketDescriptor", ret_fail},
    {"nnsslConnectionSetVerifyOption", ret_fail},
    {"nnsslConnectionWrite", ret_fail},
    {"nnsslContextDestroy", ret_fail},
    {"nnsslContextGetContextId", ret_fail},

    // nn::time
    {"_ZN2nn4time10InitializeEv", ret_ok},
    {"_ZN2nn4time13IsInitializedEv", ret_one},
    {"_ZN2nn4time8FinalizeEv", ret_ok},
    {"_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", time_get_posix},
    {"_ZN2nn4time25AdjustableUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", time_get_posix},
    {"_ZN2nn4time26StandardNetworkSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", time_get_posix},
    {"_ZN2nn4time28AdjustableNetworkSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", time_get_posix},
    {"_ZN2nn4time23StandardUserSystemClock3nowEv", time_now},
    {"_ZN2nn4time25AdjustableUserSystemClock3nowEv", time_now},
    {"_ZN2nn4time26StandardNetworkSystemClock3nowEv", time_now},
    {"_ZN2nn4time28AdjustableNetworkSystemClock3nowEv", time_now},
    {"_ZN2nn4time23StandardUserSystemClock9to_time_tERKNSt3__16chrono10time_pointINS0_17SystemClockTraitsENS3_8durationIlNS2_5ratioILl1ELl1EEEEEEE", time_to_time_t},
    {"_ZN2nn4time23StandardUserSystemClock21GetSystemClockContextEPNS0_18SystemClockContextE", time_get_context},
    {"_ZN2nn4time25AdjustableUserSystemClock21GetSystemClockContextEPNS0_18SystemClockContextE", time_get_context},
    {"_ZN2nn4time26StandardNetworkSystemClock21GetSystemClockContextEPNS0_18SystemClockContextE", time_get_context},
    {"_ZN2nn4time28AdjustableNetworkSystemClock21GetSystemClockContextEPNS0_18SystemClockContextE", time_get_context},
    {"_ZN2nn4time26StandardNetworkSystemClock20IsAccuracySufficientEv", time_netclock_accurate},
    {"_ZN2nn4time19StandardSteadyClock19GetCurrentTimePointEPNS0_20SteadyClockTimePointE", time_get_steady},
    {"_ZN2nn4time38GetStandardSteadyClockCurrentTimePointEPNS0_20SteadyClockTimePointE", time_get_steady},
    {"_ZN2nn4time19StandardSteadyClock3nowEv", time_steady_now},
    {"_ZN2nn4time41GetStandardUserSystemClockCurrentTimespecEP8timespec", time_get_timespec_real},
    {"_ZN2nn4time43GetAdjustableUserSystemClockCurrentTimespecEP8timespec", time_get_timespec_real},
    {"_ZN2nn4time44GetStandardNetworkSystemClockCurrentTimespecEP8timespec", time_get_timespec_real},
    {"_ZN2nn4time46GetAdjustableNetworkSystemClockCurrentTimespecEP8timespec", time_get_timespec_real},
    {"_ZN2nn4time37GetStandardSteadyClockCurrentTimespecEP8timespec", time_get_timespec_mono},
    {"_ZN2nn4time21GetDeviceLocationNameEPNS0_12LocationNameE", time_get_location},
    {"_ZN2nn4time16LoadTimeZoneRuleEPNS0_12TimeZoneRuleERKNS0_12LocationNameE", ret_ok},
    {"_ZN2nn4time19ToCalendarTimeInUtcERKNS0_9PosixTimeE", time_to_calendar_utc},
    {"_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeE", time_to_calendar},
    {"_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeERKNS0_12TimeZoneRuleE", time_to_calendar},
    {"_ZN2nn4time11ToPosixTimeEPiPNS0_9PosixTimeEiRKNS0_12CalendarTimeE", time_to_posix_local},
    {"_ZN2nn4time11ToPosixTimeEPiPNS0_9PosixTimeEiRKNS0_12CalendarTimeERKNS0_12TimeZoneRuleE", time_to_posix_local},
    {"_ZN2nn4time18ToPosixTimeFromUtcERKNS0_12CalendarTimeE", time_to_posix_utc},
    {"_ZN2nn4time13ClockSnapshot29CreateWithStandardSystemClockEPS1_", time_create_snapshot<1>},
    {"_ZN2nn4time13ClockSnapshot31CreateWithAdjustableSystemClockEPS1_", time_create_snapshot<2>},
    {"_ZN2nn4time20CalculateSpanBetweenEPNS_8TimeSpanERKNS0_13ClockSnapshotES5_", time_span_between},
    {"_ZN2nn4time48CalculateStandardUserSystemClockDifferenceByUserERKNS0_13ClockSnapshotES3_", time_user_diff},
    {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTaskC1Ev", ret_void},
    {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTaskD1Ev", ret_void},
    {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask10InitializeENS_2os14EventClearModeE", ret_ok},
    {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask9StartTaskEv", time_netclock_start},
    {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask14GetFinishEventEv", time_netclock_event},
    {"_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask9GetResultEv", time_netclock_result},

    // nn::swkbd
    {"_ZN2nn5swkbd12ShowKeyboardEPNS0_6StringERKNS0_15ShowKeyboardArgE", swkbd_show},

    // nn::hid controller support
    {"_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE", hid_show_controller_support},
    {"_ZN2nn3hid21ShowControllerSupportERKNS0_20ControllerSupportArgE", ret_ok},
    {"_ZN2nn3hid24ShowControllerStrapGuideEv", ret_ok},

    // nn::web / nn::album / nn::ec / nn::err / nn::ngc / nn::pctl / nn::pdm / nn::prepo / nn::aoc
    {"_ZN2nn3web13ShowLobbyPageEPNS0_20LobbyPageReturnValueERKNS0_16ShowLobbyPageArgE", ret_fail},
    {"_ZN2nn3web11ShowWebPageEPNS0_18WebPageReturnValueERKNS0_14ShowWebPageArgE", ret_fail},
    {"_ZN2nn5album10InitializeEv", ret_void},
    {"_ZN2nn5album8FinalizeEv", ret_void},
    {"_ZN2nn5album14SaveScreenshotEPKvmNS0_9ImageSizeENS0_16ImageOrientationENS0_17AlbumReportOptionE", album_save_screenshot<true>},
    {"_ZN2nn5album14SaveScreenshotEPKvmNS0_9ImageSizeENS0_17AlbumReportOptionE", album_save_screenshot<false>},
    {"_ZN2nn5album22SaveAndShareScreenshotEPKvmNS0_9ImageSizeENS0_16ImageOrientationENS0_17AlbumReportOptionERKNS_7account3UidEPKc", album_save_screenshot<true>},
    {"_ZN2nn5album14ShowAlbumFilesEv", ret_fail},
    {"_ZN2nn5album21SaveCurrentScreenshotENS0_17AlbumReportOptionE", ret_fail},
    {"_ZN2nn2ec24ShowShopAddOnContentListEv", ret_void},
    {"_ZN2nn2ec24ShowShopAddOnContentListENS_13ApplicationIdE", ret_void},
    {"_ZN2nn2ec24ShowShopAddOnContentListENS_13ApplicationIdERKNS_7account10UserHandleE", ret_void},
    {"_ZN2nn2ec24ShowShopAddOnContentListERKNS_7account10UserHandleE", ret_void},
    {"_ZN2nn2ec24InitializePurchasedEventEv", ret_void},
    {"_ZN2nn2ec27InitializeAllPurchasedEventEv", ret_void},
    {"_ZN2nn2ec22FinalizePurchasedEventEv", ret_void},
    {"_ZN2nn2ec17GetPurchasedEventEv", ec_get_purchased_event},
    {"_ZN2nn2ec20PopPurchasedItemInfoEPNS0_17PurchasedItemInfoE", ret_ok},
    {"_ZN2nn3err9ShowErrorENS0_9ErrorCodeE", err_show_code},
    {"_ZN2nn3err9ShowErrorENS_6ResultE", err_show_result},
    {"_ZN2nn3err9ShowErrorERKNS0_18ErrorResultVariantE", err_show_variant},
    {"_ZN2nn3err40ShowUnacceptableAddOnContentVersionErrorEv", err_show_log},
    {"_ZN2nn3err50ShowUnacceptableAddOnContentForUpgradeVersionErrorEv", err_show_log},
    {"_ZN2nn3err39ShowUnacceptableApplicationVersionErrorEv", err_show_log},
    {"_ZN2nn3err20ShowApplicationErrorERKNS0_19ApplicationErrorArgE", err_show_app},
    {"_ZN2nn3err23ShowNetworkServiceErrorENS0_9ErrorCodeE", err_show_code},
    {"_ZN2nn3ngc15ProfanityFilterD1Ev", ret_void},
    {"_ZN2nn3ngc15ProfanityFilter10InitializeEPvm", ret_ok},
    {"_ZN2nn3ngc15ProfanityFilter10InitializeEPvmb", ret_ok},
    {"_ZN2nn3ngc15ProfanityFilter8FinalizeEv", ret_void},
    {"_ZN2nn3ngc15ProfanityFilter17GetContentVersionEv", ret_ok},
    {"_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKcm", ngc_check_profanity},
    {"_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKDsm", ngc_check_profanity},
    {"_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKtm", ngc_check_profanity},
    {"_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPcj", ngc_mask_profanity},
    {"_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPDsj", ngc_mask_profanity},
    {"_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPtj", ngc_mask_profanity},
    {"_ZN2nn3ngc15ProfanityFilter11SetMaskModeENS1_8MaskModeE", ret_void},
    {"_ZN2nn3ngc47CheckProfanityWordsInTextForPlatformRegionChinaEPbPKc", ngc_check_cn},
    {"_ZN2nn3ngc46MaskProfanityWordsInTextForPlatformRegionChinaEPc", ret_ok},
    {"_ZN2nn4pctl10InitializeEv", ret_void},
    {"_ZN2nn4pctl28IsFreeCommunicationAvailableEv", pctl_free_comm},
    {"_ZN2nn4pctl32CheckFreeCommunicationPermissionEb", pctl_free_comm},
    {"_ZN2nn4pctl25TryBeginFreeCommunicationEb", pctl_free_comm},
    {"_ZN2nn4pctl20EndFreeCommunicationEv", ret_void},
    {"_ZN2nn4pctl26GetStereoVisionRestrictionEv", ret_ok},
    {"_ZN2nn4pctl26SetStereoVisionRestrictionEb", ret_void},
    {"_ZN2nn4pctl42ConfirmStereoVisionRestrictionConfigurableEv", ret_ok},
    {"_ZN2nn4pctl53RequestStereoVisionRestrictionConfigurationPermissionEv", ret_ok},
    {"_ZN2nn4pctl27CheckStereoVisionPermissionEb", ret_ok},
    {"_ZN2nn3pdm30QueryApplicationPlayStatisticsEPNS0_25ApplicationPlayStatisticsERKNS_7account3UidEPKNS_13ApplicationIdEi", pdm_query_stats},
    {"_ZN2nn3pdm30QueryApplicationPlayStatisticsEPNS0_25ApplicationPlayStatisticsEPKNS_13ApplicationIdEi", ret_ok},
    {"_ZN2nn5prepo10InitializeEv", ret_ok},
    {"_ZN2nn5prepo10PlayReport4SaveERKNS_7account3UidE", ret_ok},
    {"_ZN2nn5prepo10PlayReport4SaveEv", ret_ok},
    {"_ZN2nn5prepo12AddSessionIdEPNS0_10PlayReportEPKc", ret_ok},
    {"_ZN2nn5prepo27AddInternetConnectionStatusEPNS0_10PlayReportEPKcS4_S4_", ret_ok},
    {"_ZN2nn5prepo28RequestImmediateTransmissionEv", ret_ok},
    {"_ZN2nn3aoc17CountAddOnContentEv", aoc_count},
    {"_ZN2nn3aoc16ListAddOnContentEPiii", aoc_list},
    {"_ZN2nn3aoc31GetAddOnContentListChangedEventEPNS_2os11SystemEventE", aoc_list_changed_event},
    {"_ZN2nn3aoc25ShowAddOnContentLostErrorEPKii", err_show_log},

    // nn::crypto & nn::diag
    {"_ZN2nn6crypto36GenerateCryptographicallyRandomBytesEPvm", crypto_random_bytes},
    {"_ZN2nn4diag6detail7PutImplERKNS0_11LogMetaDataEPKcm", diag_put_impl},
    {"_ZN2nn4diag12GetBacktraceEPmi", ret_ok},
    {"_ZN2nn4diag13GetSymbolNameEPcmm", diag_get_symbol_name},
    {"_ZN2nn4diag6detail9AbortImplEv", diag_abort_void},
    {"_ZN2nn4diag6detail9AbortImplEPKNS_6ResultE", diag_abort_impl},

    // Native host libc hot-path accelerators
    {"memcpy", libc_memmove},
    {"memmove", libc_memmove},
    {"memset", libc_memset},
    {"memcmp", libc_memcmp},
    {"strlen", libc_strlen},
};

} // namespace

void HorizonServices::register_import(std::string_view name, uint64_t addr) {
    if (name == "_ZN2nn5codec28GetOpusDecoderWorkBufferSizeEii") opus.work_size = addr;
    else if (name == "_ZN2nn5codec21InitializeOpusDecoderEPNS0_15OpusDecoderTypeEiiPvm") opus.init = addr;
    else if (name == "_ZN2nn5codec19FinalizeOpusDecoderEPNS0_15OpusDecoderTypeE") opus.fini = addr;
    else if (name == "_ZN2nn5codec24GetOpusDecoderSampleRateEPKNS0_15OpusDecoderTypeE") opus.sample_rate = addr;
    else if (name == "_ZN2nn5codec26GetOpusDecoderChannelCountEPKNS0_15OpusDecoderTypeE") opus.channel_count = addr;
    else if (name == "_ZN2nn5codec16ResetOpusDecoderEPNS0_15OpusDecoderTypeE") opus.reset = addr;
    else if (name == "_ZN2nn5codec21DecodeOpusInterleavedEPNS0_15OpusDecoderTypeEPmPiPsmPKvm") opus.decode_interleaved = addr;
    else if (name == "_ZN2nn5codec39GetOpusMultiStreamDecoderWorkBufferSizeEiiii") opus.ms_work_size = addr;
    else if (name == "_ZN2nn5codec32InitializeOpusMultiStreamDecoderEPNS0_26OpusMultiStreamDecoderTypeEiiiiPKhPvm") opus.ms_init = addr;
    else if (name == "_ZN2nn5codec30FinalizeOpusMultiStreamDecoderEPNS0_26OpusMultiStreamDecoderTypeE") opus.ms_fini = addr;
    else if (name == "_ZN2nn5codec35GetOpusMultiStreamDecoderSampleRateEPKNS0_26OpusMultiStreamDecoderTypeE") opus.ms_sample_rate = addr;
    else if (name == "_ZN2nn5codec37GetOpusMultiStreamDecoderChannelCountEPKNS0_26OpusMultiStreamDecoderTypeE") opus.ms_channel_count = addr;
    else if (name == "_ZN2nn5codec41GetOpusMultiStreamDecoderTotalStreamCountEPKNS0_26OpusMultiStreamDecoderTypeE") opus.ms_total_streams = addr;
    else if (name == "_ZN2nn5codec42GetOpusMultiStreamDecoderStereoStreamCountEPKNS0_26OpusMultiStreamDecoderTypeE") opus.ms_stereo_streams = addr;
    else if (name == "_ZN2nn5codec27ResetOpusMultiStreamDecoderEPNS0_26OpusMultiStreamDecoderTypeE") opus.ms_reset = addr;
    else if (name == "_ZN2nn5codec32DecodeOpusMultiStreamInterleavedEPNS0_26OpusMultiStreamDecoderTypeEPmPiPsmPKvm") opus.ms_decode_interleaved = addr;
    else if (name == "__errno_location") guest_errno_location = addr;
    else if (name.starts_with("_ZN2nn5codec") || name.starts_with("_ZNK2nn5codec"))
        opus.cpp_aliases.emplace(std::string(name), addr);
}

GuestFn HorizonServices::override_for(std::string_view name) {
    if (const auto net = grid0_net_override(name)) return net;
    if (const auto tls = grid0_tls_override(name)) return tls;
    if (const auto ldn = ldn_service_override(name)) return ldn;
    for (const auto &entry : kOverrides) {
        if (entry.name == name) return entry.fn;
    }
    return nullptr;
}

uint64_t HorizonServices::alloc_guest(HorizonBoot &horizon, uint64_t size, uint64_t align) {
    const uint64_t a = std::max<uint64_t>(align, 8);
    const uint64_t off = (arena_cursor + a - 1) & ~(a - 1);
    const uint64_t end = off + size;
    if (end > ServiceArenaLimit) throw std::runtime_error("HorizonServices guest arena exhausted");
    if (end > arena_committed) {
        const uint64_t slab = 0x10000;
        const uint64_t new_commit = std::min(ServiceArenaLimit, (end + slab - 1) & ~(slab - 1));
        horizon.arena.commit(ServiceArenaBase + arena_committed,
                             static_cast<size_t>(new_commit - arena_committed),
                             GuestArena::State::Normal);
        arena_committed = new_commit;
    }
    arena_cursor = end;
    auto dst = horizon.arena.writable(ServiceArenaBase + off, static_cast<size_t>(size));
    if (!dst.empty()) std::fill(dst.begin(), dst.end(), uint8_t{0});
    return ServiceArenaBase + off;
}

void HorizonServices::bind_system_event(Ctx *ctx, uint64_t guest_ev_addr, bool signaled, bool auto_clear) {
    auto &h = boot(ctx);
    if (!guest_ev_addr || !h.attach_readable_event) return;
    const uint32_t handle = h.create_event(signaled, auto_clear);
    if (!handle) return;
    Ctx sub{};
    sub.rt = ctx->rt;
    sub.sp = ctx->sp;
    sub.tpidrro_el0 = ctx->tpidrro_el0;
    sub.x[0] = guest_ev_addr;
    sub.x[1] = handle;
    sub.x[2] = 1; // SDK owns readable handle
    sub.x[3] = auto_clear ? 1u : 0u;
    call_indirect(&sub, h.attach_readable_event);
}

uint64_t HorizonServices::get_or_create_event_object(Ctx *ctx, uint64_t &slot_addr, bool signaled) {
    auto &h = boot(ctx);
    uint64_t addr = 0;
    bool need_bind = false;
    {
        std::lock_guard lock(mutex);
        if (!slot_addr) {
            slot_addr = alloc_guest(h, 0x100, 16);
            need_bind = true;
        }
        addr = slot_addr;
    }
    if (need_bind) bind_system_event(ctx, addr, signaled, false);
    return addr;
}

uint64_t HorizonServices::get_or_alloc_opus_soft(HorizonBoot &horizon, uint64_t hw_addr) {
    std::lock_guard lock(mutex);
    if (const auto it = opus_soft_map.find(hw_addr); it != opus_soft_map.end()) return it->second;
    const uint64_t soft = alloc_guest(horizon, 0x200, 16);
    opus_soft_map.emplace(hw_addr, soft);
    return soft;
}

uint64_t HorizonServices::find_opus_soft(uint64_t hw_addr) {
    std::lock_guard lock(mutex);
    const auto it = opus_soft_map.find(hw_addr);
    return it != opus_soft_map.end() ? it->second : 0;
}

uint64_t HorizonServices::erase_opus_soft(uint64_t hw_addr) {
    std::lock_guard lock(mutex);
    const auto it = opus_soft_map.find(hw_addr);
    if (it == opus_soft_map.end()) return 0;
    const uint64_t soft = it->second;
    opus_soft_map.erase(it);
    return soft;
}

} // namespace pc_aot
