// SPDX-License-Identifier: GPL-3.0-or-later
#include "guest_runtime.h"

#include "nvn_boot.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <unordered_set>
#include <atomic>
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

#if defined(_WIN32) || (defined(__linux__) && defined(__x86_64__))
#include "horizon_boot.h"
#define INKYPAINT_NATIVE_FIBERS
#endif

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#define INKYPAINT_FIBER_ENTRY WINAPI
#elif defined(INKYPAINT_NATIVE_FIBERS)
#include <sys/mman.h>
#include <unistd.h>
#define INKYPAINT_FIBER_ENTRY
#endif

uintptr_t g_membase = 0;

namespace {
pc_aot::GuestRuntime *active_runtime = nullptr;
uint64_t runtime_generation = 0;

struct NvnCallTrace {
    std::array<uint64_t, 16> entries{};
    uint32_t count = 0, next = 0;
};
thread_local NvnCallTrace nvn_call_trace;

const pc_aot::GuestRuntime &active() {
    if (!active_runtime) throw std::logic_error("No active AOT guest");
    return *active_runtime;
}

#ifdef INKYPAINT_NATIVE_FIBERS
#ifndef _WIN32
struct alignas(16) LinuxFiberContext {
    uint64_t rbx;
    uint64_t rbp;
    uint64_t r12;
    uint64_t r13;
    uint64_t r14;
    uint64_t r15;
    uint64_t rsp;
    uint32_t mxcsr;
    uint16_t fcw;
    uint16_t pad;
};
static_assert(offsetof(LinuxFiberContext, rsp) == 48);
static_assert(offsetof(LinuxFiberContext, mxcsr) == 56);
static_assert(offsetof(LinuxFiberContext, fcw) == 60);

extern "C" void inkypaint_fiber_switch(LinuxFiberContext *from, const LinuxFiberContext *to) noexcept;
extern "C" void inkypaint_fiber_entry() noexcept;
extern "C" [[noreturn]] void inkypaint_fiber_trampoline(void *fiber) noexcept;

__asm__(
    ".text\n"
    ".p2align 4\n"
    ".globl inkypaint_fiber_switch\n"
    ".type inkypaint_fiber_switch, @function\n"
    "inkypaint_fiber_switch:\n"
    "  movq %rbx, 0(%rdi)\n"
    "  movq %rbp, 8(%rdi)\n"
    "  movq %r12, 16(%rdi)\n"
    "  movq %r13, 24(%rdi)\n"
    "  movq %r14, 32(%rdi)\n"
    "  movq %r15, 40(%rdi)\n"
    "  movq %rsp, 48(%rdi)\n"
    "  stmxcsr 56(%rdi)\n"
    "  fnstcw 60(%rdi)\n"
    "  movq 0(%rsi), %rbx\n"
    "  movq 8(%rsi), %rbp\n"
    "  movq 16(%rsi), %r12\n"
    "  movq 24(%rsi), %r13\n"
    "  movq 32(%rsi), %r14\n"
    "  movq 40(%rsi), %r15\n"
    "  movq 48(%rsi), %rsp\n"
    "  ldmxcsr 56(%rsi)\n"
    "  fldcw 60(%rsi)\n"
    "  ret\n"
    ".size inkypaint_fiber_switch, .-inkypaint_fiber_switch\n"
    ".p2align 4\n"
    ".globl inkypaint_fiber_entry\n"
    ".type inkypaint_fiber_entry, @function\n"
    "inkypaint_fiber_entry:\n"
    "  movq %r12, %rdi\n"
    "  jmp inkypaint_fiber_trampoline\n"
    ".size inkypaint_fiber_entry, .-inkypaint_fiber_entry\n"
);
#endif

class NativeFiber {
public:
    using Entry = void (INKYPAINT_FIBER_ENTRY *)(void *);

    ~NativeFiber() {
#ifdef _WIN32
        if (converted_) ConvertFiberToThread();
        else if (stack_owned_) DeleteFiber(handle_);
#else
        if (mapping_) munmap(mapping_, mapping_size_);
#endif
    }

    void attach_root() {
#ifdef _WIN32
        handle_ = IsThreadAFiber() ? GetCurrentFiber() : nullptr;
        if (!handle_) {
            handle_ = ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
            if (!handle_) throw std::runtime_error("Could not convert AOT guest thread to a Windows fiber");
            converted_ = true;
        }
#endif
    }

