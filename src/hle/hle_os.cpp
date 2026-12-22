#include "hle/hle_registry.hpp"

#include "runtime/dispatch.hpp"
#include "runtime/image_loader.hpp"
#include "runtime/memory.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>

#ifdef _WIN32
#include <windows.h>
#endif

namespace b2::hle {

namespace {

using namespace b2::rt;

// =============================================================================
// Heap & Memory Block Allocator (nn::os::SetMemoryHeapSize / AllocateMemoryBlock)
// =============================================================================

std::mutex g_os_mtx;
u64 g_heap_size = 0;
u64 g_next_mem_block = kHeapBase;

void hle_os_query_memory_info(CpuContext& ctx) {
    const u64 out_va = ctx.x[0];
    // nn::os::MemoryInfo layout:
    // +0x00: u64 totalAvailableMemorySize
    // +0x08: u64 totalUsedMemorySize
    // +0x10: u64 totalMemorySize
    // +0x18: u64 programSize
    // +0x20: u64 totalThreadStackSize
    // +0x28: u64 totalHeapSize
    // +0x30: u64 totalMemoryBlockSize
    constexpr u64 kAvail = 3ULL * 1024 * 1024 * 1024;  // 3 GiB
    constexpr u64 kUsed  = 128ULL * 1024 * 1024;       // 128 MiB
    mem_write<u64>(out_va + 0x00, kAvail);
    mem_write<u64>(out_va + 0x08, kUsed);
    mem_write<u64>(out_va + 0x10, 4ULL * 1024 * 1024 * 1024);
    mem_write<u64>(out_va + 0x18, 76ULL * 1024 * 1024);
    mem_write<u64>(out_va + 0x20, kMainStackSize);
    mem_write<u64>(out_va + 0x28, g_heap_size);
    mem_write<u64>(out_va + 0x30, g_next_mem_block - kHeapBase);
    hle_log("nn::os", "QueryMemoryInfo -> avail=%llu MiB, used=%llu MiB",
            static_cast<unsigned long long>(kAvail >> 20),
            static_cast<unsigned long long>(kUsed >> 20));
}

void hle_os_set_memory_heap_size(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_os_mtx);
    g_heap_size = ctx.x[0];
    hle_log("nn::os", "SetMemoryHeapSize(0x%llx = %llu MiB) -> OK",
            static_cast<unsigned long long>(g_heap_size),
            static_cast<unsigned long long>(g_heap_size >> 20));
    ctx.x[0] = 0;  // ResultSuccess
}

void hle_os_allocate_memory_block(CpuContext& ctx) {
    const u64 out_ptr_va = ctx.x[0];
    const u64 size = ctx.x[1];
    std::lock_guard<std::mutex> lk(g_os_mtx);
    const u64 aligned = (g_next_mem_block + 0x1FFFFFULL) & ~0x1FFFFFULL;
    if (!mem_commit_range(aligned, size)) {
        hle_log("nn::os", "AllocateMemoryBlock(0x%llx) FAILED to commit!", static_cast<unsigned long long>(size));
        ctx.x[0] = 0xCC01u;  // OutOfMemory
        return;
    }
    g_next_mem_block = aligned + ((size + 0x1FFFFFULL) & ~0x1FFFFFULL);
    mem_write<u64>(out_ptr_va, aligned);
    hle_log("nn::os", "AllocateMemoryBlock(0x%llx = %llu MiB) -> 0x%llx",
            static_cast<unsigned long long>(size),
            static_cast<unsigned long long>(size >> 20),
            static_cast<unsigned long long>(aligned));
    ctx.x[0] = 0;
}

void hle_os_is_va_enabled(CpuContext& ctx) { ctx.x[0] = 0; }  // Bayonetta 2 uses Heap/MemoryBlock, not VA memory
void hle_os_set_tls_alloc(CpuContext& ctx) {
    hle_log("nn::os", "SetMemoryAllocatorForThreadLocal(alloc=0x%llx, free=0x%llx)",
            static_cast<unsigned long long>(ctx.x[0]), static_cast<unsigned long long>(ctx.x[1]));
}

// =============================================================================
// System Tick (19.2 MHz via Windows QPC)
// =============================================================================

u64 current_system_tick_19_2mhz() {
#ifdef _WIN32
    static LARGE_INTEGER freq = [] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return f; }();
    static LARGE_INTEGER t0   = [] { LARGE_INTEGER t{}; QueryPerformanceCounter(&t); return t; }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const u64 delta = static_cast<u64>(now.QuadPart - t0.QuadPart);
    const u64 f = static_cast<u64>(freq.QuadPart);
    return (delta / f) * 19200000ULL + ((delta % f) * 19200000ULL) / f;
#else
    return 0;
#endif
}

void hle_os_get_tick_freq(CpuContext& ctx) { ctx.x[0] = 19200000ULL; }
void hle_os_get_tick(CpuContext& ctx) { ctx.x[0] = current_system_tick_19_2mhz(); }
void hle_os_tick_to_ns(CpuContext& ctx) {
    const u64 ticks = ctx.x[0];
    ctx.x[0] = (ticks / 19200000ULL) * 1000000000ULL + ((ticks % 19200000ULL) * 1000000000ULL) / 19200000ULL;
}

// =============================================================================
// Synchronization Primitives (Mutex, Event, LightEvent, SystemEvent, CondVar, Sem, MsgQueue)
// =============================================================================

