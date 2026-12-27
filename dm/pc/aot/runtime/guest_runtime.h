// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "table.h"

#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pc_aot {

// The host owns the fastmem arena and keeps it alive for the runtime. The
// lifter uses a process-wide base, so a process runs one guest at a time.
class GuestRuntime {
public:
    using Service = void (*)(Ctx *, uint32_t);
    using Yield = void (*)(Ctx *);

    GuestRuntime(std::span<uint8_t> arena, Service service, Yield yield = nullptr);
    ~GuestRuntime();
    GuestRuntime(const GuestRuntime &) = delete;
    GuestRuntime &operator=(const GuestRuntime &) = delete;

    // Install modules before executing any guest code. image and functions
    // are linker output prepared by the host. base_symbol is the generated
    // module base read by every lifted function.
    void load(uint64_t address, std::span<const uint8_t> image, std::span<const FnEntry> functions,
              uint64_t &base_symbol);

    void register_image(uint64_t address, size_t size, std::span<const FnEntry> functions,
                        uint64_t &base_symbol);

    // Install overrides before executing guest code.
    void register_override(uint64_t address, GuestFn function);
    bool register_fiber_override(std::string_view name, uint64_t address);

    // For plugins, before executing guest code too: whether a function of the game starts at address, the override
    // there (null when there is none), and an override in place of it.
    bool has_function(uint64_t address) const;
    GuestFn override_at(uint64_t address) const;
    void replace_override(uint64_t address, GuestFn function);

    void call(Ctx &context, uint64_t address) const;
    void call_original(Ctx &context, uint64_t address) const;
    void syscall(Ctx &context, uint32_t immediate) const;
    void yield(Ctx &context) const;

private:
    struct Module {
        uint64_t address, size;
        std::span<const FnEntry> functions;
    };

    GuestFn find(uint64_t address, uint64_t caller_lr) const;
    GuestFn find_original(uint64_t address, uint64_t caller_lr) const;

    std::span<uint8_t> arena_;
    uint64_t generation_;
    Service service_;
    Yield yield_;
    std::vector<Module> modules_;
    std::unordered_map<uint64_t, GuestFn> overrides_;
    uint64_t dispatch_fiber_address_ = 0;
    uint64_t finalize_fiber_address_ = 0;
    bool dispatch_fiber_layout_matches_ = false;
};

} // namespace pc_aot

void call_original(Ctx *ctx, uint64_t target);

namespace pc_aot {
void notify_guest_fiber_waiters();
// The NVN entry points the faulting thread called, oldest first (at most cap).
size_t last_nvn_calls(uint64_t *out, size_t cap);
}
