// SPDX-License-Identifier: GPL-3.0-or-later
#include "horizon_threads.h"
#include "guest_runtime.h"
#include "startup.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace pc_aot {
namespace {
constexpr uint32_t InvalidHandle = 0xe401;
constexpr uint32_t InvalidState = 0xfa01;
constexpr uint32_t InvalidAddress = 0xcc01;
constexpr uint32_t InvalidEnum = 0xf001;
constexpr uint32_t TimedOut = 0xea01;
constexpr uint32_t Cancelled = 0xec01;
constexpr uint32_t WaitersBit = 0x40000000;
constexpr uint32_t CurrentThread = 0xffff8000;
constexpr uint32_t FirstWorker = BootThreadHandle + 1;
constexpr uint32_t WorkerLimit = FirstWorker + 128;
constexpr uint64_t WorkerTlsBase = BootTlsBase + 0x10000;
constexpr uint64_t WorkerTlsStride = 0x4000; // Also aligned on Apple silicon.
thread_local uint32_t current_handle = BootThreadHandle;
thread_local HorizonThreads *current_owner = nullptr;
thread_local void *current_thread_ptr = nullptr;

struct ExitThread {};
} // namespace

HorizonThreads::HorizonThreads(GuestArena &arena, std::condition_variable *extra_cv)
    : arena_(arena), extra_cv_(extra_cv) {
    main_.id = BootThreadId;
    next_id_ = BootThreadId + 1;
}

HorizonThreads::~HorizonThreads() {
    stop();
    if (current_owner == this) {
        current_owner = nullptr;
        current_thread_ptr = nullptr;
    }
}

void HorizonThreads::stop() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        halt_all_.store(true, std::memory_order_release);
        for (auto &[handle, thread] : workers_) {
            thread.context.halt.store(1, std::memory_order_relaxed);
            if (auto *ac = thread.active_context.load(std::memory_order_acquire))
                ac->halt.store(1, std::memory_order_relaxed);
        }
        for (auto *w : waits_) w->cv.notify_one();
    }
    changed_.notify_all();
    notify_guest_fiber_waiters();
    if (extra_cv_) extra_cv_->notify_all();
    for (auto &[handle, thread] : workers_)
        if (thread.host.joinable()) thread.host.join();
}

void HorizonThreads::attach_main(Ctx &context) {
    main_context_ = &context;
    current_handle = BootThreadHandle;
    current_owner = this;
    current_thread_ptr = &main_;
}

void HorizonThreads::activate_fiber_context(Ctx &context) {
    if (current_owner == this && current_thread_ptr) {
        auto *thread = static_cast<Thread *>(current_thread_ptr);
        thread->active_context.store(&context, std::memory_order_release);
        context.halt.store(halt_all_.load(std::memory_order_acquire) ? 1u : 0u, std::memory_order_relaxed);
        return;
    }
    std::lock_guard lock(mutex_);
    if (auto *thread = find(CurrentThread)) {
        current_owner = this;
        current_thread_ptr = thread;
        thread->active_context.store(&context, std::memory_order_release);
        context.halt.store((stopping_ || failure_) ? 1u : 0u, std::memory_order_relaxed);
    }
}

HorizonThreads::Thread *HorizonThreads::find(uint32_t handle) {
    const bool self = handle == CurrentThread;
    if (self) handle = current_handle;
    if (handle == BootThreadHandle) return &main_;
    const auto slot = workers_.find(handle);
    return slot == workers_.end() || (slot->second.closed && !self) ? nullptr : &slot->second;
}

void HorizonThreads::reap() {
    for (auto slot = workers_.begin(); slot != workers_.end();) {
        auto &thread = slot->second;
        if (thread.closed && (thread.exited || !thread.host.joinable())) {
            if (thread.host.joinable()) thread.host.join();
            slot = workers_.erase(slot);
        } else ++slot;
    }
}