struct HostThread {
    u64 guest_thread_va = 0;
    u64 entry_fn = 0;
    u64 arg = 0;
    u64 stack_base = 0;
    u64 stack_size = 0;
    i32 priority = 16;
    i32 core = 0;
    std::string name;
    u64 name_guest_va = 0;
    std::thread th;
    bool started = false;
    std::atomic<const char*> wait_kind{nullptr};
    std::atomic<u64> wait_obj{0};
    std::atomic<u64> wait_lr{0};
};

constexpr u64 kMainThreadObjVa = 0x07070000ULL;
thread_local u64 t_current_thread_va = kMainThreadObjVa;
thread_local u64 t_current_stack_base = kMainStackBase;
thread_local u64 t_current_stack_size = kMainStackSize;
thread_local HostThread* t_current_host_thread = nullptr;

struct WaitScope {
    WaitScope(const char* kind, u64 obj, u64 lr) {
        if (t_current_host_thread) {
            t_current_host_thread->wait_obj.store(obj, std::memory_order_relaxed);
            t_current_host_thread->wait_lr.store(lr, std::memory_order_relaxed);
            t_current_host_thread->wait_kind.store(kind, std::memory_order_release);
        }
    }
    ~WaitScope() {
        if (t_current_host_thread) {
            t_current_host_thread->wait_kind.store(nullptr, std::memory_order_release);
        }
    }
};

struct HostMutex {
    std::recursive_mutex mtx;
    std::mutex non_rec_mtx;  // used with std::condition_variable
    bool recursive = false;
};

struct HostEvent {
    std::mutex mtx;
    std::condition_variable cv;
    bool signaled = false;
    bool auto_clear = false;
};

struct HostCondVar {
    std::condition_variable_any cv;
};

struct HostSem {
    std::mutex mtx;
    std::condition_variable cv;
    i32 count = 0;
    i32 max_count = 1;
};

struct HostMsgQueue {
    std::mutex mtx;
    std::condition_variable cv_not_empty;
    std::condition_variable cv_not_full;
    std::deque<u64> q;
    std::size_t capacity = 16;
};

std::mutex g_sync_map_mtx;
std::unordered_map<u64, std::shared_ptr<HostMutex>> g_mutexes;
std::unordered_map<u64, std::shared_ptr<HostEvent>> g_events;
std::unordered_map<u64, std::shared_ptr<HostCondVar>> g_condvars;
std::unordered_map<u64, std::shared_ptr<HostSem>> g_sems;
std::unordered_map<u64, std::shared_ptr<HostMsgQueue>> g_mqueues;

std::shared_ptr<HostMutex> get_or_create_mutex(u64 va, bool recursive = true) {
    std::lock_guard<std::mutex> lk(g_sync_map_mtx);
    auto& ptr = g_mutexes[va];
    if (!ptr) { ptr = std::make_shared<HostMutex>(); ptr->recursive = recursive; }
    return ptr;
}
std::shared_ptr<HostEvent> get_or_create_event(u64 va, bool init_sig = false, bool auto_clear = false) {
    std::lock_guard<std::mutex> lk(g_sync_map_mtx);
    auto& ptr = g_events[va];
    if (!ptr) { ptr = std::make_shared<HostEvent>(); ptr->signaled = init_sig; ptr->auto_clear = auto_clear; }
    return ptr;
}
std::shared_ptr<HostCondVar> get_or_create_cv(u64 va) {
    std::lock_guard<std::mutex> lk(g_sync_map_mtx);
    auto& ptr = g_condvars[va];
    if (!ptr) ptr = std::make_shared<HostCondVar>();
    return ptr;
}
std::shared_ptr<HostSem> get_or_create_sem(u64 va) {
    std::lock_guard<std::mutex> lk(g_sync_map_mtx);
    auto& ptr = g_sems[va];
    if (!ptr) ptr = std::make_shared<HostSem>();
    return ptr;
}
std::shared_ptr<HostMsgQueue> get_or_create_mq(u64 va) {
    std::lock_guard<std::mutex> lk(g_sync_map_mtx);
    auto& ptr = g_mqueues[va];
    if (!ptr) ptr = std::make_shared<HostMsgQueue>();
    return ptr;
}

void hle_os_init_mutex(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_sync_map_mtx);
    auto m = std::make_shared<HostMutex>();
    m->recursive = (ctx.x[1] & 1u) != 0;
    g_mutexes[ctx.x[0]] = std::move(m);
    if (ctx.x[0]) {
        mem_write<u8>(ctx.x[0] + 0x00, 1u);
        mem_write<u8>(ctx.x[0] + 0x01, (ctx.x[1] & 1u) ? 1u : 0u);
    }
}
void hle_os_fini_mutex(CpuContext& ctx) {
    if (ctx.x[0]) mem_write<u8>(ctx.x[0] + 0x00, 0u);
    std::lock_guard<std::mutex> lk(g_sync_map_mtx);
    g_mutexes.erase(ctx.x[0]);
}
void hle_os_lock_mutex(CpuContext& ctx) { get_or_create_mutex(ctx.x[0])->mtx.lock(); }
void hle_os_unlock_mutex(CpuContext& ctx) { get_or_create_mutex(ctx.x[0])->mtx.unlock(); }
void hle_os_trylock_mutex(CpuContext& ctx) { ctx.x[0] = get_or_create_mutex(ctx.x[0])->mtx.try_lock() ? 1 : 0; }

