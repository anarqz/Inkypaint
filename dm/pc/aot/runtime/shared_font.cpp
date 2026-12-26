// SPDX-License-Identifier: GPL-3.0-or-later
#include "shared_font.h"

#include "guest_memory.h"
#include "horizon_boot.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

namespace pc_aot {
namespace {

constexpr const char *FontFileNames[SharedFontService::FontTypes] = {
    "standard.ttf",
    "chinese_simplified.ttf",
    "chinese_simplified_ext.ttf",
    "chinese_traditional.ttf",
    "korean.ttf",
    "nintendo_ext.ttf",
};

constexpr const char *SystemFallbackFonts[] = {
    "/usr/share/fonts/google-droid-sans-fonts/DroidSans.ttf",
    "/usr/share/fonts/adwaita-sans-fonts/AdwaitaSans-Regular.ttf",
    "/usr/share/fonts/Adwaita/AdwaitaSans-Regular.ttf",
    "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/noto/NotoSans-Regular.ttf",
    "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
    "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Regular.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
    "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
    "/System/Library/Fonts/Supplemental/Arial.ttf",
    "C:\\Windows\\Fonts\\arial.ttf",
};

uint32_t bswap32(uint32_t v) {
    return ((v & 0x000000ffu) << 24) |
           ((v & 0x0000ff00u) << 8) |
           ((v & 0x00ff0000u) >> 8) |
           ((v & 0xff000000u) >> 24);
}

void pl_get_load_state(Ctx *ctx) {
    const int type = static_cast<int>(ctx->x[0]);
    const auto f = horizon(ctx).shared_fonts.get(type);
    ctx->x[0] = f.guest_addr ? 1u : 0u;
}

void pl_get_address(Ctx *ctx) {
    const int type = static_cast<int>(ctx->x[0]);
    const auto f = horizon(ctx).shared_fonts.get(type);
    ctx->x[0] = f.guest_addr;
}

void pl_get_size(Ctx *ctx) {
    const int type = static_cast<int>(ctx->x[0]);
    const auto f = horizon(ctx).shared_fonts.get(type);
    ctx->x[0] = f.total_size;
}

void pl_request_load(Ctx *) {}
void pl_request_nx_font(Ctx *) {}

void pl_get_shared_font(Ctx *ctx) {
    const uint64_t count_addr = ctx->x[0];
    const uint64_t out_addr = ctx->x[1];
    const int max_count = static_cast<int>(ctx->x[2]);
    struct SharedFontData {
        uint32_t type;
        uint32_t pad;
        uint64_t address;
        uint64_t size;
    };
    static_assert(sizeof(SharedFontData) == 0x18);
    int n = std::clamp(max_count, 0, static_cast<int>(SharedFontService::FontTypes));
    int written = 0;
    for (int t = 0; t < n; ++t) {
        const auto f = horizon(ctx).shared_fonts.get(t);
        if (!f.guest_addr || f.total_size <= 8) continue;
        SharedFontData entry{static_cast<uint32_t>(t), 0, f.guest_addr + 8, f.total_size - 8};
        write_guest(ctx, out_addr + static_cast<uint64_t>(written) * sizeof(SharedFontData), entry);
        ++written;
    }
    if (count_addr) write_guest(ctx, count_addr, static_cast<int32_t>(written));
    ctx->x[0] = written > 0 ? 1u : 0u;
}

void pl_is_ounce(Ctx *ctx) { ctx->x[0] = 0; }
void pl_is_vr(Ctx *ctx) { ctx->x[0] = 0; }
void pl_begin_vr(Ctx *ctx) { ctx->x[0] = 0xd08e; }
void pl_end_vr(Ctx *) {}

void font_load_font(Ctx *ctx) {
    auto &sf = horizon(ctx).shared_fonts;
    std::lock_guard lock(sf.engine_lock(ctx->x[0]));
    const uint64_t orig_ptr = ctx->x[2];
    if (sf.is_bfttf_base(orig_ptr)) ctx->x[2] += 8;
    if (sf.orig_load_font) call_original(ctx, sf.orig_load_font);
    else ctx->x[0] = 0;
}

constexpr std::array<std::string_view, SharedFontService::EngineMethodCount> kEngineMethods = {
    "_ZN2nn6fontll18ScalableFontEngine10InitializeEPvj",
    "_ZN2nn6fontll18ScalableFontEngine8FinalizeEv",
    "_ZN2nn6fontll18ScalableFontEngine7SetFontEPc",
    "_ZN2nn6fontll18ScalableFontEngine8SetScaleEiiii",
    "_ZN2nn6fontll18ScalableFontEngine8SetFlagsENS1_5FlagsE",
    "_ZN2nn6fontll18ScalableFontEngine13SetBoldWeightEi",
    "_ZN2nn6fontll18ScalableFontEngine15SetOutlineWidthEt",
    "_ZN2nn6fontll18ScalableFontEngine11SetAutoHintEb",
    "_ZN2nn6fontll18ScalableFontEngine8GetErrorEv",
    "_ZN2nn6fontll18ScalableFontEngine14GetFontMetricsEPNS0_7MetricsE",
    "_ZN2nn6fontll18ScalableFontEngine15CheckGlyphExistEj",
    "_ZN2nn6fontll18ScalableFontEngine15AcquireGlyphmapEjt",
    "_ZN2nn6fontll18ScalableFontEngine13ReleasesGlyphEPv",
    "_ZN2nn6fontll18ScalableFontEngine10GetAdvanceEPsS2_PiS3_jt",
    "_ZN2nn6fontll18ScalableFontEngine10GetKerningEPiS2_jj",
    "_ZN2nn6fontll18ScalableFontEngine22CheckTtfKernTableExistEv",
    "_ZN2nn6fontll18ScalableFontEngine22GetPointerToWorkBufferEv",
    "_ZN2nn6fontll18ScalableFontEngine17AcquireOtfKerningEPKNS0_15OtfKerningTableEjjj",
    "_ZN2nn6fontll18ScalableFontEngine20AcquireRawOtfKerningEPKNS0_15OtfKerningTableEjj",
    "_ZN2nn6fontll18ScalableFontEngine22AcquireOtfKerningFirstEPKNS0_15OtfKerningTableEjj",
    "_ZN2nn6fontll18ScalableFontEngine25AcquireRawOtfKerningFirstEPKNS0_15OtfKerningTableEj",
    "_ZN2nn6fontll18ScalableFontEngine21AcquireOtfKerningLastEPKNS0_15OtfKerningTableEjj",
    "_ZN2nn6fontll18ScalableFontEngine24AcquireRawOtfKerningLastEPKNS0_15OtfKerningTableEj",
};

template <size_t Index>
void font_engine_locked(Ctx *ctx) {
    auto &sf = horizon(ctx).shared_fonts;
    const uint64_t orig = sf.engine_orig(Index);
    if (!orig) {
        ctx->x[0] = 0;
        return;
    }
    std::lock_guard lock(sf.engine_lock(ctx->x[0]));
    call_original(ctx, orig);
}

constexpr std::array<GuestFn, SharedFontService::EngineMethodCount> kEngineWrappers = {
    font_engine_locked<0>,  font_engine_locked<1>,  font_engine_locked<2>,  font_engine_locked<3>,
    font_engine_locked<4>,  font_engine_locked<5>,  font_engine_locked<6>,  font_engine_locked<7>,
    font_engine_locked<8>,  font_engine_locked<9>,  font_engine_locked<10>, font_engine_locked<11>,
    font_engine_locked<12>, font_engine_locked<13>, font_engine_locked<14>, font_engine_locked<15>,
    font_engine_locked<16>, font_engine_locked<17>, font_engine_locked<18>, font_engine_locked<19>,
    font_engine_locked<20>, font_engine_locked<21>, font_engine_locked<22>,
};

} // namespace

SharedFontService::FontMapping SharedFontService::load_file(const char *path) {
    if (!path || !*path) return {};
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return {};
    const auto size = file.tellg();
    if (size <= 0 || size > 64 * 1024 * 1024) return {};
    file.seekg(0);

    const uint64_t ttf_size = static_cast<uint64_t>(size);
    const uint64_t total = ttf_size + 8;
    const uint64_t aligned = (total + 0xfffu) & ~uint64_t(0xfffu);
    const uint64_t addr = next_addr_;
    arena_.commit(addr, static_cast<size_t>(aligned), GuestArena::State::Normal);
    next_addr_ += aligned + 0x1000u;

    auto dst = arena_.writable(addr, static_cast<size_t>(total));
    if (dst.size() != total) return {};

    // Match nxnative hle_sdk16.c: BFTTF "already decrypted" magic + obfuscated length.
    const uint32_t done = 0x18029a7fu;
    const uint32_t obf_len = bswap32(static_cast<uint32_t>(ttf_size) ^ 0x49621806u);
    std::memcpy(dst.data(), &done, 4);
    std::memcpy(dst.data() + 4, &obf_len, 4);
    if (!file.read(reinterpret_cast<char *>(dst.data() + 8), static_cast<std::streamsize>(ttf_size)))
        return {};

    std::fprintf(stderr, "PC shared font mapped: %s (%llu bytes at 0x%llx)\n",
                 path, static_cast<unsigned long long>(ttf_size),
                 static_cast<unsigned long long>(addr));
    return {addr, total};
}

SharedFontService::FontMapping SharedFontService::load_type(int type) {
    const char *dir = std::getenv("DM_FONT_DIR");
    if (type == 5) {
        if (const char *ext = std::getenv("DM_SHARED_FONT_EXT"); ext && *ext) {
            if (auto f = load_file(ext); f.guest_addr) return f;
        }
        if (dir && *dir) {
            std::string p = std::string(dir) + "/" + FontFileNames[5];
            if (auto f = load_file(p.c_str()); f.guest_addr) return f;
        }
        return {};
    }
    const char *one = std::getenv("DM_SHARED_FONT");
    if (type > 0) {
        if (one && *one) return {};
        if (dir && *dir) {
            std::string p = std::string(dir) + "/" + FontFileNames[type];
            if (auto f = load_file(p.c_str()); f.guest_addr) return f;
        }
        return {};
    }
    if (one && *one) {
        if (auto f = load_file(one); f.guest_addr) return f;
    }
    if (dir && *dir) {
        std::string p = std::string(dir) + "/" + FontFileNames[0];
        if (auto f = load_file(p.c_str()); f.guest_addr) return f;
    }
    for (const char *fallback : SystemFallbackFonts) {
        if (auto f = load_file(fallback); f.guest_addr) return f;
    }
    std::fprintf(stderr, "[RED] PC shared font: no TTF found (set DM_SHARED_FONT or DM_FONT_DIR)\n");
    return {};
}

SharedFontService::FontMapping SharedFontService::get(int type) {
    if (type < 0 || type >= static_cast<int>(FontTypes)) type = 0;
    std::lock_guard lock(mutex_);
    if (!loaded_[0]) {
        loaded_[0] = true;
        fonts_[0] = load_type(0);
    }
    if (!loaded_[type]) {
        loaded_[type] = true;
        auto f = load_type(type);
        fonts_[type] = f.guest_addr ? f : fonts_[0];
    }
    return fonts_[type];
}

bool SharedFontService::is_bfttf_base(uint64_t addr) {
    if (!addr) return false;
    std::lock_guard lock(mutex_);
    for (const auto &f : fonts_) {
        if (f.guest_addr == addr) return true;
    }
    return false;
}

bool SharedFontService::register_engine_orig(std::string_view name, uint64_t addr) {
    if (name == "_ZN2nn6fontll18ScalableFontEngine8LoadFontEPcPKvjj") {
        orig_load_font = addr;
        return true;
    }
    for (size_t i = 0; i < EngineMethodCount; ++i) {
        if (kEngineMethods[i] == name) {
            engine_origs_[i] = addr;
            return true;
        }
    }
    return false;
}

GuestFn SharedFontService::override_for(std::string_view name) {
    struct Entry { std::string_view name; GuestFn fn; };
    static constexpr Entry Entries[] = {
        {"_ZN2nn2pl22GetSharedFontLoadStateENS0_14SharedFontTypeE", pl_get_load_state},
        {"_ZN2nn2pl20GetSharedFontAddressENS0_14SharedFontTypeE", pl_get_address},
        {"_ZN2nn2pl17GetSharedFontSizeENS0_14SharedFontTypeE", pl_get_size},
        {"_ZN2nn2pl21RequestSharedFontLoadENS0_14SharedFontTypeE", pl_request_load},
        {"_ZN2nn2pl17RequestLoadNxFontEPvm", pl_request_nx_font},
        {"_ZN2nn2pl13GetSharedFontEPiPNS0_14SharedFontDataEiNS_8settings12LanguageCodeE", pl_get_shared_font},
        {"_ZN2nn2pl16IsRunningOnOunceEv", pl_is_ounce},
        {"_ZN2nn2pl8IsVrModeEv", pl_is_vr},
        {"_ZN2nn2pl11BeginVrModeEv", pl_begin_vr},
        {"_ZN2nn2pl9EndVrModeEv", pl_end_vr},
        {"_ZN2nn6fontll18ScalableFontEngine8LoadFontEPcPKvjj", font_load_font},
    };
    for (const auto &e : Entries) {
        if (e.name == name) return e.fn;
    }
    for (size_t i = 0; i < EngineMethodCount; ++i) {
        if (kEngineMethods[i] == name) return kEngineWrappers[i];
    }
    return nullptr;
}

} // namespace pc_aot