void HorizonThreads::create(Ctx &context) {
    const auto entry = context.x[1];
    const auto priority = static_cast<uint32_t>(context.x[4]);
    const auto ideal = static_cast<int32_t>(context.x[5]);
    const auto stack_top = context.x[3] & ~uint64_t(15);
    if (!stack_top || arena_.writable(stack_top - 1, 1).empty() || (entry & 3) || !entry) {
        context.x[0] = 0xcc01;
        return;
    }
    if (priority >= 64) {
        context.x[0] = 0xe001;
        return;
    }
    // Tegra X1 has 4 CPU cores (0..3); Atmosphere/exlaunch code mods (e.g. Flexlion)
    // can spawn background threads on core 3 while games still see GuestCoreMask (0..2).
    if (ideal < -2 || ideal >= 4) {
        context.x[0] = 0xe201;
        return;
    }

    reap();
    auto available = FirstWorker;
    while (available < WorkerLimit && std::ranges::any_of(workers_, [available](const auto &slot) {
        return slot.second.tls_slot == available;
    })) ++available;
    if (available == WorkerLimit || next_handle_ >= 0xd0000) {
        context.x[0] = 0xce01;
        return;
    }
    const auto tls = WorkerTlsBase + (available - FirstWorker) * WorkerTlsStride;
    if (arena_.query(tls).state == GuestArena::State::Free)
        arena_.commit(tls, 0x1000, GuestArena::State::ThreadLocal);
    std::memset(hp(tls), 0, 0x1000);
    const auto handle = next_handle_++;
    auto &thread = workers_.try_emplace(handle).first->second;
    thread.id = next_id_++;
    thread.tls_slot = available;
    thread.entry = entry;
    thread.priority = priority;
    thread.core = ideal >= 0 ? static_cast<uint32_t>(ideal) : 0;
    thread.mask = uint64_t(1) << thread.core;
    thread.context.x[0] = context.x[2];
    thread.context.sp = stack_top;
    thread.context.tpidrro_el0 = tls;
    thread.context.rt = context.rt;
    context.x[0] = 0;
    context.x[1] = handle;
}

void HorizonThreads::start(Ctx &context) {
    const auto handle = static_cast<uint32_t>(context.x[0]);
    auto *thread = find(handle);
    if (!thread) {
        context.x[0] = InvalidHandle;
        return;
    }
    if (!main_context_ || thread == &main_ || thread->host.joinable()) {
        context.x[0] = InvalidState;
        return;
    }
    try {
        thread->host = std::thread([this, thread, handle] {
            current_handle = handle;
            current_owner = this;
            current_thread_ptr = thread;
            run(*thread);
            current_owner = nullptr;
            current_thread_ptr = nullptr;
        });
    } catch (const std::system_error &) {
        context.x[0] = 0xce01;
        return;
    }
    context.x[0] = 0;
}

void HorizonThreads::run(Thread &thread) {
    std::exception_ptr failure;
    try {
        check_interrupt(thread.context);
        if (std::getenv("DM_PC_IPC_TRACE"))
            std::fprintf(stderr, "Starting PC guest thread %#x at %#llx\n", current_handle,
                         static_cast<unsigned long long>(thread.entry));
        call_indirect(&thread.context, thread.entry);
        throw std::runtime_error("Guest worker returned without calling ExitThread");
    } catch (const ExitThread &) {
    } catch (const std::exception &error) {
        std::fprintf(stderr, "[RED] PC guest worker thread %#x exception: %s\n",
                     current_handle, error.what());
        failure = std::current_exception();
    } catch (...) {
        std::fprintf(stderr, "[RED] PC guest worker thread %#x unknown exception\n",
                     current_handle);
        failure = std::current_exception();
    }

    {
        std::lock_guard lock(mutex_);
        thread.exited = true;
        thread.active_context.store(nullptr, std::memory_order_release);
        if (failure && !failure_ && !stopping_) {
            failure_ = failure;
            halt_all_.store(true, std::memory_order_release);
            main_context_->halt.store(1, std::memory_order_relaxed);
            if (auto *ac = main_.active_context.load(std::memory_order_acquire))
                ac->halt.store(1, std::memory_order_relaxed);
            for (auto &[handle, worker] : workers_) {
                worker.context.halt.store(1, std::memory_order_relaxed);
                if (auto *ac = worker.active_context.load(std::memory_order_acquire))
                    ac->halt.store(1, std::memory_order_relaxed);
            }
            for (auto *w : waits_) w->cv.notify_one();
        }
    }
    changed_.notify_all();
    if (failure) notify_guest_fiber_waiters();
    if (extra_cv_) extra_cv_->notify_all();
}