void hle_os_init_event(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_sync_map_mtx);
    auto ev = std::make_shared<HostEvent>();
    ev->signaled = (ctx.x[1] & 1u) != 0;
    ev->auto_clear = (static_cast<u32>(ctx.x[2]) == 1u);
    g_events[ctx.x[0]] = std::move(ev);
}
void hle_os_fini_event(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_sync_map_mtx);
    g_events.erase(ctx.x[0]);
}
void hle_os_signal_event(CpuContext& ctx) {
    auto ev = get_or_create_event(ctx.x[0]);
    {
        std::lock_guard<std::mutex> lk(ev->mtx);
        ev->signaled = true;
    }
    if (ev->auto_clear) ev->cv.notify_one();
    else ev->cv.notify_all();
}
void hle_os_clear_event(CpuContext& ctx) {
    auto ev = get_or_create_event(ctx.x[0]);
    std::lock_guard<std::mutex> lk(ev->mtx);
    ev->signaled = false;
}
void hle_os_wait_event(CpuContext& ctx) {
    WaitScope ws("WaitEvent", ctx.x[0], ctx.lr());
    auto ev = get_or_create_event(ctx.x[0]);
    std::unique_lock<std::mutex> lk(ev->mtx);
    ev->cv.wait(lk, [&] { return ev->signaled; });
    if (ev->auto_clear) ev->signaled = false;
}
void hle_os_trywait_event(CpuContext& ctx) {
    auto ev = get_or_create_event(ctx.x[0]);
    std::lock_guard<std::mutex> lk(ev->mtx);
    if (ev->signaled) {
        if (ev->auto_clear) ev->signaled = false;
        ctx.x[0] = 1;
    } else {
        ctx.x[0] = 0;
    }
}
void hle_os_timedwait_event(CpuContext& ctx) {
    auto ev = get_or_create_event(ctx.x[0]);
    const i64 ns = static_cast<i64>(ctx.x[1]);
    std::unique_lock<std::mutex> lk(ev->mtx);
    const bool ok = ev->cv.wait_for(lk, std::chrono::nanoseconds(ns > 0 ? ns : 0), [&] { return ev->signaled; });
    if (ok && ev->auto_clear) ev->signaled = false;
    ctx.x[0] = ok ? 1 : 0;
}

void hle_os_init_cv(CpuContext& ctx) { (void)get_or_create_cv(ctx.x[0]); }
void hle_os_fini_cv(CpuContext& ctx) { std::lock_guard<std::mutex> lk(g_sync_map_mtx); g_condvars.erase(ctx.x[0]); }
void hle_os_signal_cv(CpuContext& ctx) { get_or_create_cv(ctx.x[0])->cv.notify_one(); }
void hle_os_broadcast_cv(CpuContext& ctx) { get_or_create_cv(ctx.x[0])->cv.notify_all(); }
void hle_os_wait_cv(CpuContext& ctx) {
    WaitScope ws("WaitCV", ctx.x[0], ctx.lr());
    auto cv = get_or_create_cv(ctx.x[0]);
    auto m = get_or_create_mutex(ctx.x[1]);
    cv->cv.wait(m->mtx);
}
void hle_os_timedwait_cv(CpuContext& ctx) {
    WaitScope ws("TimedWaitCV", ctx.x[0], ctx.lr());
    auto cv = get_or_create_cv(ctx.x[0]);
    auto m = get_or_create_mutex(ctx.x[1]);
    const i64 ns = static_cast<i64>(ctx.x[2]);
    const auto st = cv->cv.wait_for(m->mtx, std::chrono::nanoseconds(ns > 0 ? ns : 0));
    // nn::os::ConditionVariableStatus: 0=TimedOut, 1=NoTimeout
    ctx.x[0] = (st == std::cv_status::timeout) ? 0 : 1;
}

void hle_os_init_sem(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_sync_map_mtx);
    auto s = std::make_shared<HostSem>();
    s->count = static_cast<i32>(ctx.x[1]);
    s->max_count = static_cast<i32>(ctx.x[2]);
    g_sems[ctx.x[0]] = std::move(s);
}
void hle_os_fini_sem(CpuContext& ctx) { std::lock_guard<std::mutex> lk(g_sync_map_mtx); g_sems.erase(ctx.x[0]); }
void hle_os_acquire_sem(CpuContext& ctx) {
    WaitScope ws("AcquireSem", ctx.x[0], ctx.lr());
    auto s = get_or_create_sem(ctx.x[0]);
    std::unique_lock<std::mutex> lk(s->mtx);
    s->cv.wait(lk, [&] { return s->count > 0; });
    --s->count;
}
void hle_os_release_sem(CpuContext& ctx) {
    auto s = get_or_create_sem(ctx.x[0]);
    const i32 n = (ctx.x[1] == 0) ? 1 : static_cast<i32>(ctx.x[1]);
    {
        std::lock_guard<std::mutex> lk(s->mtx);
        s->count = std::min(s->max_count, s->count + n);
    }
    s->cv.notify_all();
}

