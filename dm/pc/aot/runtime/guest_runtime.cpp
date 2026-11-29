// SPDX-License-Identifier: GPL-3.0-or-later
#include "guest_runtime.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

#ifdef _WIN32
#include "horizon_boot.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

uintptr_t g_membase = 0;

namespace {
pc_aot::GuestRuntime *active_runtime = nullptr;
uint64_t runtime_generation = 0;

const pc_aot::GuestRuntime &active() {
    if (!active_runtime) throw std::logic_error("No active AOT guest");
    return *active_runtime;
}

#ifdef _WIN32
// Register frame used by the SDK's DispatchFiberContext. Saving and restoring
// are separate so two workers can both publish a suspension before resuming.
struct alignas(16) SdkFiberFrame {
    uint64_t x0;
    uint64_t x19_to_x29[11];
    uint64_t lr;
    uint64_t x1;
    V128 v8_to_v15[8];
};
static_assert(sizeof(SdkFiberFrame) == 0xf0 && offsetof(SdkFiberFrame, lr) == 0x60);

struct GuestFiber {
    Ctx registers{};
    Ctx *context = &registers;
    void *native = nullptr;
    bool root = false;
    ~GuestFiber() { if (native && !root) DeleteFiber(native); }
};

struct GuestFiberRegistry {
    std::mutex mutex;
    std::condition_variable changed;
    std::unordered_map<uint64_t, std::unique_ptr<GuestFiber>> owned;
    std::unordered_map<uint64_t, GuestFiber *> suspended;

    void finalize(uint64_t slot) {
        std::unique_ptr<GuestFiber> retired;
        {
            std::lock_guard lock(mutex);
            const auto fiber = owned.find(slot);
            if (fiber == owned.end()) return;
            if (!suspended.erase(slot))
                throw std::runtime_error("Cannot finalize a running guest fiber");
            retired = std::move(fiber->second);
            owned.erase(fiber);
        }
        changed.notify_all();
    }
};

GuestFiberRegistry fiber_registry;

void copy_registers(Ctx &dest, const Ctx &from) {
    std::ranges::copy(from.x, dest.x);
    std::ranges::copy(from.v, dest.v);
    dest.sp = from.sp;
    dest.n = from.n;
    dest.z = from.z;
    dest.cf = from.cf;
    dest.vf = from.vf;
    dest.fpcr = from.fpcr;
    dest.fpsr = from.fpsr;
    dest.tpidr_el0 = from.tpidr_el0;
    dest.tpidrro_el0 = from.tpidrro_el0;
    dest.excl_addr = from.excl_addr;
    dest.excl_val = from.excl_val;
    dest.excl_val2 = from.excl_val2;
    dest.rt = from.rt;
}

void activate_context(Ctx &context) {
    if (auto *horizon = static_cast<pc_aot::HorizonBoot *>(context.rt))
        horizon->threads.activate_fiber_context(context);
}

class GuestFiberThread {
public:
    ~GuestFiberThread() {
        if (scheduler_) DeleteFiber(scheduler_);
        if (converted_) ConvertFiberToThread();
    }

    void dispatch(Ctx &context) {
        if (!root_.native) initialize(context);
        if (current_->context != &context)
            throw std::runtime_error("Guest fiber switched with a different register context");
        outgoing_ = context.x[0];
        incoming_ = context.x[1];
        if (!outgoing_ || !incoming_ || outgoing_ == incoming_)
            throw std::runtime_error("Invalid SDK fiber context switch");

        SdkFiberFrame frame{};
        std::copy_n(context.x + 19, 11, frame.x19_to_x29);
        std::copy_n(context.v + 8, 8, frame.v8_to_v15);
        frame.lr = context.x[30];
        const uint64_t stack = context.sp - sizeof(frame);
        st(stack, frame);
        st(outgoing_, stack);

        // Only a root can read this thread's state after returning here. A
        // guest fiber can be resumed on a different worker.
        const bool from_root = current_->root;
        ::SwitchToFiber(scheduler_);
        if (from_root && failure_) std::rethrow_exception(std::exchange(failure_, {}));
    }