void HorizonThreads::check_interrupt(Ctx &context) {
    if (!context.halt.load(std::memory_order_relaxed)) return;
    std::unique_lock lock(mutex_);
    if (stopping_ && current_handle != BootThreadHandle) throw ExitThread{};
    if (failure_) std::rethrow_exception(failure_);
}

bool HorizonThreads::close(uint32_t handle) {
    std::lock_guard lock(mutex_);
    if (stopping_) return false;
    const auto slot = workers_.find(handle);
    if (slot == workers_.end() || slot->second.closed) return false;
    slot->second.closed = true;
    reap();
    return true;
}

bool HorizonThreads::cancel_sync(uint32_t handle) {
    {
        std::lock_guard lock(mutex_);
        auto *thread = find(handle);
        if (!thread) return false;
        thread->sync_canceled = true;
    }
    changed_.notify_all();
    return true;
}

bool HorizonThreads::has_cancel() {
    std::lock_guard lock(mutex_);
    const auto *thread = find(CurrentThread);
    return thread && thread->sync_canceled;
}

bool HorizonThreads::consume_cancel() {
    std::lock_guard lock(mutex_);
    auto *thread = find(CurrentThread);
    if (!thread || !thread->sync_canceled) return false;
    thread->sync_canceled = false;
    return true;
}

bool HorizonThreads::is_stopping() {
    std::lock_guard lock(mutex_);
    return stopping_ || failure_ != nullptr;
}

int HorizonThreads::thread_state(uint32_t handle) {
    std::lock_guard lock(mutex_);
    const auto *thread = find(handle);
    if (!thread) return -1;
    return (thread != &main_ && thread->exited) ? 1 : 0;
}

uint32_t HorizonThreads::wait_cancelled_only(int64_t timeout_ns) {
    std::unique_lock lock(mutex_);
    if (stopping_ && current_handle != BootThreadHandle) throw ExitThread{};
    if (failure_) std::rethrow_exception(failure_);
    if (timeout_ns == 0) return TimedOut;
    auto *self = find(CurrentThread);
    if (!self) return InvalidHandle;
    if (self->sync_canceled) {
        self->sync_canceled = false;
        return Cancelled;
    }
    const auto ready = [&] { return self->sync_canceled || stopping_ || failure_; };
    if (timeout_ns < 0) changed_.wait(lock, ready);
    else changed_.wait_for(lock, std::chrono::nanoseconds(timeout_ns), ready);
    if (stopping_ && current_handle != BootThreadHandle) throw ExitThread{};
    if (failure_) std::rethrow_exception(failure_);
    if (self->sync_canceled) {
        self->sync_canceled = false;
        return Cancelled;
    }
    return TimedOut;
}

bool HorizonThreads::wait_handle(uint32_t handle, int64_t timeout_ns, uint32_t &result) {
    std::unique_lock lock(mutex_);
    if (stopping_ && current_handle != BootThreadHandle) throw ExitThread{};
    if (failure_) std::rethrow_exception(failure_);
    auto *thread = find(handle);
    if (!thread) return false;
    if (thread != &main_ && thread->exited) {
        result = 0;
        return true;
    }
    if (timeout_ns == 0) {
        result = TimedOut;
        return true;
    }
    auto *self = find(CurrentThread);
    if (self && self->sync_canceled) {
        self->sync_canceled = false;
        result = Cancelled;
        return true;
    }
    const auto done = [&] {
        return (thread != &main_ && thread->exited)
            || (self && self->sync_canceled)
            || stopping_ || failure_;
    };
    if (timeout_ns < 0) changed_.wait(lock, done);
    else changed_.wait_for(lock, std::chrono::nanoseconds(timeout_ns), done);
    if (stopping_ && current_handle != BootThreadHandle) throw ExitThread{};
    if (failure_) std::rethrow_exception(failure_);
    if (thread != &main_ && thread->exited) result = 0;
    else if (self && self->sync_canceled) {
        self->sync_canceled = false;
        result = Cancelled;
    } else {
        result = TimedOut;
    }
    return true;
}