void hle_os_init_mq(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_sync_map_mtx);
    auto mq = std::make_shared<HostMsgQueue>();
    mq->capacity = std::max<std::size_t>(1, static_cast<std::size_t>(ctx.x[2]));
    g_mqueues[ctx.x[0]] = std::move(mq);
}
void hle_os_fini_mq(CpuContext& ctx) { std::lock_guard<std::mutex> lk(g_sync_map_mtx); g_mqueues.erase(ctx.x[0]); }
void hle_os_send_mq(CpuContext& ctx) {
    auto mq = get_or_create_mq(ctx.x[0]);
    std::unique_lock<std::mutex> lk(mq->mtx);
    mq->cv_not_full.wait(lk, [&] { return mq->q.size() < mq->capacity; });
    mq->q.push_back(ctx.x[1]);
    mq->cv_not_empty.notify_one();
}
void hle_os_trysend_mq(CpuContext& ctx) {
    auto mq = get_or_create_mq(ctx.x[0]);
    std::lock_guard<std::mutex> lk(mq->mtx);
    if (mq->q.size() >= mq->capacity) { ctx.x[0] = 0; return; }
    mq->q.push_back(ctx.x[1]);
    mq->cv_not_empty.notify_one();
    ctx.x[0] = 1;
}
void hle_os_jam_mq(CpuContext& ctx) {
    auto mq = get_or_create_mq(ctx.x[0]);
    std::unique_lock<std::mutex> lk(mq->mtx);
    mq->cv_not_full.wait(lk, [&] { return mq->q.size() < mq->capacity; });
    mq->q.push_front(ctx.x[1]);
    mq->cv_not_empty.notify_one();
}
void hle_os_tryjam_mq(CpuContext& ctx) {
    auto mq = get_or_create_mq(ctx.x[0]);
    std::lock_guard<std::mutex> lk(mq->mtx);
    if (mq->q.size() >= mq->capacity) { ctx.x[0] = 0; return; }
    mq->q.push_front(ctx.x[1]);
    mq->cv_not_empty.notify_one();
    ctx.x[0] = 1;
}
void hle_os_recv_mq(CpuContext& ctx) {
    WaitScope ws("RecvMQ", ctx.x[1], ctx.lr());
    const u64 out_va = ctx.x[0];
    auto mq = get_or_create_mq(ctx.x[1]);
    std::unique_lock<std::mutex> lk(mq->mtx);
    mq->cv_not_empty.wait(lk, [&] { return !mq->q.empty(); });
    const u64 v = mq->q.front();
    mq->q.pop_front();
    mq->cv_not_full.notify_one();
    mem_write<u64>(out_va, v);
}
void hle_os_tryrecv_mq(CpuContext& ctx) {
    const u64 out_va = ctx.x[0];
    auto mq = get_or_create_mq(ctx.x[1]);
    std::lock_guard<std::mutex> lk(mq->mtx);
    if (mq->q.empty()) { ctx.x[0] = 0; return; }
    const u64 v = mq->q.front();
    mq->q.pop_front();
    mq->cv_not_full.notify_one();
    mem_write<u64>(out_va, v);
    ctx.x[0] = 1;
}
void hle_os_peek_mq(CpuContext& ctx) {
    const u64 out_va = ctx.x[0];
    auto mq = get_or_create_mq(ctx.x[1]);
    std::unique_lock<std::mutex> lk(mq->mtx);
    mq->cv_not_empty.wait(lk, [&] { return !mq->q.empty(); });
    mem_write<u64>(out_va, mq->q.front());
}
void hle_os_trypeek_mq(CpuContext& ctx) {
    const u64 out_va = ctx.x[0];
    auto mq = get_or_create_mq(ctx.x[1]);
    std::lock_guard<std::mutex> lk(mq->mtx);
    if (mq->q.empty()) { ctx.x[0] = 0; return; }
    mem_write<u64>(out_va, mq->q.front());
    ctx.x[0] = 1;
}

// =============================================================================
// TLS Slots
// =============================================================================

std::atomic<u32> g_next_tls_slot{1};
thread_local std::array<u64, 256> t_tls_values{};

void hle_os_alloc_tls_slot(CpuContext& ctx) {
    const u32 slot = g_next_tls_slot.fetch_add(1);
    mem_write<u32>(ctx.x[0], slot);
    ctx.x[0] = 0;  // ResultSuccess
}
void hle_os_free_tls_slot(CpuContext&) {}
void hle_os_get_tls_val(CpuContext& ctx) {
    const u32 slot = static_cast<u32>(ctx.x[0]);
    ctx.x[0] = (slot < t_tls_values.size()) ? t_tls_values[slot] : 0ULL;
}
void hle_os_set_tls_val(CpuContext& ctx) {
    const u32 slot = static_cast<u32>(ctx.x[0]);
    if (slot < t_tls_values.size()) t_tls_values[slot] = ctx.x[1];
}

// =============================================================================
// Threads (nn::os::ThreadType backed by real std::thread)
// =============================================================================

std::mutex g_thread_map_mtx;
std::unordered_map<u64, std::shared_ptr<HostThread>> g_threads;

std::shared_ptr<HostThread> get_or_create_thread(u64 va) {
    std::lock_guard<std::mutex> lk(g_thread_map_mtx);
    auto& p = g_threads[va];
    if (!p) {
        p = std::make_shared<HostThread>();
        p->guest_thread_va = va;
        p->name = (va == kMainThreadObjVa) ? "MainThread" : "WorkerThread";
    }
    return p;
}

