// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_runtime.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pc_aot {

struct HorizonBoot;

// Portable C++20 implementations of Horizon OS user-space HLE services ported from
// nxnative's dm/host/hle_*.c: codec (HardwareOpus -> SDK software Opus), bcat,
// account async/thumbnails, friends, nfp/nfc, ldn, socket/nifm/nsd/ssl, time,
// swkbd, web/album/ec/err/ngc/pctl/pdm/prepo, crypto CSPRNG, and diag.
class HorizonServices {
public:
    static constexpr uint64_t ServiceArenaBase = 0x3b00000000ull;
    static constexpr uint64_t ServiceArenaLimit = 64ull * 1024 * 1024;

    struct OpusImports {
        // C single-stream software OpusDecoder functions in sdk
        uint64_t work_size = 0;
        uint64_t init = 0;
        uint64_t fini = 0;
        uint64_t sample_rate = 0;
        uint64_t channel_count = 0;
        uint64_t reset = 0;
        uint64_t decode_interleaved = 0;

        // C multi-stream software OpusMultiStreamDecoder functions in sdk
        uint64_t ms_work_size = 0;
        uint64_t ms_init = 0;
        uint64_t ms_fini = 0;
        uint64_t ms_sample_rate = 0;
        uint64_t ms_channel_count = 0;
        uint64_t ms_total_streams = 0;
        uint64_t ms_stereo_streams = 0;
        uint64_t ms_reset = 0;
        uint64_t ms_decode_interleaved = 0;

        // C++ class methods (HardwareOpusDecoder -> OpusDecoder, MultiStream -> MultiStream)
        std::unordered_map<std::string, uint64_t> cpp_aliases;
    };

    struct BcatFileHandle {
        std::ifstream stream;
        int64_t size = 0;
    };

    struct BcatDirHandle {
        std::vector<std::filesystem::path> entries;
        size_t index = 0;
    };

    struct EventFdSlot {
        bool used = false;
        uint64_t count = 0;
        uint32_t flags = 0;
    };

    HorizonServices() = default;

    // Register an imported SDK function address from startup-imports.tsv.
    void register_import(std::string_view name, uint64_t addr);

    // Return a host override for the given mangled/C symbol, or nullptr if not handled here.
    static GuestFn override_for(std::string_view name);

    // Allocate zero-initialized guest memory in the ServiceArenaBase region.
    uint64_t alloc_guest(HorizonBoot &horizon, uint64_t size, uint64_t align = 16);

    // Bind a guest nn::os::SystemEvent / SystemEventType to a kernel event handle.
    void bind_system_event(Ctx *ctx, uint64_t guest_ev_addr, bool signaled, bool auto_clear = false);

    // Lazily create a host-owned guest SystemEventType at a persistent guest address.
    uint64_t get_or_create_event_object(Ctx *ctx, uint64_t &slot_addr, bool signaled);

    // HardwareOpus C state mapping: guest HardwareOpusDecoderType* -> guest software OpusDecoderType*.
    uint64_t get_or_alloc_opus_soft(HorizonBoot &horizon, uint64_t hw_addr);
    uint64_t find_opus_soft(uint64_t hw_addr);
    uint64_t erase_opus_soft(uint64_t hw_addr);

    OpusImports opus;

    std::mutex mutex;
    uint64_t arena_cursor = 0;
    uint64_t arena_committed = 0;
    std::unordered_map<uint64_t, uint64_t> opus_soft_map;

    // Persistent guest addresses for host-owned SystemEventType objects & static strings.
    uint64_t ev_friends_notify = 0;
    uint64_t ev_friends_invite = 0;
    uint64_t ev_netclock = 0;
    uint64_t ev_ec_purchased = 0;
    uint64_t str_gai_unavailable = 0;
    uint64_t guest_errno_location = 0;

    // BCAT local cache state
    std::atomic_bool bcat_mounted{false};
    uint64_t next_bcat_token = 1;
    std::unordered_map<uint64_t, std::unique_ptr<BcatFileHandle>> bcat_files;
    std::unordered_map<uint64_t, std::unique_ptr<BcatDirHandle>> bcat_dirs;

    // NFP / NFC / NIFM state
    std::atomic_int nfc_state{0};
    std::atomic_int nfp_lib_state{0};
    std::atomic_int nfp_dev_state{0};
    std::atomic_int nifm_hold{0};

    // Process-local EventFd table (used by nn::socket::EventFd / Poll / Read / Write / Close)
    static constexpr int MaxEventFds = 64;
    EventFdSlot eventfds[MaxEventFds]{};

    // Steady-clock context cache for nn::time::GetSystemClockContext
    bool clock_ctx_made = false;
    uint8_t clock_ctx[0x20]{};
};

} // namespace pc_aot