    void create(Entry entry, void *argument) {
#ifdef _WIN32
        handle_ = CreateFiberEx(0, 0, FIBER_FLAG_FLOAT_SWITCH, entry, argument);
        if (!handle_) throw std::runtime_error("Could not allocate a Windows AOT fiber stack");
        stack_owned_ = true;
#else
        const long page_size = sysconf(_SC_PAGESIZE);
        if (page_size <= 0) throw std::runtime_error("Could not determine the Linux page size");
        constexpr size_t stack_size = 2 * 1024 * 1024;
        const auto guard_size = static_cast<size_t>(page_size);
        mapping_size_ = ((stack_size + guard_size - 1) / guard_size + 2) * guard_size;
        void *base = mmap(nullptr, mapping_size_, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (base == MAP_FAILED) throw std::runtime_error("Could not reserve a Linux AOT fiber stack");
        mapping_ = static_cast<char *>(base);
        auto *stack = mapping_ + guard_size;
        const size_t usable = mapping_size_ - 2 * guard_size;
        if (mprotect(stack, usable, PROT_READ | PROT_WRITE) != 0)
            throw std::runtime_error("Could not initialize a Linux AOT fiber stack");
        entry_ = entry;
        argument_ = argument;
        const uintptr_t top = reinterpret_cast<uintptr_t>(stack + usable) & ~uintptr_t(15);
        auto *sp = reinterpret_cast<uint64_t *>(top - 16);
        sp[0] = reinterpret_cast<uint64_t>(&inkypaint_fiber_entry);
        sp[1] = 0;
        context_ = {};
        context_.rsp = reinterpret_cast<uint64_t>(sp);
        context_.r12 = reinterpret_cast<uint64_t>(this);
        uint32_t mxcsr = 0x1f80;
        uint16_t fcw = 0x037f;
        __asm__ volatile("stmxcsr %0; fnstcw %1" : "=m"(mxcsr), "=m"(fcw));
        context_.mxcsr = mxcsr;
        context_.fcw = fcw;
#endif
    }

    void switch_to(NativeFiber &next) {
#ifdef _WIN32
        ::SwitchToFiber(next.handle_);
#else
        inkypaint_fiber_switch(&context_, &next.context_);
#endif
    }

#ifndef _WIN32
    [[noreturn]] void run_entry() noexcept {
        entry_(argument_);
        std::terminate();
    }
#endif

private:
#ifdef _WIN32
    void *handle_ = nullptr;
    bool stack_owned_ = false;
    bool converted_ = false;
#else
    LinuxFiberContext context_{};
    char *mapping_ = nullptr;
    size_t mapping_size_ = 0;
    Entry entry_ = nullptr;
    void *argument_ = nullptr;
#endif
};

#ifndef _WIN32
extern "C" [[noreturn]] void inkypaint_fiber_trampoline(void *fiber) noexcept {
    static_cast<NativeFiber *>(fiber)->run_entry();
}
#endif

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
    NativeFiber native;
    bool root = false;
};

struct GuestFiberRegistry {
    std::mutex mutex;
    std::condition_variable changed;
    uint32_t waiters = 0;
    std::unordered_map<uint64_t, std::unique_ptr<GuestFiber>> owned;
    std::unordered_map<uint64_t, GuestFiber *> suspended;