void hle_os_get_current_thread(CpuContext& ctx) { ctx.x[0] = t_current_thread_va; }
void hle_os_set_thread_core_mask(CpuContext&) {}
void hle_os_get_avail_core_mask(CpuContext& ctx) { ctx.x[0] = 0x7ULL; }
void hle_os_get_current_core(CpuContext& ctx) { ctx.x[0] = 0; }
void hle_os_get_thread_prio(CpuContext& ctx) { ctx.x[0] = static_cast<u64>(get_or_create_thread(ctx.x[0])->priority); }
void hle_os_change_thread_prio(CpuContext& ctx) {
    auto t = get_or_create_thread(ctx.x[0]);
    const i32 old = t->priority;
    t->priority = static_cast<i32>(ctx.x[1]);
    ctx.x[0] = static_cast<u64>(old);
}
void hle_os_set_thread_name(CpuContext& ctx) {
    auto t = get_or_create_thread(ctx.x[0]);
    t->name = read_guest_cstr(ctx.x[1]);
    t->name_guest_va = ctx.x[1];
    hle_log("nn::os", "SetThreadName(0x%llx, \"%s\")", static_cast<unsigned long long>(ctx.x[0]), t->name.c_str());
}
void hle_os_get_thread_name_ptr(CpuContext& ctx) {
    ctx.x[0] = get_or_create_thread(ctx.x[0])->name_guest_va;
}
void hle_os_get_stack_info(CpuContext& ctx) {
    if (ctx.x[0]) mem_write<u64>(ctx.x[0], t_current_stack_base);
    if (ctx.x[1]) mem_write<u64>(ctx.x[1], t_current_stack_size);
}
void hle_os_sleep_thread(CpuContext& ctx) {
    WaitScope ws("Sleep", ctx.x[0], ctx.lr());
    const i64 ns = static_cast<i64>(ctx.x[0]);
    if (ns <= 0) {
        std::this_thread::yield();
        return;
    }
    // Bayonetta 2's Main/MainJob1/MainJob2 threads call SleepThread with tiny sub-microsecond/microsecond
    // values (e.g. 1ns..100us) as a Horizon OS job-scheduler yield; Windows sleep_for() rounds ANY >0 sleep
    // up to 1.0-1.9ms, stalling 3D frames by 15-140ms! Use SwitchToThread/spin for sub-2ms durations.
    if (ns <= 5000) {
        std::this_thread::yield();
        return;
    }
    const auto target = std::chrono::steady_clock::now() + std::chrono::nanoseconds(ns);
    if (ns >= 2000000) {
        std::this_thread::sleep_for(std::chrono::nanoseconds(ns - 1500000));
    }
    while (std::chrono::steady_clock::now() < target) {
        std::this_thread::yield();
    }
}
void hle_os_yield_thread(CpuContext&) { std::this_thread::yield(); }

void hle_os_create_thread(CpuContext& ctx) {
    const u64 th_va = ctx.x[0];
    const u64 func = ctx.x[1];
    const u64 arg = ctx.x[2];
    const u64 stack = ctx.x[3];
    const u64 stack_sz = ctx.x[4];
    const i32 prio = static_cast<i32>(ctx.x[5]);
    auto t = get_or_create_thread(th_va);
    t->entry_fn = func;
    t->arg = arg;
    t->stack_base = stack;
    t->stack_size = stack_sz;
    t->priority = prio;
    t->started = false;
    // nn::os::ThreadType::state is at offset +0x40 (1=Initialized, 3=Started, 4=Terminated, 5=Destroyed)
    if (th_va) mem_write<u8>(th_va + 0x40, 1u);
    hle_log("nn::os", "CreateThread(obj=0x%llx, fn=0x%llx [rel=0x%llx], arg=0x%llx, stack=0x%llx, sz=0x%llx, prio=%d)",
            static_cast<unsigned long long>(th_va),
            static_cast<unsigned long long>(func),
            static_cast<unsigned long long>(func - g_image_base),
            static_cast<unsigned long long>(arg),
            static_cast<unsigned long long>(stack),
            static_cast<unsigned long long>(stack_sz),
            prio);
    ctx.x[0] = 0;  // ResultSuccess
}

void hle_os_start_thread(CpuContext& ctx) {
    auto t = get_or_create_thread(ctx.x[0]);
    if (t->started) return;
    t->started = true;
    if (t->guest_thread_va) mem_write<u8>(t->guest_thread_va + 0x40, 3u);  // State_Started
    hle_log("nn::os", "StartThread(obj=0x%llx, \"%s\")",
            static_cast<unsigned long long>(t->guest_thread_va), t->name.c_str());
    t->th = std::thread([t]() {
        t_current_thread_va = t->guest_thread_va;
        t_current_stack_base = t->stack_base;
        t_current_stack_size = t->stack_size;
        t_current_host_thread = t.get();
        CpuContext tctx{};
        tctx.x[0] = t->arg;
        tctx.sp() = ((t->stack_base + t->stack_size) - 0x100) & ~0xFULL;
        dispatch_indirect(tctx, t->entry_fn);
        if (t->guest_thread_va) mem_write<u8>(t->guest_thread_va + 0x40, 4u);  // State_Terminated
        hle_log("nn::os", "Thread exited: \"%s\" (0x%llx)", t->name.c_str(), static_cast<unsigned long long>(t->guest_thread_va));
    });
}