    [[noreturn]] void fail(std::exception_ptr failure) {
        failure_ = std::move(failure);
        ::SwitchToFiber(scheduler_);
        std::terminate();
    }

private:
    void initialize(Ctx &context) {
        root_.root = true;
        root_.context = &context;
        root_.native = IsThreadAFiber() ? GetCurrentFiber() : nullptr;
        if (!root_.native) {
            root_.native = ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
            if (!root_.native) throw std::runtime_error("Could not convert AOT guest thread to a Windows fiber");
            converted_ = true;
        }
        scheduler_ = CreateFiberEx(0, 0, FIBER_FLAG_FLOAT_SWITCH, schedule, this);
        if (!scheduler_) throw std::runtime_error("Could not allocate the AOT fiber scheduler");
    }

    GuestFiber *select_next() {
        Ctx incoming_registers{};
        copy_registers(incoming_registers, *current_->context);
        // Keep a stable context for interruption while we wait on the scheduler.
        activate_context(*root_.context);

        auto &registry = fiber_registry;
        std::unique_lock lock(registry.mutex);
        // This instruction runs on the scheduler stack. The departing fiber
        // is now fully suspended and can safely be claimed by any worker.
        if (!registry.suspended.emplace(outgoing_, current_).second)
            throw std::runtime_error("Guest fiber context is already suspended");
        registry.changed.notify_all();
        registry.changed.wait(lock, [&] {
            return root_.context->halt.load(std::memory_order_relaxed) ||
                   registry.suspended.contains(incoming_) || !registry.owned.contains(incoming_);
        });
        if (root_.context->halt.load(std::memory_order_relaxed)) {
            lock.unlock();
            active().yield(*root_.context);
            throw std::runtime_error("AOT fiber scheduler interrupted");
        }

        auto next = registry.suspended.find(incoming_);
        const auto stack = ld<uint64_t>(incoming_);
        const auto frame = ld<SdkFiberFrame>(stack);
        GuestFiber *fiber;
        if (next == registry.suspended.end()) {
            // InitializeFiber writes the FiberType as x0 in a fresh frame.
            // A suspended frame contains zero and must have a native stack.
            if (!frame.x0) throw std::runtime_error("Saved guest fiber has no suspended native stack");
            auto created = std::make_unique<GuestFiber>();
            created->native = CreateFiberEx(0, 0, FIBER_FLAG_FLOAT_SWITCH, enter, created.get());
            if (!created->native) throw std::runtime_error("Could not allocate an AOT guest fiber");
            fiber = registry.owned.emplace(incoming_, std::move(created)).first->second.get();
        } else {
            fiber = next->second;
            if (fiber->root && fiber != &root_)
                throw std::runtime_error("Cannot migrate a guest thread's root stack");
            registry.suspended.erase(next);
        }

        auto &context = *fiber->context;
        copy_registers(context, incoming_registers);
        context.sp = stack + sizeof(frame);
        context.x[0] = frame.x0;
        context.x[1] = frame.x1;
        context.x[2] = stack;
        context.x[30] = frame.lr;
        std::ranges::copy(frame.x19_to_x29, context.x + 19);
        std::ranges::copy(frame.v8_to_v15, context.v + 8);
        return fiber;
    }

    static void WINAPI enter(void *argument);

    static void WINAPI schedule(void *argument) {
        auto &thread = *static_cast<GuestFiberThread *>(argument);
        try {
            while (!thread.failure_) {
                thread.current_ = thread.select_next();
                activate_context(*thread.current_->context);
                ::SwitchToFiber(thread.current_->native);
            }
        } catch (...) {
            thread.failure_ = std::current_exception();
        }
        {
            std::lock_guard lock(fiber_registry.mutex);
            std::erase_if(fiber_registry.suspended, [&](const auto &entry) { return entry.second == &thread.root_; });
        }
        activate_context(*thread.root_.context);
        ::SwitchToFiber(thread.root_.native);
        std::terminate();
    }

    GuestFiber root_;
    GuestFiber *current_ = &root_;
    void *scheduler_ = nullptr;
    bool converted_ = false;
    uint64_t outgoing_ = 0;
    uint64_t incoming_ = 0;
    std::exception_ptr failure_;
};

thread_local std::unique_ptr<GuestFiberThread> guest_fibers;

// Windows may resume a native fiber on a different worker. Reload the OS
// thread's scheduler in a separate function when reporting an exception there.
[[gnu::noinline, noreturn]] void fail_current_fiber(std::exception_ptr failure) {
    guest_fibers->fail(std::move(failure));
}

void WINAPI GuestFiberThread::enter(void *argument) {
    auto &fiber = *static_cast<GuestFiber *>(argument);
    try {
        active().call(*fiber.context, fiber.context->x[30]);
        throw std::runtime_error("Guest fiber returned without dispatching back to its thread");
    } catch (...) {
        fail_current_fiber(std::current_exception());
    }
}
#endif
}

