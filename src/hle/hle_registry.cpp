#include "hle/hle_registry.hpp"

#include "runtime/dispatch.hpp"
#include "runtime/memory.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>

namespace b2::hle {

bool g_trace_hle = true;
bool g_trace_libc = false;

namespace {

std::unordered_map<std::string, HleFn>& registry_map() {
    static std::unordered_map<std::string, HleFn> m;
    return m;
}

std::unordered_map<std::string, b2::rt::u64>& synth_va_map() {
    static std::unordered_map<std::string, b2::rt::u64> m;
    return m;
}

b2::rt::u64 g_next_synth_va = 0x06000000ULL;
std::mutex g_log_mtx;

}  // namespace

void register_import(const char* symbol_name, HleFn fn) {
    registry_map()[symbol_name] = fn;
}

HleFn find_import(const char* symbol_name) {
    auto& m = registry_map();
    auto it = m.find(symbol_name);
    return (it != m.end()) ? it->second : nullptr;
}

b2::rt::u64 alloc_synthetic_fn_va(const char* symbol_name, HleFn fn) {
    auto& sm = synth_va_map();
    auto it = sm.find(symbol_name);
    if (it != sm.end()) {
        if (fn) b2::rt::dispatch_register_dynamic(it->second, fn);
        return it->second;
    }
    const b2::rt::u64 va = g_next_synth_va;
    g_next_synth_va += 4;
    sm[symbol_name] = va;
    if (fn) {
        b2::rt::dispatch_register_dynamic(va, fn);
    }
    return va;
}

[[noreturn]] void unimplemented_import_trap(b2::rt::CpuContext& ctx, const char* symbol_name) {
    std::lock_guard<std::mutex> lk(g_log_mtx);
    std::fprintf(stderr,
                 "\n[b2_hle] UNIMPLEMENTED IMPORT CALLED: %s\n"
                 "  x0=0x%llx  x1=0x%llx  x2=0x%llx  x3=0x%llx\n"
                 "  x4=0x%llx  x5=0x%llx  sp=0x%llx  lr=0x%llx\n",
                 symbol_name,
                 static_cast<unsigned long long>(ctx.x[0]),
                 static_cast<unsigned long long>(ctx.x[1]),
                 static_cast<unsigned long long>(ctx.x[2]),
                 static_cast<unsigned long long>(ctx.x[3]),
                 static_cast<unsigned long long>(ctx.x[4]),
                 static_cast<unsigned long long>(ctx.x[5]),
                 static_cast<unsigned long long>(ctx.sp()),
                 static_cast<unsigned long long>(ctx.lr()));
    std::fflush(stderr);
    std::exit(42);
}

void init_all_hle() {
    register_all_libc();
    register_all_os();
    register_all_mem_util();
    register_all_fs();
    register_all_platform();
    register_all_graphics();
    register_all_net_stubs();
}

std::string read_guest_cstr(b2::rt::u64 guest_addr, std::size_t max_len) {
    if (guest_addr == 0 || !b2::rt::g_mem_base) return {};
    const char* p = reinterpret_cast<const char*>(b2::rt::g_mem_base + guest_addr);
    std::size_t n = 0;
    while (n < max_len && p[n] != '\0') ++n;
    return std::string(p, n);
}

static void hle_vlog(const char* tag, const char* fmt, va_list ap) {
    std::lock_guard<std::mutex> lk(g_log_mtx);
    std::fprintf(stderr, "[%s] ", tag);
    std::vfprintf(stderr, fmt, ap);
    std::fprintf(stderr, "\n");
    std::fflush(stderr);
}

void hle_log(const char* tag, const char* fmt, ...) {
    if (!g_trace_hle) return;
    va_list ap;
    va_start(ap, fmt);
    hle_vlog(tag, fmt, ap);
    va_end(ap);
}

void hle_error(const char* tag, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    hle_vlog(tag, fmt, ap);
    va_end(ap);
}

}  // namespace b2::hle