uint32_t HorizonThreads::block(Waiter &waiter, int64_t timeout, std::unique_lock<std::mutex> &lock) {
    if (!timeout) return TimedOut;
    waiter.order = ++wait_order_;
    waits_.push_back(&waiter);
    const auto ready = [&] { return waiter.signaled || stopping_ || failure_; };
    if (timeout < 0) waiter.cv.wait(lock, ready);
    else waiter.cv.wait_for(lock, std::chrono::nanoseconds(timeout), ready);
    std::erase(waits_, &waiter);
    if (stopping_) throw ExitThread{};
    if (failure_) std::rethrow_exception(failure_);
    return waiter.signaled ? 0 : TimedOut;
}

HorizonThreads::Waiter *HorizonThreads::next_waiter(WaitKind kind, uint64_t key, const Waiter *exclude) {
    Waiter *best = nullptr;
    for (auto *waiter : waits_) {
        const auto waits_on = kind == WaitKind::Condition ? waiter->key : waiter->address;
        if (waiter == exclude || waiter->kind != kind || waiter->signaled || waits_on != key) continue;
        if (!best || waiter->thread.priority < best->thread.priority ||
            (waiter->thread.priority == best->thread.priority && waiter->order < best->order))
            best = waiter;
    }
    return best;
}

bool HorizonThreads::writable_word(uint64_t address) const {
    return address % sizeof(uint32_t) == 0 && !arena_.writable(address, sizeof(uint32_t)).empty();
}

void HorizonThreads::release_mutex(uint64_t address) {
    auto *next = next_waiter(WaitKind::Mutex, address);
    if (!next) {
        aref<uint32_t>(address).store(0);
        return;
    }
    const auto more = next_waiter(WaitKind::Mutex, address, next);
    aref<uint32_t>(address).store(next->tag | (more ? WaitersBit : 0));
    next->signaled = true;
    next->cv.notify_one();
}

uint32_t HorizonThreads::arbitrate_lock(const Ctx &context, std::unique_lock<std::mutex> &lock) {
    const auto owner = static_cast<uint32_t>(context.x[0]);
    const auto address = context.x[1];
    if (!writable_word(address)) return InvalidAddress;
    if (aref<uint32_t>(address).load() != (owner | WaitersBit)) return 0;
    Waiter waiter{WaitKind::Mutex, address, *find(CurrentThread), 0, static_cast<uint32_t>(context.x[2])};
    return block(waiter, -1, lock);
}

uint32_t HorizonThreads::arbitrate_unlock(uint64_t address) {
    if (!writable_word(address)) return InvalidAddress;
    release_mutex(address);
    return 0;
}

uint32_t HorizonThreads::wait_condition(const Ctx &context, std::unique_lock<std::mutex> &lock) {
    const auto address = context.x[0], key = context.x[1];
    if (!writable_word(address) || !writable_word(key)) return InvalidAddress;
    // Publish the condition key before releasing the lock, as in nxnative.
    // A thread that took the unlocked mutex must see that a waiter exists.
    aref<uint32_t>(key).store(1);
    release_mutex(address);
    Waiter waiter{WaitKind::Condition, address, *find(CurrentThread), key, static_cast<uint32_t>(context.x[2])};
    return block(waiter, static_cast<int64_t>(context.x[3]), lock);
}