    void finalize(uint64_t slot) {
        std::unique_ptr<GuestFiber> retired;
        bool wake = false;
        {
            std::lock_guard lock(mutex);
            const auto fiber = owned.find(slot);
            if (fiber == owned.end()) return;
            if (!suspended.erase(slot))
                throw std::runtime_error("Cannot finalize a running guest fiber");
            retired = std::move(fiber->second);
            owned.erase(fiber);
            wake = waiters > 0;
        }
        if (wake) changed.notify_all();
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
    void dispatch(Ctx &context) {
        if (!root_.root) initialize(context);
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
        current_->native.switch_to(scheduler_);
        if (from_root && failure_) std::rethrow_exception(std::exchange(failure_, {}));
    }

    [[noreturn]] void fail(std::exception_ptr failure) {
        failure_ = std::move(failure);
        current_->native.switch_to(scheduler_);
        std::terminate();
    }

private:
    void initialize(Ctx &context) {
        root_.native.attach_root();
        scheduler_.create(schedule, this);
        root_.root = true;
        root_.context = &context;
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
        if (registry.waiters > 0) registry.changed.notify_all();
        if (!root_.context->halt.load(std::memory_order_relaxed) &&
            !registry.suspended.contains(incoming_) && registry.owned.contains(incoming_)) {
            ++registry.waiters;
            registry.changed.wait(lock, [&] {
                return root_.context->halt.load(std::memory_order_relaxed) ||
                       registry.suspended.contains(incoming_) || !registry.owned.contains(incoming_);
            });
            --registry.waiters;
        }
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
            created->native.create(enter, created.get());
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

    static void INKYPAINT_FIBER_ENTRY enter(void *argument);

    static void INKYPAINT_FIBER_ENTRY schedule(void *argument) {
        auto &thread = *static_cast<GuestFiberThread *>(argument);
        try {
            while (!thread.failure_) {
                thread.current_ = thread.select_next();
                activate_context(*thread.current_->context);
                thread.scheduler_.switch_to(thread.current_->native);
            }
        } catch (...) {
            thread.failure_ = std::current_exception();
        }
        {
            std::lock_guard lock(fiber_registry.mutex);
            std::erase_if(fiber_registry.suspended, [&](const auto &entry) { return entry.second == &thread.root_; });
        }
        activate_context(*thread.root_.context);
        thread.scheduler_.switch_to(thread.root_.native);
        std::terminate();
    }

    GuestFiber root_;
    GuestFiber *current_ = &root_;
    NativeFiber scheduler_;
    uint64_t outgoing_ = 0;
    uint64_t incoming_ = 0;
    std::exception_ptr failure_;
};

thread_local std::unique_ptr<GuestFiberThread> guest_fibers;

// A native fiber may resume on a different worker. Reload the OS
// thread's scheduler in a separate function when reporting an exception there.
[[gnu::noinline, noreturn]] void fail_current_fiber(std::exception_ptr failure) {
    guest_fibers->fail(std::move(failure));
}

void INKYPAINT_FIBER_ENTRY GuestFiberThread::enter(void *argument) {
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
#ifdef INKYPAINT_NATIVE_FIBERS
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
#ifdef INKYPAINT_NATIVE_FIBERS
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

bool GuestRuntime::has_function(uint64_t address) const {
    for (const auto &module : modules_)
        if (address >= module.address && address - module.address < module.size)
            return lookup_fn(module.functions.data(), module.functions.size(), address - module.address) != nullptr;
    return false;
}

GuestFn GuestRuntime::override_at(uint64_t address) const {
    const auto found = overrides_.find(address);
    return found == overrides_.end() ? nullptr : found->second;
}

void GuestRuntime::replace_override(uint64_t address, GuestFn function) {
    if (!function || address >= arena_.size() || address % 4)
        throw std::invalid_argument("Invalid AOT override");
    overrides_[address] = function;
    generation_ = ++runtime_generation;
}

bool GuestRuntime::register_fiber_override(std::string_view name, uint64_t address) {
    if (name == "_ZN2nn2os6detail20DispatchFiberContextEPPNS1_22FiberContextForHorizonES4_") {
        dispatch_fiber_address_ = address;
#ifdef INKYPAINT_NATIVE_FIBERS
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
#ifdef INKYPAINT_NATIVE_FIBERS
            if (active().dispatch_fiber_layout_matches_) {
                if (!guest_fibers) guest_fibers = std::make_unique<GuestFiberThread>();
                guest_fibers->dispatch(*context);
                return;
            }
#ifdef _WIN32
            throw std::runtime_error("Unsupported SDK fiber register frame");
#endif
#endif
            active().call_original(*context, active().dispatch_fiber_address_);
        });
        return true;
    }
    if (name == "_ZN2nn2os13FinalizeFiberEPNS0_9FiberTypeE") {
        finalize_fiber_address_ = address;
        register_override(address, [](Ctx *context) {
#ifdef INKYPAINT_NATIVE_FIBERS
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
// 2-way set-associative 2048-set (64 KiB) cache keeps L2 pressure 8x lower than a 512 KiB
// 1-way table while eliminating ping-pong conflict misses between hot virtual methods.
void GuestRuntime::call(Ctx &context, uint64_t address) const {
    struct Set {
        uint64_t a0;
        GuestFn f0;
        uint64_t a1;
        GuestFn f1;
    };
    static constexpr size_t kSets = 2048;
    struct Cache {
        uint64_t generation{};
        std::array<Set, kSets> sets{};
    };
    thread_local Cache cache;
    if (cache.generation != generation_) [[unlikely]] {
        cache.sets.fill({});
        cache.generation = generation_;
    }
    // NVN calls are rare next to guest-internal ones and reach host code that talks to the
    // graphics driver, so record them: a driver fault on this thread names the call it was in.
    if (address >= pc_aot::NvnEntryBase) [[unlikely]] {
        auto &trace = nvn_call_trace;
        trace.entries[trace.next] = address;
        trace.next = (trace.next + 1u) % static_cast<uint32_t>(trace.entries.size());
        trace.count = std::min<uint32_t>(trace.count + 1u, static_cast<uint32_t>(trace.entries.size()));
    }
    const size_t idx = ((address >> 2) ^ (address >> 13)) & (kSets - 1);
    auto &set = cache.sets[idx];
    if (set.a0 == address && set.f0) [[likely]] {
        set.f0(&context);
        return;
    }
    if (set.a1 == address && set.f1) [[likely]] {
        const GuestFn fn = set.f1;
        std::swap(set.a0, set.a1);
        std::swap(set.f0, set.f1);
        fn(&context);
        return;
    }
    const GuestFn fn = find(address, context.x[30]);
    set.a1 = set.a0;
    set.f1 = set.f0;
    set.a0 = address;
    set.f0 = fn;
    fn(&context);
}

void GuestRuntime::syscall(Ctx &context, uint32_t immediate) const {
    if (!service_) throw std::runtime_error("Unhandled AOT guest SVC " + std::to_string(immediate));
    service_(&context, immediate);
}

void GuestRuntime::yield(Ctx &context) const {
    if (!yield_) throw std::runtime_error("AOT guest yielded without a scheduler");
    yield_(&context);
}

// The NVN entry-point addresses the faulting thread called, oldest first (at most cap).
size_t last_nvn_calls(uint64_t *out, size_t cap) {
    const auto &trace = nvn_call_trace;
    const auto n = std::min(cap, static_cast<size_t>(trace.count));
    for (size_t i = 0; i < n; ++i) {
        const auto idx = (trace.next + trace.entries.size() - n + i) % trace.entries.size();
        out[i] = trace.entries[idx];
    }
    return n;
}
} // namespace pc_aot

// Development: DM_PC_CALL_TRACE=1 logs, for 15 s after pc_aot::start_call_trace(), every distinct
// x16 a guest indirect call goes through (for an import stub, its GOT slot) with the target and the
// return address. Found which step a game takes after a given event without a debugger.
namespace {
std::atomic<int64_t> call_trace_until{0};
void trace_indirect_call(const Ctx *ctx, uint64_t target) {
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count();
    if (now > call_trace_until.load(std::memory_order_relaxed)) {
        call_trace_until.store(0, std::memory_order_relaxed);
        return;
    }
    static std::mutex mu;
    static std::unordered_set<uint64_t> seen;
    std::lock_guard lock(mu);
    if (seen.size() >= 4000 || !seen.insert(ctx->x[16]).second) return;
    std::fprintf(stderr, "[call] x16=%#llx target=%#llx lr=%#llx\n", (unsigned long long)ctx->x[16],
                 (unsigned long long)target, (unsigned long long)ctx->x[30]);
}
} // namespace

namespace pc_aot {
void start_call_trace() {
    static const bool enabled = [] {
        const char *v = std::getenv("DM_PC_CALL_TRACE");
        return v && std::strcmp(v, "1") == 0;
    }();
    if (!enabled) return;
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count();
    std::fprintf(stderr, "[call] trace started for 15 s\n");
    call_trace_until.store(now + 15000, std::memory_order_relaxed);
}
} // namespace pc_aot

void call_indirect(Ctx *ctx, uint64_t target) {
    if (!active_runtime) [[unlikely]] active();
    if (call_trace_until.load(std::memory_order_relaxed)) [[unlikely]] trace_indirect_call(ctx, target);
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