void hle_os_wait_thread(CpuContext& ctx) {
    auto t = get_or_create_thread(ctx.x[0]);
    hle_log("nn::os", "WaitThread(obj=0x%llx, \"%s\")", static_cast<unsigned long long>(t->guest_thread_va), t->name.c_str());
    if (t->th.joinable()) t->th.join();
}
void hle_os_destroy_thread(CpuContext& ctx) {
    std::shared_ptr<HostThread> t;
    {
        std::lock_guard<std::mutex> lk(g_thread_map_mtx);
        auto it = g_threads.find(ctx.x[0]);
        if (it != g_threads.end()) { t = it->second; g_threads.erase(it); }
    }
    if (t) {
        hle_log("nn::os", "DestroyThread(obj=0x%llx, \"%s\")", static_cast<unsigned long long>(t->guest_thread_va), t->name.c_str());
        if (t->th.joinable()) t->th.join();
    }
    if (ctx.x[0]) mem_write<u8>(ctx.x[0] + 0x40, 5u);  // State_DestroyedAfterStarted
}

// =============================================================================
// Fibers (nn::os::FiberType -> Native Win32 Fibers!)
// =============================================================================

struct HostFiber {
    u64 guest_va = 0;
    u64 entry_fn = 0;
    u64 arg = 0;
    u64 stack_base = 0;
    u64 stack_size = 0;
    void* win_fiber = nullptr;
};

std::mutex g_fiber_mtx;
std::unordered_map<u64, std::shared_ptr<HostFiber>> g_fibers;
thread_local u64 t_current_fiber_va = 0;
thread_local void* t_thread_root_fiber = nullptr;

void ensure_thread_is_fiber() {
#ifdef _WIN32
    if (!t_thread_root_fiber) {
        if (IsThreadAFiber()) t_thread_root_fiber = GetCurrentFiber();
        else t_thread_root_fiber = ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
    }
#endif
}

#ifdef _WIN32
void WINAPI win_fiber_trampoline(void* param) {
    auto* f = static_cast<HostFiber*>(param);
    t_current_fiber_va = f->guest_va;
    CpuContext fctx{};
    fctx.x[0] = f->arg;
    fctx.sp() = ((f->stack_base + f->stack_size) - 0x100) & ~0xFULL;
    dispatch_indirect(fctx, f->entry_fn);
    const u64 ret_fiber = fctx.x[0];
    void* target_win = t_thread_root_fiber;
    if (ret_fiber != 0) {
        std::lock_guard<std::mutex> lk(g_fiber_mtx);
        auto it = g_fibers.find(ret_fiber);
        if (it != g_fibers.end() && it->second->win_fiber) target_win = it->second->win_fiber;
    }
    t_current_fiber_va = ret_fiber;
    SwitchToFiber(target_win);
}
#endif

void hle_os_init_fiber(CpuContext& ctx) {
    auto f = std::make_shared<HostFiber>();
    f->guest_va = ctx.x[0];
    f->entry_fn = ctx.x[1];
    f->arg = ctx.x[2];
    f->stack_base = ctx.x[3];
    f->stack_size = ctx.x[4];
#ifdef _WIN32
    f->win_fiber = CreateFiberEx(0, 0, FIBER_FLAG_FLOAT_SWITCH, &win_fiber_trampoline, f.get());
#endif
    {
        std::lock_guard<std::mutex> lk(g_fiber_mtx);
        g_fibers[f->guest_va] = f;
    }
    hle_log("nn::os", "InitializeFiber(0x%llx, fn=0x%llx)", static_cast<unsigned long long>(f->guest_va), static_cast<unsigned long long>(f->entry_fn));
}

void hle_os_fini_fiber(CpuContext& ctx) {
    std::shared_ptr<HostFiber> f;
    {
        std::lock_guard<std::mutex> lk(g_fiber_mtx);
        auto it = g_fibers.find(ctx.x[0]);
        if (it != g_fibers.end()) { f = it->second; g_fibers.erase(it); }
    }
#ifdef _WIN32
    if (f && f->win_fiber) DeleteFiber(f->win_fiber);
#endif
}

void hle_os_switch_fiber(CpuContext& ctx) {
    ensure_thread_is_fiber();
    const u64 target_va = ctx.x[0];
    void* target_win = t_thread_root_fiber;
    if (target_va != 0) {
        std::lock_guard<std::mutex> lk(g_fiber_mtx);
        auto it = g_fibers.find(target_va);
        if (it != g_fibers.end() && it->second->win_fiber) target_win = it->second->win_fiber;
    }
    const u64 prev = t_current_fiber_va;
    t_current_fiber_va = target_va;
#ifdef _WIN32
    SwitchToFiber(target_win);
#endif
    t_current_fiber_va = prev;
}

void hle_os_get_current_fiber(CpuContext& ctx) { ctx.x[0] = t_current_fiber_va; }

void hle_os_gen_random_bytes(CpuContext& ctx) {
    static std::random_device rd;
    u8* dst = g_mem_base + ctx.x[0];
    const std::size_t n = static_cast<std::size_t>(ctx.x[1]);
    for (std::size_t i = 0; i < n; ++i) dst[i] = static_cast<u8>(rd() & 0xFFu);
}

}  // namespace