namespace pc_aot {
void notify_guest_fiber_waiters() {
#ifdef _WIN32
    std::lock_guard lock(fiber_registry.mutex);
    fiber_registry.changed.notify_all();
#endif
}

GuestRuntime::GuestRuntime(std::span<uint8_t> arena, Service service, Yield yield)
    : arena_(arena), generation_(++runtime_generation), service_(service), yield_(yield) {
    if (active_runtime || arena.empty()) throw std::logic_error("AOT requires one nonempty guest arena");
    g_membase = reinterpret_cast<uintptr_t>(arena.data());
    active_runtime = this;
}

GuestRuntime::~GuestRuntime() {
#ifdef _WIN32
    guest_fibers.reset();
    fiber_registry.suspended.clear();
    fiber_registry.owned.clear();
#endif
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

bool GuestRuntime::register_fiber_override(std::string_view name, uint64_t address) {
    if (name == "_ZN2nn2os6detail20DispatchFiberContextEPPNS1_22FiberContextForHorizonES4_") {
        dispatch_fiber_address_ = address;
#ifdef _WIN32
        // Match the SDK's position-independent save/restore routine before
        // interpreting its suspended register frames on the scheduler stack.
        constexpr size_t dispatcher_size = 120;
        if (address <= arena_.size() && dispatcher_size <= arena_.size() - address) {
            uint64_t fingerprint = 14695981039346656037ull;
            for (uint8_t byte : arena_.subspan(address, dispatcher_size)) {
                fingerprint ^= byte;
                fingerprint *= 1099511628211ull;
            }
            dispatch_fiber_layout_matches_ = fingerprint == 0xb507810e21c7ea66ull;
        }
#endif
        register_override(address, [](Ctx *context) {
#ifdef _WIN32
            if (!active().dispatch_fiber_layout_matches_)
                throw std::runtime_error("Unsupported SDK fiber register frame");
            if (!guest_fibers) guest_fibers = std::make_unique<GuestFiberThread>();
            guest_fibers->dispatch(*context);
#else
            active().call_original(*context, active().dispatch_fiber_address_);
#endif
        });
        return true;
    }
    if (name == "_ZN2nn2os13FinalizeFiberEPNS0_9FiberTypeE") {
        finalize_fiber_address_ = address;
        register_override(address, [](Ctx *context) {
#ifdef _WIN32
            // FiberType holds the FiberContextForHorizon pointer at offset 0x50.
            if (active().dispatch_fiber_layout_matches_) fiber_registry.finalize(context->x[0] + 0x50);
#endif
            active().call_original(*context, active().finalize_fiber_address_);
        });
        return true;
    }
    return false;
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
    static constexpr size_t count = 32768;
    struct Cache {
        uint64_t generation{};
        std::array<Entry, count> entries{};
    };
    thread_local Cache cache;
    if (cache.generation != generation_) [[unlikely]] {
        cache.entries.fill({});
        cache.generation = generation_;
    }
    const size_t idx = ((address >> 2) ^ (address >> 17)) & (count - 1);
    auto &entry = cache.entries[idx];
    if (entry.address != address || !entry.fn) [[unlikely]] entry = {address, find(address, context.x[30])};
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

void call_indirect(Ctx *ctx, uint64_t target) {
    if (!active_runtime) [[unlikely]] active();
    active_runtime->call(*ctx, target);
}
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
#ifdef _WIN32
    static const struct QpcState {
        int64_t freq;
        int64_t start;
        QpcState() {
            LARGE_INTEGER f{}, s{};
            QueryPerformanceFrequency(&f);
            QueryPerformanceCounter(&s);
            freq = f.QuadPart > 0 ? f.QuadPart : 10000000LL;
            start = s.QuadPart;
        }
    } qpc;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const uint64_t dt = static_cast<uint64_t>(now.QuadPart - qpc.start);
    return static_cast<uint64_t>((static_cast<unsigned __int128>(dt) * 19200000ull) / static_cast<uint64_t>(qpc.freq));
#else
    using namespace std::chrono;
    using Ticks = duration<uint64_t, std::ratio<1, 19200000>>;
    static const auto start = steady_clock::now();
    return duration_cast<Ticks>(steady_clock::now() - start).count();
#endif
}