uint32_t HorizonThreads::signal_condition(uint64_t key, int32_t count) {
    if (!writable_word(key)) return InvalidAddress;
    for (int i = 0; count <= 0 || i < count; ++i) {
        auto *waiter = next_waiter(WaitKind::Condition, key);
        if (!waiter) break;
        auto word = aref<uint32_t>(waiter->address);
        auto observed = word.load();
        for (;;) {
            const auto updated = observed ? observed | WaitersBit : waiter->tag;
            if (word.compare_exchange_weak(observed, updated)) break;
        }
        if (!observed) {
            waiter->signaled = true;
            waiter->cv.notify_one();
        } else {
            waiter->kind = WaitKind::Mutex;
            waiter->order = ++wait_order_;
        }
    }
    if (!next_waiter(WaitKind::Condition, key)) aref<uint32_t>(key).store(0);
    return 0;
}

uint32_t HorizonThreads::wait_address(Ctx &context, std::unique_lock<std::mutex> &lock) {
    const auto address = context.x[0];
    const auto type = static_cast<uint32_t>(context.x[1]);
    const auto value = static_cast<uint32_t>(context.x[2]);
    const auto timeout = static_cast<int64_t>(context.x[3]);
    const auto size = type == 3 ? sizeof(uint64_t) : sizeof(uint32_t);
    if (type > 3) return InvalidEnum;
    if (address % size || arena_.readable_prefix(address, size).size() != size) return InvalidAddress;

    if (type == 3) {
        if (aref<uint64_t>(address).load() != context.x[2]) return InvalidState;
    } else {
        auto word = aref<uint32_t>(address);
        auto observed = word.load();
        if (type == 2) {
            if (observed != value) return InvalidState;
        } else {
            if (type == 1 && arena_.writable(address, size).empty()) return InvalidAddress;
            do {
                if (static_cast<int32_t>(observed) >= static_cast<int32_t>(value)) return InvalidState;
            } while (type == 1 && !word.compare_exchange_weak(observed, observed - 1));
        }
    }

    Waiter waiter{WaitKind::Address, address, *find(CurrentThread)};
    return block(waiter, timeout, lock);
}

uint32_t HorizonThreads::signal_address(const Ctx &context) {
    const auto address = context.x[0];
    const auto type = static_cast<uint32_t>(context.x[1]);
    const auto count = static_cast<int32_t>(context.x[3]);
    if (type > 2) return InvalidEnum;
    if (address % sizeof(uint32_t) || arena_.readable_prefix(address, sizeof(uint32_t)).size() != sizeof(uint32_t))
        return InvalidAddress;

    const auto matches = [address](const Waiter *waiter) {
        return waiter->kind == WaitKind::Address && waiter->address == address && !waiter->signaled;
    };
    if (type) {
        if (arena_.writable(address, sizeof(uint32_t)).empty()) return InvalidAddress;
        auto expected = static_cast<uint32_t>(context.x[2]);
        auto updated = expected + 1;
        if (type == 2) {
            // Same waiter-count arithmetic as nxnative's SignalToAddress.
            const auto queued = std::ranges::count_if(waits_, matches);
            if (count <= 0 && queued > 0) updated = expected - 2;
            else if (queued > 0) updated = queued <= count ? expected - 1 : expected;
        }
        if (!aref<uint32_t>(address).compare_exchange_strong(expected, updated)) return InvalidState;
    }

    int signaled = 0;
    while (count <= 0 || signaled < count) {
        auto *best = next_waiter(WaitKind::Address, address);
        if (!best) break;
        best->signaled = true;
        best->cv.notify_one();
        ++signaled;
    }
    return 0;
}