void register_all_os() {
    register_import("_ZN2nn2os15QueryMemoryInfoEPNS0_10MemoryInfoE", &hle_os_query_memory_info);
    register_import("_ZN2nn2os17SetMemoryHeapSizeEm", &hle_os_set_memory_heap_size);
    register_import("_ZN2nn2os19AllocateMemoryBlockEPmm", &hle_os_allocate_memory_block);
    register_import("_ZN2nn2os29IsVirtualAddressMemoryEnabledEv", &hle_os_is_va_enabled);
    register_import("_ZN2nn2os32SetMemoryAllocatorForThreadLocalEPFPvmmEPFvS1_mE", &hle_os_set_tls_alloc);

    register_import("_ZN2nn2os13GetSystemTickEv", &hle_os_get_tick);
    register_import("nnosGetSystemTick", &hle_os_get_tick);
    register_import("_ZN2nn2os22GetSystemTickFrequencyEv", &hle_os_get_tick_freq);
    register_import("nnosGetSystemTickFrequency", &hle_os_get_tick_freq);
    register_import("_ZN2nn2os17ConvertToTimeSpanENS0_4TickE", &hle_os_tick_to_ns);
    register_import("nnosConvertTickToNanoSeconds", &hle_os_tick_to_ns);

    register_import("_ZN2nn2os15InitializeMutexEPNS0_9MutexTypeEbi", &hle_os_init_mutex);
    register_import("nnosInitializeMutex", &hle_os_init_mutex);
    register_import("_ZN2nn2os13FinalizeMutexEPNS0_9MutexTypeE", &hle_os_fini_mutex);
    register_import("nnosFinalizeMutex", &hle_os_fini_mutex);
    register_import("_ZN2nn2os9LockMutexEPNS0_9MutexTypeE", &hle_os_lock_mutex);
    register_import("nnosLockMutex", &hle_os_lock_mutex);
    register_import("_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE", &hle_os_unlock_mutex);
    register_import("nnosUnlockMutex", &hle_os_unlock_mutex);
    register_import("_ZN2nn2os12TryLockMutexEPNS0_9MutexTypeE", &hle_os_trylock_mutex);

    register_import("_ZN2nn2os15InitializeEventEPNS0_9EventTypeEbNS0_14EventClearModeE", &hle_os_init_event);
    register_import("nnosInitializeEvent", &hle_os_init_event);
    register_import("_ZN2nn2os13FinalizeEventEPNS0_9EventTypeE", &hle_os_fini_event);
    register_import("nnosFinalizeEvent", &hle_os_fini_event);
    register_import("_ZN2nn2os11SignalEventEPNS0_9EventTypeE", &hle_os_signal_event);
    register_import("nnosSignalEvent", &hle_os_signal_event);
    register_import("_ZN2nn2os10ClearEventEPNS0_9EventTypeE", &hle_os_clear_event);
    register_import("_ZN2nn2os9WaitEventEPNS0_9EventTypeE", &hle_os_wait_event);
    register_import("nnosWaitEvent", &hle_os_wait_event);
    register_import("_ZN2nn2os14TimedWaitEventEPNS0_9EventTypeENS_8TimeSpanE", &hle_os_timedwait_event);

    register_import("_ZN2nn2os20InitializeLightEventEPNS0_14LightEventTypeEbNS0_14EventClearModeE", &hle_os_init_event);
    register_import("_ZN2nn2os16SignalLightEventEPNS0_14LightEventTypeE", &hle_os_signal_event);
    register_import("_ZN2nn2os15ClearLightEventEPNS0_14LightEventTypeE", &hle_os_clear_event);
    register_import("_ZN2nn2os14WaitLightEventEPNS0_14LightEventTypeE", &hle_os_wait_event);

    register_import("_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE", &hle_os_fini_event);
    register_import("_ZN2nn2os15WaitSystemEventEPNS0_15SystemEventTypeE", &hle_os_wait_event);
    register_import("_ZN2nn2os18TryWaitSystemEventEPNS0_15SystemEventTypeE", &hle_os_trywait_event);
    register_import("_ZN2nn2os20TimedWaitSystemEventEPNS0_15SystemEventTypeENS_8TimeSpanE", &hle_os_timedwait_event);

    register_import("_ZN2nn2os27InitializeConditionVariableEPNS0_21ConditionVariableTypeE", &hle_os_init_cv);
    register_import("_ZN2nn2os25FinalizeConditionVariableEPNS0_21ConditionVariableTypeE", &hle_os_fini_cv);
    register_import("_ZN2nn2os23SignalConditionVariableEPNS0_21ConditionVariableTypeE", &hle_os_signal_cv);
    register_import("_ZN2nn2os26BroadcastConditionVariableEPNS0_21ConditionVariableTypeE", &hle_os_broadcast_cv);
    register_import("_ZN2nn2os21WaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeE", &hle_os_wait_cv);
    register_import("_ZN2nn2os26TimedWaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeENS_8TimeSpanE", &hle_os_timedwait_cv);

    register_import("_ZN2nn2os19InitializeSemaphoreEPNS0_13SemaphoreTypeEii", &hle_os_init_sem);
    register_import("_ZN2nn2os17FinalizeSemaphoreEPNS0_13SemaphoreTypeE", &hle_os_fini_sem);
    register_import("_ZN2nn2os16AcquireSemaphoreEPNS0_13SemaphoreTypeE", &hle_os_acquire_sem);
    register_import("_ZN2nn2os16ReleaseSemaphoreEPNS0_13SemaphoreTypeEi", &hle_os_release_sem);

    register_import("_ZN2nn2os22InitializeMessageQueueEPNS0_16MessageQueueTypeEPmm", &hle_os_init_mq);
    register_import("_ZN2nn2os20FinalizeMessageQueueEPNS0_16MessageQueueTypeE", &hle_os_fini_mq);
    register_import("_ZN2nn2os16SendMessageQueueEPNS0_16MessageQueueTypeEm", &hle_os_send_mq);
    register_import("_ZN2nn2os19TrySendMessageQueueEPNS0_16MessageQueueTypeEm", &hle_os_trysend_mq);
    register_import("_ZN2nn2os15JamMessageQueueEPNS0_16MessageQueueTypeEm", &hle_os_jam_mq);
    register_import("_ZN2nn2os18TryJamMessageQueueEPNS0_16MessageQueueTypeEm", &hle_os_tryjam_mq);
    register_import("_ZN2nn2os19ReceiveMessageQueueEPmPNS0_16MessageQueueTypeE", &hle_os_recv_mq);
    register_import("_ZN2nn2os22TryReceiveMessageQueueEPmPNS0_16MessageQueueTypeE", &hle_os_tryrecv_mq);
    register_import("_ZN2nn2os16PeekMessageQueueEPmPKNS0_16MessageQueueTypeE", &hle_os_peek_mq);
    register_import("_ZN2nn2os19TryPeekMessageQueueEPmPKNS0_16MessageQueueTypeE", &hle_os_trypeek_mq);

    register_import("_ZN2nn2os15AllocateTlsSlotEPNS0_7TlsSlotEPFvmE", &hle_os_alloc_tls_slot);
    register_import("_ZN2nn2os18SdkAllocateTlsSlotEPNS0_7TlsSlotEPFvmE", &hle_os_alloc_tls_slot);
    register_import("_ZN2nn2os11FreeTlsSlotENS0_7TlsSlotE", &hle_os_free_tls_slot);
    register_import("_ZN2nn2os11GetTlsValueENS0_7TlsSlotE", &hle_os_get_tls_val);
    register_import("_ZN2nn2os11SetTlsValueENS0_7TlsSlotEm", &hle_os_set_tls_val);

    register_import("_ZN2nn2os16GetCurrentThreadEv", &hle_os_get_current_thread);
    register_import("nnosGetCurrentThread", &hle_os_get_current_thread);
    register_import("_ZN2nn2os17SetThreadCoreMaskEPNS0_10ThreadTypeEim", &hle_os_set_thread_core_mask);
    register_import("_ZN2nn2os26GetThreadAvailableCoreMaskEv", &hle_os_get_avail_core_mask);
    register_import("_ZN2nn2os20GetCurrentCoreNumberEv", &hle_os_get_current_core);
    register_import("_ZN2nn2os17GetThreadPriorityEPKNS0_10ThreadTypeE", &hle_os_get_thread_prio);
    register_import("nnosGetThreadPriority", &hle_os_get_thread_prio);
    register_import("_ZN2nn2os20ChangeThreadPriorityEPNS0_10ThreadTypeEi", &hle_os_change_thread_prio);
    register_import("_ZN2nn2os13SetThreadNameEPNS0_10ThreadTypeEPKc", &hle_os_set_thread_name);
    register_import("nnosSetThreadNamePointer", &hle_os_set_thread_name);
    register_import("_ZN2nn2os20GetThreadNamePointerEPKNS0_10ThreadTypeE", &hle_os_get_thread_name_ptr);
    register_import("_ZN2nn2os19GetCurrentStackInfoEPmS1_", &hle_os_get_stack_info);
    register_import("_ZN2nn2os11SleepThreadENS_8TimeSpanE", &hle_os_sleep_thread);
    register_import("nnosSleepThread", &hle_os_sleep_thread);
    register_import("_ZN2nn2os11YieldThreadEv", &hle_os_yield_thread);
    register_import("_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi", &hle_os_create_thread);
    register_import("_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mii", &hle_os_create_thread);
    register_import("nnosCreateThread", &hle_os_create_thread);
    register_import("_ZN2nn2os11StartThreadEPNS0_10ThreadTypeE", &hle_os_start_thread);
    register_import("nnosStartThread", &hle_os_start_thread);
    register_import("_ZN2nn2os10WaitThreadEPNS0_10ThreadTypeE", &hle_os_wait_thread);
    register_import("nnosWaitThread", &hle_os_wait_thread);
    register_import("_ZN2nn2os13DestroyThreadEPNS0_10ThreadTypeE", &hle_os_destroy_thread);
    register_import("nnosDestroyThread", &hle_os_destroy_thread);

    register_import("_ZN2nn2os15InitializeFiberEPNS0_9FiberTypeEPFS2_PvES3_S3_mi", &hle_os_init_fiber);
    register_import("_ZN2nn2os13FinalizeFiberEPNS0_9FiberTypeE", &hle_os_fini_fiber);
    register_import("_ZN2nn2os13SwitchToFiberEPNS0_9FiberTypeE", &hle_os_switch_fiber);
    register_import("_ZN2nn2os15GetCurrentFiberEv", &hle_os_get_current_fiber);

    register_import("_ZN2nn2os19GenerateRandomBytesEPvm", &hle_os_gen_random_bytes);
}

}  // namespace b2::hle
