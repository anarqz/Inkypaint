// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_arena.h"
#include "guest_runtime.h"

#include <atomic>
#include <condition_variable>
#include <exception>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace pc_aot {

inline constexpr uint64_t GuestCoreMask = 7;
inline constexpr uint32_t FirstWorkerHandle = 0xc0000;

class HorizonThreads {
public:
    explicit HorizonThreads(GuestArena &arena, std::condition_variable *extra_cv = nullptr);
    ~HorizonThreads();

    void attach_main(Ctx &context);
    void activate_fiber_context(Ctx &context);
    void stop();
    bool service(Ctx *context, uint32_t immediate);
    bool close(uint32_t handle);
    bool wait_handle(uint32_t handle, int64_t timeout_ns, uint32_t &result);
    bool cancel_sync(uint32_t handle);
    bool has_cancel();
    bool consume_cancel();
    bool is_stopping();
    int thread_state(uint32_t handle); // -1 = not a thread, 0 = running, 1 = exited
    uint32_t wait_cancelled_only(int64_t timeout_ns);
    void check_interrupt(Ctx &context);

private:
    struct Thread {
        uint64_t id = 0;
        uint64_t entry = 0;
        uint32_t tls_slot = 0;
        uint32_t priority = 44, core = 0;
        uint64_t mask = 1;
        bool closed = false;
        bool exited = false;
        bool sync_canceled = false;
        Ctx context{};
        std::atomic<Ctx *> active_context{nullptr};
        std::thread host{};
    };

    Thread *find(uint32_t handle);
    void create(Ctx &context);
    void start(Ctx &context);
    void run(Thread &thread);
    void reap();
    enum class WaitKind { Address, Mutex, Condition };
    struct Waiter {
        WaitKind kind;
        uint64_t address;
        const Thread &thread;
        uint64_t key = 0;
        uint32_t tag = 0;
        uint64_t order = 0;
        bool signaled = false;
        std::condition_variable cv{};
    };

    uint32_t block(Waiter &waiter, int64_t timeout, std::unique_lock<std::mutex> &lock);
    Waiter *next_waiter(WaitKind kind, uint64_t key, const Waiter *exclude = nullptr);
    uint32_t wait_address(Ctx &context, std::unique_lock<std::mutex> &lock);
    uint32_t signal_address(const Ctx &context);
    uint32_t arbitrate_lock(const Ctx &context, std::unique_lock<std::mutex> &lock);
    uint32_t arbitrate_unlock(uint64_t address);
    uint32_t wait_condition(const Ctx &context, std::unique_lock<std::mutex> &lock);
    uint32_t signal_condition(uint64_t key, int32_t count);
    bool writable_word(uint64_t address) const;
    void release_mutex(uint64_t address);
    std::vector<Waiter *> waits_;
    uint64_t wait_order_ = 0;

    GuestArena &arena_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::condition_variable *extra_cv_ = nullptr;
    std::map<uint32_t, Thread> workers_;
    Thread main_;
    Ctx *main_context_ = nullptr;
    uint64_t next_id_ = 0;
    uint32_t next_handle_ = FirstWorkerHandle;
    bool stopping_ = false;
    std::atomic_bool halt_all_{false};
    std::exception_ptr failure_;
};

} // namespace pc_aot