bool HorizonThreads::service(Ctx *context, uint32_t immediate) {
    if (immediate == 0x25) {
        std::lock_guard lock(mutex_);
        const auto *thread = find(static_cast<uint32_t>(context->x[1]));
        context->x[0] = thread ? 0 : InvalidHandle;
        context->x[1] = thread ? thread->id : 0;
        return true;
    }
    const bool thread_call = immediate >= 0x08 && immediate <= 0x10;
    const bool arbitration = immediate >= 0x1a && immediate <= 0x1d;
    if (!thread_call && !arbitration && immediate != 0x34 && immediate != 0x35) return false;
    std::unique_lock lock(mutex_);
    if (stopping_) throw ExitThread{};
    switch (immediate) {
    case 0x08: // CreateThread
        create(*context);
        break;
    case 0x09: // StartThread
        start(*context);
        break;
    case 0x0a: // ExitThread
        if (current_handle == BootThreadHandle) throw std::runtime_error("Main guest thread called ExitThread");
        throw ExitThread{};
    case 0x0b: { // SleepThread
        const auto ns = static_cast<int64_t>(context->x[0]);
        if (ns > 0 && ns <= 50'000'000LL) {
            // Short sleeps don't need to sit on the global condition variable (avoids thundering-herd
            // wakeups when other threads signal unrelated mutexes/condvars during loading).
            lock.unlock();
            std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
        } else if (ns > 0) {
            changed_.wait_for(lock, std::chrono::nanoseconds(ns), [this] { return stopping_ || failure_; });
        } else {
            lock.unlock();
            std::this_thread::yield();
        }
        break;
    }
    case 0x0c: { // GetThreadPriority
        const auto *thread = find(static_cast<uint32_t>(context->x[1]));
        context->x[0] = thread ? 0 : InvalidHandle;
        context->x[1] = thread ? thread->priority : 0;
        break;
    }
    case 0x0d: { // SetThreadPriority
        auto *thread = find(static_cast<uint32_t>(context->x[0]));
        const auto priority = static_cast<uint32_t>(context->x[1]);
        if (!thread) context->x[0] = InvalidHandle;
        else if (priority >= 64) context->x[0] = 0xe001;
        else {
            thread->priority = priority;
            context->x[0] = 0;
        }
        break;
    }
    case 0x0e: { // GetThreadCoreMask
        const auto *thread = find(static_cast<uint32_t>(context->x[2]));
        context->x[0] = thread ? 0 : InvalidHandle;
        context->x[1] = thread ? thread->core : 0;
        context->x[2] = thread ? thread->mask : 0;
        break;
    }
    case 0x0f: { // SetThreadCoreMask
        auto *thread = find(static_cast<uint32_t>(context->x[0]));
        const auto ideal = static_cast<int32_t>(context->x[1]);
        const auto requested = context->x[2];
        if (!thread) context->x[0] = InvalidHandle;
        else if (ideal < -3 || ideal >= 4 || (requested & ~uint64_t(0xF))) context->x[0] = 0xe201;
        else {
            // Match nxnative's Horizon affinity bookkeeping. Keep the ideal
            // core when valid or move it to the first core in the new mask.
            auto core = ideal >= 0 ? static_cast<uint32_t>(ideal) : thread->core;
            auto mask = requested ? requested : thread->mask;
            if (ideal == -2) {
                core = 0;
                mask = 1;
            }
            thread->core = mask & (uint64_t(1) << core) ? core : std::countr_zero(mask);
            thread->mask = mask;
            context->x[0] = 0;
        }
        break;
    }
    case 0x10: // GetCurrentProcessorNumber
        if (current_handle == BootThreadHandle) context->x[0] = main_.core;
        else context->x[0] = workers_.at(current_handle).core;
        break;
    case 0x1a: // ArbitrateLock
        context->x[0] = arbitrate_lock(*context, lock);
        break;
    case 0x1b: // ArbitrateUnlock
        context->x[0] = arbitrate_unlock(context->x[0]);
        break;
    case 0x1c: // WaitProcessWideKeyAtomic
        context->x[0] = wait_condition(*context, lock);
        break;
    case 0x1d: // SignalProcessWideKey
        context->x[0] = signal_condition(context->x[0], static_cast<int32_t>(context->x[1]));
        break;
    case 0x34: // WaitForAddress
        context->x[0] = wait_address(*context, lock);
        break;
    case 0x35: // SignalToAddress
        context->x[0] = signal_address(*context);
        break;
    }
    return true;
}

} // namespace pc_aot
