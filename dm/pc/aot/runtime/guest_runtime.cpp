// SPDX-License-Identifier: GPL-3.0-or-later
#include "guest_runtime.h"

#include <array>
#include <chrono>
#include <sstream>
#include <stdexcept>
#include <string>

uintptr_t g_membase = 0;

namespace {
pc_aot::GuestRuntime *active_runtime = nullptr;
uint64_t runtime_generation = 0;

const pc_aot::GuestRuntime &active() {
    if (!active_runtime) throw std::logic_error("No active AOT guest");
    return *active_runtime;
}
}

namespace pc_aot {
GuestRuntime::GuestRuntime(std::span<uint8_t> arena, Service service, Yield yield)
    : arena_(arena), generation_(++runtime_generation), service_(service), yield_(yield) {
    if (active_runtime || arena.empty()) throw std::logic_error("AOT requires one nonempty guest arena");
    g_membase = reinterpret_cast<uintptr_t>(arena.data());
    active_runtime = this;
}

GuestRuntime::~GuestRuntime() {
    active_runtime = nullptr;
    g_membase = 0;
}

void GuestRuntime::load(uint64_t address, std::span<const uint8_t> image,
                        std::span<const FnEntry> functions, uint64_t &base_symbol) {
    register_image(address, image.size(), functions, base_symbol);
    std::memmove(arena_.data() + address, image.data(), image.size());
}

void GuestRuntime::register_image(uint64_t address, size_t size,
                                  std::span<const FnEntry> functions, uint64_t &base_symbol) {
    if (!size || address % 4 || address > arena_.size() || size > arena_.size() - address)
        throw std::invalid_argument("Invalid AOT module range");
    const uint64_t end = address + size;
    const auto next = std::lower_bound(modules_.begin(), modules_.end(), address,
        [](const Module &module, uint64_t start) { return module.address < start; });
    if ((next != modules_.end() && end > next->address) ||
        (next != modules_.begin() && (next - 1)->address + (next - 1)->size > address))
        throw std::invalid_argument("Overlapping AOT modules");

    for (size_t i = 0; i < functions.size(); ++i) {
        const auto &entry = functions[i];
        if (entry.addr >= size || entry.addr % 4 || !entry.fn ||
            (i && functions[i - 1].addr >= entry.addr))
            throw std::invalid_argument("Invalid AOT function table");
    }

    modules_.insert(next, Module{address, size, functions});
    base_symbol = address;
}

void GuestRuntime::register_override(uint64_t address, GuestFn function) {
    if (!function || address >= arena_.size() || address % 4 ||
        !overrides_.emplace(address, function).second)
        throw std::invalid_argument("Invalid or duplicate AOT override");
    generation_ = ++runtime_generation;
}

GuestFn GuestRuntime::find_original(uint64_t address, uint64_t caller_lr) const {
    const auto next = std::upper_bound(modules_.begin(), modules_.end(), address,
        [](uint64_t target, const Module &module) { return target < module.address; });
    if (next != modules_.begin()) {
        const auto &module = *(next - 1);
        const uint64_t offset = address - module.address;
        if (offset < module.size) {
            if (const auto fn = lookup_fn(module.functions.data(), module.functions.size(), offset)) return fn;
        }
    }
    std::ostringstream message;
    message << "Unresolved AOT guest address " << address << " (0x" << std::hex << address
            << ") from LR 0x" << caller_lr;
    throw std::runtime_error(message.str());
}

GuestFn GuestRuntime::find(uint64_t address, uint64_t caller_lr) const {
    if (const auto override = overrides_.find(address); override != overrides_.end()) return override->second;
    return find_original(address, caller_lr);
}

void GuestRuntime::call_original(Ctx &context, uint64_t address) const {
    find_original(address, context.x[30])(&context);
}

// A translated guest repeatedly visits the same indirect call targets.
void GuestRuntime::call(Ctx &context, uint64_t address) const {
    struct Entry { uint64_t address; GuestFn fn; };
    static constexpr size_t count = 8192;
    struct Cache {
        uint64_t generation{};
        std::array<Entry, count> entries{};
    };
    thread_local Cache cache;
    if (cache.generation != generation_) [[unlikely]] {
        cache.entries.fill({});
        cache.generation = generation_;
    }
    auto &entry = cache.entries[(address >> 2) & (count - 1)];
    if (!entry.fn || entry.address != address) [[unlikely]] entry = {address, find(address, context.x[30])};
    entry.fn(&context);
}

void GuestRuntime::syscall(Ctx &context, uint32_t immediate) const {
    if (!service_) throw std::runtime_error("Unhandled AOT guest SVC " + std::to_string(immediate));
    service_(&context, immediate);
}

void GuestRuntime::yield(Ctx &context) const {
    if (!yield_) throw std::runtime_error("AOT guest yielded without a scheduler");
    yield_(&context);
}
} // namespace pc_aot

void call_indirect(Ctx *ctx, uint64_t target) { active().call(*ctx, target); }
void call_original(Ctx *ctx, uint64_t target) { active().call_original(*ctx, target); }
void guest_svc(Ctx *ctx, uint32_t imm) { active().syscall(*ctx, imm); }
void guest_yield(Ctx *ctx) { active().yield(*ctx); }

[[noreturn]] void guest_trap(Ctx *, uint64_t pc, uint32_t imm) {
    throw std::runtime_error("AOT guest trap at " + std::to_string(pc) + " (code " + std::to_string(imm) + ")");
}

[[noreturn]] void guest_unresolved_jump(Ctx *, uint64_t from, uint64_t target) {
    throw std::runtime_error("Unresolved AOT guest jump from " + std::to_string(from) + " to " + std::to_string(target));
}

uint64_t host_cntfrq() { return 19200000; }
uint64_t host_cntvct() {
    using namespace std::chrono;
    using Ticks = duration<uint64_t, std::ratio<1, 19200000>>;
    static const auto start = steady_clock::now();
    return duration_cast<Ticks>(steady_clock::now() - start).count();
}
