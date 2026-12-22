#include "runtime/dispatch.hpp"

#include "runtime/memory.hpp"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
#endif

namespace b2::rt {

namespace {

std::vector<RecompFn> g_flat_table;
u64 g_flat_base = 0;
u64 g_flat_limit = 0;
constexpr u64 kSynthBase = 0x06000000ULL;
constexpr std::size_t kSynthSlots = 4096;
std::array<std::atomic<RecompFn>, kSynthSlots> g_synth_table{};
std::shared_mutex g_dyn_mtx;
std::unordered_map<u64, RecompFn> g_dynamic_table;

void print_host_backtrace() {
#ifdef _WIN32
    static std::mutex s_sym_mtx;
    std::lock_guard<std::mutex> lk(s_sym_mtx);
    HANDLE proc = GetCurrentProcess();
    void* frames[32]{};
    const USHORT n = CaptureStackBackTrace(1, 32, frames, nullptr);
    alignas(SYMBOL_INFO) char sym_buf[sizeof(SYMBOL_INFO) + 256]{};
    auto* sym = reinterpret_cast<SYMBOL_INFO*>(sym_buf);
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 255;
    std::fprintf(stderr, "  Host backtrace (thread=%lu):\n", static_cast<unsigned long>(GetCurrentThreadId()));
    for (USHORT i = 0; i < n; ++i) {
        DWORD64 disp = 0;
        const DWORD64 addr = reinterpret_cast<DWORD64>(frames[i]);
        if (SymFromAddr(proc, addr, &disp, sym)) {
            std::fprintf(stderr, "    #%02u %s + 0x%llx\n", static_cast<unsigned>(i), sym->Name, static_cast<unsigned long long>(disp));
        } else {
            std::fprintf(stderr, "    #%02u 0x%llx\n", static_cast<unsigned>(i), static_cast<unsigned long long>(addr));
        }
    }
    std::fflush(stderr);
#endif
}

}  // namespace

void dispatch_init(u64 image_base, u64 text_size, const FnTableEntry* entries, std::size_t count) {
    g_flat_base = image_base;
    g_flat_limit = image_base + text_size;
    g_flat_table.assign(static_cast<std::size_t>((text_size + 3) >> 2), nullptr);
    for (std::size_t i = 0; i < count; ++i) {
        const u64 slot = entries[i].rel_va >> 2;
        if (slot < g_flat_table.size()) {
            g_flat_table[static_cast<std::size_t>(slot)] = entries[i].fn;
        }
    }
}

void dispatch_register_dynamic(u64 guest_va, RecompFn fn) {
    if (guest_va >= kSynthBase && (guest_va & 3u) == 0) {
        const u64 idx = (guest_va - kSynthBase) >> 2;
        if (idx < kSynthSlots) {
            g_synth_table[static_cast<std::size_t>(idx)].store(fn, std::memory_order_release);
            return;
        }
    }
    std::unique_lock<std::shared_mutex> lk(g_dyn_mtx);
    g_dynamic_table[guest_va] = fn;
}

void dispatch_indirect(CpuContext& ctx, u64 guest_pc) {
    if (guest_pc >= g_flat_base && guest_pc < g_flat_limit && (guest_pc & 3u) == 0) {
        const RecompFn fn = g_flat_table[static_cast<std::size_t>((guest_pc - g_flat_base) >> 2)];
        if (fn) {
            fn(ctx);
            return;
        }
    }
    if (guest_pc >= kSynthBase && guest_pc < (kSynthBase + kSynthSlots * 4ULL) && (guest_pc & 3u) == 0) {
        const RecompFn fn = g_synth_table[static_cast<std::size_t>((guest_pc - kSynthBase) >> 2)].load(std::memory_order_acquire);
        if (fn) {
            fn(ctx);
            return;
        }
    }
    {
        std::shared_lock<std::shared_mutex> lk(g_dyn_mtx);
        auto it = g_dynamic_table.find(guest_pc);
        if (it != g_dynamic_table.end() && it->second) {
            const RecompFn fn = it->second;
            lk.unlock();
            fn(ctx);
            return;
        }
    }
    std::fprintf(stderr,
                 "[b2_rt] FATAL: Unresolved indirect branch/call target 0x%llx (rel=0x%llx, x0=0x%llx, x1=0x%llx, x2=0x%llx)\n",
                 static_cast<unsigned long long>(guest_pc),
                 static_cast<unsigned long long>(guest_pc - g_image_base),
                 static_cast<unsigned long long>(ctx.x[0]),
                 static_cast<unsigned long long>(ctx.x[1]),
                 static_cast<unsigned long long>(ctx.x[2]));
    std::fflush(stderr);
    print_host_backtrace();
    std::fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 99);
    std::abort();
}

[[noreturn]] void trap_udf(u64 pc, u32 imm) {
    std::fprintf(stderr,
                 "[b2_rt] FATAL: Executed UDF #0x%x at rel PC 0x%llx\n",
                 imm,
                 static_cast<unsigned long long>(pc));
    print_host_backtrace();
    std::abort();
}

}  // namespace b2::rt
