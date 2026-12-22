#include "hle/hle_registry.hpp"

#include "runtime/dispatch.hpp"
#include "runtime/memory.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace b2::hle {

namespace {

using namespace b2::rt;

// =============================================================================
// AArch64 AAPCS64 Variadic Formatter (for snprintf, vsnprintf, printf, etc.)
// =============================================================================

struct A64VaReader {
    bool from_va_list = false;
    // Direct-call state
    const CpuContext* ctx = nullptr;
    int next_gr = 0;
    int next_vr = 0;
    u64 next_stack = 0;

    // Guest va_list struct state ({u64 stack, u64 gr_top, u64 vr_top, i32 gr_offs, i32 vr_offs})
    u64 va_stack = 0;
    u64 va_gr_top = 0;
    u64 va_vr_top = 0;
    i32 va_gr_offs = 0;
    i32 va_vr_offs = 0;

    static A64VaReader from_direct(const CpuContext& c, int first_gr, int first_vr = 0) {
        A64VaReader r{};
        r.ctx = &c;
        r.next_gr = first_gr;
        r.next_vr = first_vr;
        r.next_stack = c.sp();
        return r;
    }

    static A64VaReader from_guest_valist(u64 va_list_guest_addr) {
        A64VaReader r{};
        r.from_va_list = true;
        if (va_list_guest_addr != 0) {
            r.va_stack   = mem_read<u64>(va_list_guest_addr + 0);
            r.va_gr_top  = mem_read<u64>(va_list_guest_addr + 8);
            r.va_vr_top  = mem_read<u64>(va_list_guest_addr + 16);
            r.va_gr_offs = mem_read<i32>(va_list_guest_addr + 24);
            r.va_vr_offs = mem_read<i32>(va_list_guest_addr + 28);
        }
        return r;
    }

    u64 next_u64() {
        if (!from_va_list) {
            if (next_gr < 8) return ctx->x[next_gr++];
            const u64 v = mem_read<u64>(next_stack);
            next_stack += 8;
            return v;
        }
        if (va_gr_offs < 0) {
            const u64 addr = static_cast<u64>(static_cast<i64>(va_gr_top) + va_gr_offs);
            va_gr_offs += 8;
            return mem_read<u64>(addr);
        }
        const u64 v = mem_read<u64>(va_stack);
        va_stack += 8;
        return v;
    }

    double next_f64() {
        if (!from_va_list) {
            if (next_vr < 8) return ctx->v[next_vr++].f64_at(0);
            const double v = mem_read<double>(next_stack);
            next_stack += 8;
            return v;
        }
        if (va_vr_offs < 0) {
            const u64 addr = static_cast<u64>(static_cast<i64>(va_vr_top) + va_vr_offs);
            va_vr_offs += 16;
            return mem_read<double>(addr);
        }
        const double v = mem_read<double>(va_stack);
        va_stack += 8;
        return v;
    }
};

std::string format_a64_printf(const std::string& fmt, A64VaReader& va) {
    std::string out;
    out.reserve(fmt.size() + 64);

    for (std::size_t i = 0; i < fmt.size();) {
        if (fmt[i] != '%') {
            out.push_back(fmt[i++]);
            continue;
        }
        if (i + 1 < fmt.size() && fmt[i + 1] == '%') {
            out.push_back('%');
            i += 2;
            continue;
        }

        const std::size_t start = i++;
        std::string spec = "%";

        // Flags
        while (i < fmt.size() && (fmt[i] == '-' || fmt[i] == '+' || fmt[i] == ' ' || fmt[i] == '#' || fmt[i] == '0')) {
            spec.push_back(fmt[i++]);
        }
        // Width
        int dyn_width = 0;
        bool has_dyn_width = false;
        if (i < fmt.size() && fmt[i] == '*') {
            dyn_width = static_cast<int>(va.next_u64());
            has_dyn_width = true;
            spec.push_back('*');
            ++i;
        } else {
            while (i < fmt.size() && std::isdigit(static_cast<unsigned char>(fmt[i]))) spec.push_back(fmt[i++]);
        }
        // Precision
        int dyn_prec = 0;
        bool has_dyn_prec = false;
        if (i < fmt.size() && fmt[i] == '.') {
            spec.push_back(fmt[i++]);
            if (i < fmt.size() && fmt[i] == '*') {
                dyn_prec = static_cast<int>(va.next_u64());
                has_dyn_prec = true;
                spec.push_back('*');
                ++i;
            } else {
                while (i < fmt.size() && std::isdigit(static_cast<unsigned char>(fmt[i]))) spec.push_back(fmt[i++]);
            }
        }
        // Length modifier
        int len_mod = 0;  // 0=default, 1=l(64-bit on LP64!), 2=ll/z/t/j
        while (i < fmt.size() && (fmt[i] == 'h' || fmt[i] == 'l' || fmt[i] == 'z' || fmt[i] == 't' || fmt[i] == 'j')) {
            if (fmt[i] == 'l' || fmt[i] == 'z' || fmt[i] == 't' || fmt[i] == 'j') ++len_mod;
            ++i;
        }
        if (i >= fmt.size()) {
            out.append(fmt.substr(start));
            break;
        }
        const char conv = fmt[i++];

        // On AArch64 LP64 `long` is 64-bit, whereas on Win64 `long` is 32-bit; map l/ll to ll!
        if (len_mod >= 1 && (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o')) {
            spec += "ll";
        }
        spec.push_back(conv);

        char buf[512];
        auto emit_fmt = [&](auto arg) {
            int n = 0;
            if (has_dyn_width && has_dyn_prec) n = std::snprintf(buf, sizeof(buf), spec.c_str(), dyn_width, dyn_prec, arg);
            else if (has_dyn_width) n = std::snprintf(buf, sizeof(buf), spec.c_str(), dyn_width, arg);
            else if (has_dyn_prec) n = std::snprintf(buf, sizeof(buf), spec.c_str(), dyn_prec, arg);
            else n = std::snprintf(buf, sizeof(buf), spec.c_str(), arg);
            if (n > 0) out.append(buf, static_cast<std::size_t>(std::min<int>(n, sizeof(buf) - 1)));
        };

        switch (conv) {
            case 'd': case 'i':
                if (len_mod >= 1) emit_fmt(static_cast<long long>(va.next_u64()));
                else emit_fmt(static_cast<int>(va.next_u64()));
                break;
            case 'u': case 'x': case 'X': case 'o':
                if (len_mod >= 1) emit_fmt(static_cast<unsigned long long>(va.next_u64()));
                else emit_fmt(static_cast<unsigned int>(va.next_u64()));
                break;
            case 'p': {
                const u64 p = va.next_u64();
                std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(p));
                out.append(buf);
                break;
            }
            case 'c':
                emit_fmt(static_cast<int>(va.next_u64() & 0xFFu));
                break;
            case 's': {
                const u64 sp = va.next_u64();
                const std::string s = sp ? read_guest_cstr(sp) : "(null)";
                if (!has_dyn_width && !has_dyn_prec && spec == "%s") out.append(s);
                else emit_fmt(s.c_str());
                break;
            }
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G':
                emit_fmt(va.next_f64());
                break;
            default:
                out.push_back(conv);
                break;
        }
    }
    return out;
}

// Per-thread guest errno storage (allocated lazily inside HLE globals tail)
std::mutex g_errno_mtx;
u64 g_next_errno_va = 0x07080000ULL;
thread_local u64 t_errno_va = 0;

u64 get_thread_errno_va() {
    if (t_errno_va == 0) {
        std::lock_guard<std::mutex> lk(g_errno_mtx);
        t_errno_va = g_next_errno_va;
        g_next_errno_va += 8;
        mem_write<i32>(t_errno_va, 0);
    }
    return t_errno_va;
}

// C++ static local guards: the map holds the guards whose constructor is running and the thread running it.
std::mutex g_cxa_guard_mtx;
std::condition_variable g_cxa_guard_cv;
std::unordered_map<u64, std::thread::id> g_cxa_guards_running;

// Guest callback helper (used by qsort & bsearch)
i32 invoke_guest_cmp(const CpuContext& caller, u64 cmp_fn, u64 a_va, u64 b_va) {
    CpuContext cb{};
    cb.x[0] = a_va;
    cb.x[1] = b_va;
    cb.sp() = (caller.sp() - 0x200) & ~0xFULL;
    dispatch_indirect(cb, cmp_fn);
    return static_cast<i32>(cb.x[0]);
}

// =============================================================================
// C Standard Library Implementations
// =============================================================================

void hle_memcpy(CpuContext& ctx) {
    if (ctx.x[2] != 0) std::memcpy(g_mem_base + ctx.x[0], g_mem_base + ctx.x[1], static_cast<std::size_t>(ctx.x[2]));
}
void hle_memmove(CpuContext& ctx) {
    if (ctx.x[2] != 0) std::memmove(g_mem_base + ctx.x[0], g_mem_base + ctx.x[1], static_cast<std::size_t>(ctx.x[2]));
}
void hle_memset(CpuContext& ctx) {
    if (ctx.x[2] != 0) std::memset(g_mem_base + ctx.x[0], static_cast<int>(ctx.x[1] & 0xFFu), static_cast<std::size_t>(ctx.x[2]));
}
void hle_memcmp(CpuContext& ctx) {
    const int r = (ctx.x[2] == 0) ? 0 : std::memcmp(g_mem_base + ctx.x[0], g_mem_base + ctx.x[1], static_cast<std::size_t>(ctx.x[2]));
    ctx.x[0] = static_cast<u64>(static_cast<u32>(r));
}
void hle_memchr(CpuContext& ctx) {
    const u8* p = static_cast<const u8*>(std::memchr(g_mem_base + ctx.x[0], static_cast<int>(ctx.x[1] & 0xFFu), static_cast<std::size_t>(ctx.x[2])));
    ctx.x[0] = p ? static_cast<u64>(p - g_mem_base) : 0ULL;
}

void hle_strlen(CpuContext& ctx) {
    ctx.x[0] = ctx.x[0] ? std::strlen(reinterpret_cast<const char*>(g_mem_base + ctx.x[0])) : 0ULL;
}
void hle_strnlen(CpuContext& ctx) {
    const char* s = reinterpret_cast<const char*>(g_mem_base + ctx.x[0]);
    std::size_t n = 0;
    const std::size_t max_n = static_cast<std::size_t>(ctx.x[1]);
    while (n < max_n && s[n] != '\0') ++n;
    ctx.x[0] = n;
}
void hle_strcmp(CpuContext& ctx) {
    const int r = std::strcmp(reinterpret_cast<const char*>(g_mem_base + ctx.x[0]),
                              reinterpret_cast<const char*>(g_mem_base + ctx.x[1]));
    ctx.x[0] = static_cast<u64>(static_cast<u32>(r));
}
void hle_strncmp(CpuContext& ctx) {
    const int r = std::strncmp(reinterpret_cast<const char*>(g_mem_base + ctx.x[0]),
                               reinterpret_cast<const char*>(g_mem_base + ctx.x[1]),
                               static_cast<std::size_t>(ctx.x[2]));
    ctx.x[0] = static_cast<u64>(static_cast<u32>(r));
}
void hle_strcasecmp(CpuContext& ctx) {
    const int r = _stricmp(reinterpret_cast<const char*>(g_mem_base + ctx.x[0]),
                           reinterpret_cast<const char*>(g_mem_base + ctx.x[1]));
    ctx.x[0] = static_cast<u64>(static_cast<u32>(r));
}
void hle_strncasecmp(CpuContext& ctx) {
    const int r = _strnicmp(reinterpret_cast<const char*>(g_mem_base + ctx.x[0]),
                            reinterpret_cast<const char*>(g_mem_base + ctx.x[1]),
                            static_cast<std::size_t>(ctx.x[2]));
    ctx.x[0] = static_cast<u64>(static_cast<u32>(r));
}
void hle_strcpy(CpuContext& ctx) {
    std::strcpy(reinterpret_cast<char*>(g_mem_base + ctx.x[0]),
                reinterpret_cast<const char*>(g_mem_base + ctx.x[1]));
}
void hle_strncpy(CpuContext& ctx) {
    std::strncpy(reinterpret_cast<char*>(g_mem_base + ctx.x[0]),
                 reinterpret_cast<const char*>(g_mem_base + ctx.x[1]),
                 static_cast<std::size_t>(ctx.x[2]));
}
void hle_strcat(CpuContext& ctx) {
    std::strcat(reinterpret_cast<char*>(g_mem_base + ctx.x[0]),
                reinterpret_cast<const char*>(g_mem_base + ctx.x[1]));
}
void hle_strncat(CpuContext& ctx) {
    std::strncat(reinterpret_cast<char*>(g_mem_base + ctx.x[0]),
                 reinterpret_cast<const char*>(g_mem_base + ctx.x[1]),
                 static_cast<std::size_t>(ctx.x[2]));
}
void hle_strchr(CpuContext& ctx) {
    const char* p = std::strchr(reinterpret_cast<const char*>(g_mem_base + ctx.x[0]), static_cast<int>(ctx.x[1] & 0xFFu));
    ctx.x[0] = p ? static_cast<u64>(reinterpret_cast<const u8*>(p) - g_mem_base) : 0ULL;
}
void hle_strrchr(CpuContext& ctx) {
    const char* p = std::strrchr(reinterpret_cast<const char*>(g_mem_base + ctx.x[0]), static_cast<int>(ctx.x[1] & 0xFFu));
    ctx.x[0] = p ? static_cast<u64>(reinterpret_cast<const u8*>(p) - g_mem_base) : 0ULL;
}
void hle_strstr(CpuContext& ctx) {
    const char* p = std::strstr(reinterpret_cast<const char*>(g_mem_base + ctx.x[0]),
                                reinterpret_cast<const char*>(g_mem_base + ctx.x[1]));
    ctx.x[0] = p ? static_cast<u64>(reinterpret_cast<const u8*>(p) - g_mem_base) : 0ULL;
}
void hle_strcspn(CpuContext& ctx) {
    ctx.x[0] = std::strcspn(reinterpret_cast<const char*>(g_mem_base + ctx.x[0]),
                            reinterpret_cast<const char*>(g_mem_base + ctx.x[1]));
}
void hle_strpbrk(CpuContext& ctx) {
    const char* p = std::strpbrk(reinterpret_cast<const char*>(g_mem_base + ctx.x[0]),
                                 reinterpret_cast<const char*>(g_mem_base + ctx.x[1]));
    ctx.x[0] = p ? static_cast<u64>(reinterpret_cast<const u8*>(p) - g_mem_base) : 0ULL;
}
void hle_strtok(CpuContext& ctx) {
    thread_local char* t_save = nullptr;
    char* s = ctx.x[0] ? reinterpret_cast<char*>(g_mem_base + ctx.x[0]) : t_save;
    const char* delim = reinterpret_cast<const char*>(g_mem_base + ctx.x[1]);
    if (!s) { ctx.x[0] = 0; return; }
    s += std::strspn(s, delim);
    if (*s == '\0') { t_save = nullptr; ctx.x[0] = 0; return; }
    char* tok = s;
    s = std::strpbrk(tok, delim);
    if (s) { *s = '\0'; t_save = s + 1; }
    else { t_save = nullptr; }
    ctx.x[0] = static_cast<u64>(reinterpret_cast<const u8*>(tok) - g_mem_base);
}
void hle_strdup(CpuContext& ctx) {
    const std::string s = read_guest_cstr(ctx.x[0]);
    // Invoke main's own exported malloc (VA 0x11fc504)
    CpuContext mc{};
    mc.x[0] = s.size() + 1;
    mc.sp() = (ctx.sp() - 0x200) & ~0xFULL;
    dispatch_indirect(mc, g_image_base + 0x11fc504ULL);
    if (mc.x[0] != 0) {
        std::memcpy(g_mem_base + mc.x[0], s.c_str(), s.size() + 1);
    }
    ctx.x[0] = mc.x[0];
}

// Note: On AArch64 Linux/Switch, wchar_t is 32-bit (u32), whereas on Windows wchar_t is 16-bit!
void hle_wcslen(CpuContext& ctx) {
    const u32* p = reinterpret_cast<const u32*>(g_mem_base + ctx.x[0]);
    std::size_t n = 0;
    while (p[n] != 0) ++n;
    ctx.x[0] = n;
}
void hle_wcscmp(CpuContext& ctx) {
    const u32* a = reinterpret_cast<const u32*>(g_mem_base + ctx.x[0]);
    const u32* b = reinterpret_cast<const u32*>(g_mem_base + ctx.x[1]);
    while (*a && *a == *b) { ++a; ++b; }
    ctx.x[0] = static_cast<u64>(static_cast<u32>((*a > *b) - (*a < *b)));
}
void hle_wcscpy(CpuContext& ctx) {
    u32* d = reinterpret_cast<u32*>(g_mem_base + ctx.x[0]);
    const u32* s = reinterpret_cast<const u32*>(g_mem_base + ctx.x[1]);
    while ((*d++ = *s++) != 0) {}
}
void hle_wcsrtombs(CpuContext& ctx) {
    // Simplified UTF-32 -> UTF-8 conversion
    const u64 dst_va = ctx.x[0];
    const u64 src_ptr_va = ctx.x[1];
    const std::size_t len = static_cast<std::size_t>(ctx.x[2]);
    u64 src_va = mem_read<u64>(src_ptr_va);
    std::size_t written = 0;
    while (true) {
        const u32 cp = mem_read<u32>(src_va);
        if (cp == 0) {
            if (dst_va && written < len) mem_write<u8>(dst_va + written, 0);
            if (dst_va) mem_write<u64>(src_ptr_va, 0);
            break;
        }
        u8 tmp[4];
        std::size_t n = 0;
        if (cp < 0x80) { tmp[0] = static_cast<u8>(cp); n = 1; }
        else if (cp < 0x800) { tmp[0] = static_cast<u8>(0xC0 | (cp >> 6)); tmp[1] = static_cast<u8>(0x80 | (cp & 0x3F)); n = 2; }
        else if (cp < 0x10000) { tmp[0] = static_cast<u8>(0xE0 | (cp >> 12)); tmp[1] = static_cast<u8>(0x80 | ((cp >> 6) & 0x3F)); tmp[2] = static_cast<u8>(0x80 | (cp & 0x3F)); n = 3; }
        else { tmp[0] = static_cast<u8>(0xF0 | (cp >> 18)); tmp[1] = static_cast<u8>(0x80 | ((cp >> 12) & 0x3F)); tmp[2] = static_cast<u8>(0x80 | ((cp >> 6) & 0x3F)); tmp[3] = static_cast<u8>(0x80 | (cp & 0x3F)); n = 4; }
        if (dst_va && written + n > len) { mem_write<u64>(src_ptr_va, src_va); break; }
        if (dst_va) std::memcpy(g_mem_base + dst_va + written, tmp, n);
        written += n;
        src_va += 4;
    }
    ctx.x[0] = written;
}

void hle_snprintf(CpuContext& ctx) {
    const u64 dst = ctx.x[0];
    const std::size_t cap = static_cast<std::size_t>(ctx.x[1]);
    const std::string fmt = read_guest_cstr(ctx.x[2]);
    auto va = A64VaReader::from_direct(ctx, 3, 0);
    const std::string res = format_a64_printf(fmt, va);
    if (dst && cap > 0) {
        const std::size_t cp = std::min(res.size(), cap - 1);
        std::memcpy(g_mem_base + dst, res.data(), cp);
        g_mem_base[dst + cp] = 0;
    }
    ctx.x[0] = static_cast<u64>(static_cast<u32>(res.size()));
}
void hle_sprintf(CpuContext& ctx) {
    const u64 dst = ctx.x[0];
    const std::string fmt = read_guest_cstr(ctx.x[1]);
    auto va = A64VaReader::from_direct(ctx, 2, 0);
    const std::string res = format_a64_printf(fmt, va);
    if (dst) std::memcpy(g_mem_base + dst, res.c_str(), res.size() + 1);
    ctx.x[0] = static_cast<u64>(static_cast<u32>(res.size()));
}
void hle_vsnprintf(CpuContext& ctx) {
    const u64 dst = ctx.x[0];
    const std::size_t cap = static_cast<std::size_t>(ctx.x[1]);
    const std::string fmt = read_guest_cstr(ctx.x[2]);
    auto va = A64VaReader::from_guest_valist(ctx.x[3]);
    const std::string res = format_a64_printf(fmt, va);
    if (dst && cap > 0) {
        const std::size_t cp = std::min(res.size(), cap - 1);
        std::memcpy(g_mem_base + dst, res.data(), cp);
        g_mem_base[dst + cp] = 0;
    }
    ctx.x[0] = static_cast<u64>(static_cast<u32>(res.size()));
}
void hle_vsprintf(CpuContext& ctx) {
    const u64 dst = ctx.x[0];
    const std::string fmt = read_guest_cstr(ctx.x[1]);
    auto va = A64VaReader::from_guest_valist(ctx.x[2]);
    const std::string res = format_a64_printf(fmt, va);
    if (dst) std::memcpy(g_mem_base + dst, res.c_str(), res.size() + 1);
    ctx.x[0] = static_cast<u64>(static_cast<u32>(res.size()));
}
void hle_printf(CpuContext& ctx) {
    const std::string fmt = read_guest_cstr(ctx.x[0]);
    auto va = A64VaReader::from_direct(ctx, 1, 0);
    const std::string res = format_a64_printf(fmt, va);
    hle_log("game:printf", "%s", res.c_str());
    ctx.x[0] = static_cast<u64>(static_cast<u32>(res.size()));
}
void hle_fprintf(CpuContext& ctx) {
    const std::string fmt = read_guest_cstr(ctx.x[1]);
    auto va = A64VaReader::from_direct(ctx, 2, 0);
    const std::string res = format_a64_printf(fmt, va);
    hle_log("game:fprintf", "%s", res.c_str());
    ctx.x[0] = static_cast<u64>(static_cast<u32>(res.size()));
}
void hle_puts(CpuContext& ctx) {
    const std::string s = read_guest_cstr(ctx.x[0]);
    hle_log("game:puts", "%s", s.c_str());
    ctx.x[0] = static_cast<u64>(static_cast<u32>(s.size() + 1));
}
void hle_swprintf(CpuContext& ctx) {
    // Minimal UTF-32 swprintf stub writing ASCII/empty cleanly
    const u64 dst = ctx.x[0];
    const std::size_t cap = static_cast<std::size_t>(ctx.x[1]);
    if (dst && cap > 0) mem_write<u32>(dst, 0);
    ctx.x[0] = 0;
}
void hle_sscanf(CpuContext& ctx) {
    // Support common numeric/string sscanf patterns cleanly
    const std::string str = read_guest_cstr(ctx.x[0]);
    const std::string fmt = read_guest_cstr(ctx.x[1]);
    int matched = 0;
    const char* sp = str.c_str();
    int gr = 2;
    for (std::size_t i = 0; i < fmt.size() && *sp;) {
        if (std::isspace(static_cast<unsigned char>(fmt[i]))) {
            while (*sp && std::isspace(static_cast<unsigned char>(*sp))) ++sp;
            ++i;
            continue;
        }
        if (fmt[i] != '%') {
            if (*sp != fmt[i]) break;
            ++sp; ++i; continue;
        }
        ++i;
        bool is_long = false;
        while (i < fmt.size() && (fmt[i] == 'l' || fmt[i] == 'h')) {
            if (fmt[i] == 'l') is_long = true;
            ++i;
        }
        if (i >= fmt.size()) break;
        const char conv = fmt[i++];
        const u64 out_va = (gr < 8) ? ctx.x[gr++] : 0;
        if (!out_va) break;
        char* endp = nullptr;
        if (conv == 'd' || conv == 'i') {
            long long v = std::strtoll(sp, &endp, conv == 'i' ? 0 : 10);
            if (endp == sp) break;
            if (is_long) mem_write<i64>(out_va, v);
            else mem_write<i32>(out_va, static_cast<i32>(v));
            sp = endp; ++matched;
        } else if (conv == 'u' || conv == 'x' || conv == 'X') {
            unsigned long long v = std::strtoull(sp, &endp, (conv == 'u') ? 10 : 16);
            if (endp == sp) break;
            if (is_long) mem_write<u64>(out_va, v);
            else mem_write<u32>(out_va, static_cast<u32>(v));
            sp = endp; ++matched;
        } else if (conv == 'f' || conv == 'g' || conv == 'e') {
            double v = std::strtod(sp, &endp);
            if (endp == sp) break;
            if (is_long) mem_write<double>(out_va, v);
            else mem_write<float>(out_va, static_cast<float>(v));
            sp = endp; ++matched;
        } else if (conv == 's') {
            while (*sp && std::isspace(static_cast<unsigned char>(*sp))) ++sp;
            const char* st = sp;
            while (*sp && !std::isspace(static_cast<unsigned char>(*sp))) ++sp;
            const std::size_t n = static_cast<std::size_t>(sp - st);
            std::memcpy(g_mem_base + out_va, st, n);
            g_mem_base[out_va + n] = 0;
            ++matched;
        } else break;
    }
    ctx.x[0] = static_cast<u64>(static_cast<u32>(matched));
}

void hle_atoi(CpuContext& ctx) { ctx.x[0] = static_cast<u64>(static_cast<u32>(std::atoi(reinterpret_cast<const char*>(g_mem_base + ctx.x[0])))); }
void hle_atol(CpuContext& ctx) { ctx.x[0] = static_cast<u64>(std::strtoll(reinterpret_cast<const char*>(g_mem_base + ctx.x[0]), nullptr, 10)); }
void hle_atof(CpuContext& ctx) { ctx.v[0].set_scalar_zero<double>(std::atof(reinterpret_cast<const char*>(g_mem_base + ctx.x[0]))); }
void hle_strtol(CpuContext& ctx) {
    const char* s = reinterpret_cast<const char*>(g_mem_base + ctx.x[0]);
    char* endp = nullptr;
    const long long v = std::strtoll(s, &endp, static_cast<int>(ctx.x[2]));
    if (ctx.x[1]) mem_write<u64>(ctx.x[1], static_cast<u64>(reinterpret_cast<const u8*>(endp) - g_mem_base));
    ctx.x[0] = static_cast<u64>(v);
}
void hle_strtoul(CpuContext& ctx) {
    const char* s = reinterpret_cast<const char*>(g_mem_base + ctx.x[0]);
    char* endp = nullptr;
    const unsigned long long v = std::strtoull(s, &endp, static_cast<int>(ctx.x[2]));
    if (ctx.x[1]) mem_write<u64>(ctx.x[1], static_cast<u64>(reinterpret_cast<const u8*>(endp) - g_mem_base));
    ctx.x[0] = static_cast<u64>(v);
}
void hle_strtod(CpuContext& ctx) {
    const char* s = reinterpret_cast<const char*>(g_mem_base + ctx.x[0]);
    char* endp = nullptr;
    const double v = std::strtod(s, &endp);
    if (ctx.x[1]) mem_write<u64>(ctx.x[1], static_cast<u64>(reinterpret_cast<const u8*>(endp) - g_mem_base));
    ctx.v[0].set_scalar_zero<double>(v);
}

void hle_tolower(CpuContext& ctx) { ctx.x[0] = static_cast<u64>(static_cast<u32>(std::tolower(static_cast<int>(ctx.x[0] & 0xFFu)))); }
void hle_toupper(CpuContext& ctx) { ctx.x[0] = static_cast<u64>(static_cast<u32>(std::toupper(static_cast<int>(ctx.x[0] & 0xFFu)))); }
void hle_isspace(CpuContext& ctx) { ctx.x[0] = std::isspace(static_cast<int>(ctx.x[0] & 0xFFu)) ? 1 : 0; }
void hle_isprint(CpuContext& ctx) { ctx.x[0] = std::isprint(static_cast<int>(ctx.x[0] & 0xFFu)) ? 1 : 0; }
void hle_isxdigit(CpuContext& ctx) { ctx.x[0] = std::isxdigit(static_cast<int>(ctx.x[0] & 0xFFu)) ? 1 : 0; }
void hle_isalnum(CpuContext& ctx) { ctx.x[0] = std::isalnum(static_cast<int>(ctx.x[0] & 0xFFu)) ? 1 : 0; }
void hle_abs(CpuContext& ctx) { ctx.x[0] = static_cast<u64>(static_cast<u32>(std::abs(static_cast<i32>(ctx.x[0])))); }
void hle_div(CpuContext& ctx) {
    const auto d = std::div(static_cast<int>(ctx.x[0]), static_cast<int>(ctx.x[1]));
    // 8-byte struct {int quot, int rem} returned packed in x0 on AArch64!
    ctx.x[0] = (static_cast<u64>(static_cast<u32>(d.rem)) << 32) | static_cast<u64>(static_cast<u32>(d.quot));
}
// The guest RAND_MAX is 2^31-1 and the game scales results by 2^-31, so the host rand() cannot be used
// (Windows only returns 15 bits). One 64-bit LCG shared by all guest threads; the top 31 bits are returned.
std::atomic<u64> g_rand_state{0};
void hle_rand(CpuContext& ctx) {
    u64 cur = g_rand_state.load(std::memory_order_relaxed);
    u64 next = 0;
    do {
        next = cur * 6364136223846793005ULL + 1ULL;
    } while (!g_rand_state.compare_exchange_weak(cur, next, std::memory_order_relaxed));
    ctx.x[0] = next >> 33;
}
void hle_errno_location(CpuContext& ctx) { ctx.x[0] = get_thread_errno_va(); }
void hle_getenv(CpuContext& ctx) { ctx.x[0] = 0; }
void hle_time(CpuContext& ctx) {
    const i64 t = static_cast<i64>(std::time(nullptr));
    if (ctx.x[0]) mem_write<i64>(ctx.x[0], t);
    ctx.x[0] = static_cast<u64>(t);
}
void hle_gmtime(CpuContext& ctx) {
    thread_local u64 t_tm_va = 0;
    if (t_tm_va == 0) {
        std::lock_guard<std::mutex> lk(g_errno_mtx);
        t_tm_va = g_next_errno_va;
        g_next_errno_va += 64;
    }
    const std::time_t tt = static_cast<std::time_t>(mem_read<i64>(ctx.x[0]));
    std::tm tm_val{};
    gmtime_s(&tm_val, &tt);
    mem_write<i32>(t_tm_va + 0, tm_val.tm_sec);
    mem_write<i32>(t_tm_va + 4, tm_val.tm_min);
    mem_write<i32>(t_tm_va + 8, tm_val.tm_hour);
    mem_write<i32>(t_tm_va + 12, tm_val.tm_mday);
    mem_write<i32>(t_tm_va + 16, tm_val.tm_mon);
    mem_write<i32>(t_tm_va + 20, tm_val.tm_year);
    mem_write<i32>(t_tm_va + 24, tm_val.tm_wday);
    mem_write<i32>(t_tm_va + 28, tm_val.tm_yday);
    mem_write<i32>(t_tm_va + 32, tm_val.tm_isdst);
    ctx.x[0] = t_tm_va;
}
void hle_strerror(CpuContext& ctx) {
    static u64 err_str_va = 0;
    if (err_str_va == 0) {
        std::lock_guard<std::mutex> lk(g_errno_mtx);
        err_str_va = g_next_errno_va;
        g_next_errno_va += 64;
        std::strcpy(reinterpret_cast<char*>(g_mem_base + err_str_va), "HLE error");
    }
    ctx.x[0] = err_str_va;
}

// Math
void hle_sinf(CpuContext& c)   { c.v[0].set_scalar_zero<float>(std::sin(c.v[0].f32_at(0))); }
void hle_cosf(CpuContext& c)   { c.v[0].set_scalar_zero<float>(std::cos(c.v[0].f32_at(0))); }
void hle_tanf(CpuContext& c)   { c.v[0].set_scalar_zero<float>(std::tan(c.v[0].f32_at(0))); }
void hle_asinf(CpuContext& c)  { c.v[0].set_scalar_zero<float>(std::asin(c.v[0].f32_at(0))); }
void hle_acosf(CpuContext& c)  { c.v[0].set_scalar_zero<float>(std::acos(c.v[0].f32_at(0))); }
void hle_atanf(CpuContext& c)  { c.v[0].set_scalar_zero<float>(std::atan(c.v[0].f32_at(0))); }
void hle_atan2f(CpuContext& c) { c.v[0].set_scalar_zero<float>(std::atan2(c.v[0].f32_at(0), c.v[1].f32_at(0))); }
void hle_sqrtf(CpuContext& c)  { c.v[0].set_scalar_zero<float>(std::sqrt(c.v[0].f32_at(0))); }
void hle_powf(CpuContext& c)   { c.v[0].set_scalar_zero<float>(std::pow(c.v[0].f32_at(0), c.v[1].f32_at(0))); }
void hle_expf(CpuContext& c)   { c.v[0].set_scalar_zero<float>(std::exp(c.v[0].f32_at(0))); }
void hle_exp2f(CpuContext& c)  { c.v[0].set_scalar_zero<float>(std::exp2(c.v[0].f32_at(0))); }
void hle_logf(CpuContext& c)   { c.v[0].set_scalar_zero<float>(std::log(c.v[0].f32_at(0))); }
void hle_log10f(CpuContext& c) { c.v[0].set_scalar_zero<float>(std::log10(c.v[0].f32_at(0))); }
void hle_fmodf(CpuContext& c)  { c.v[0].set_scalar_zero<float>(std::fmod(c.v[0].f32_at(0), c.v[1].f32_at(0))); }
void hle_modff(CpuContext& c)  {
    float ip = 0.0f;
    const float frac = std::modf(c.v[0].f32_at(0), &ip);
    if (c.x[0]) mem_write<float>(c.x[0], ip);
    c.v[0].set_scalar_zero<float>(frac);
}
void hle_sin(CpuContext& c)    { c.v[0].set_scalar_zero<double>(std::sin(c.v[0].f64_at(0))); }
void hle_cos(CpuContext& c)    { c.v[0].set_scalar_zero<double>(std::cos(c.v[0].f64_at(0))); }
void hle_tan(CpuContext& c)    { c.v[0].set_scalar_zero<double>(std::tan(c.v[0].f64_at(0))); }
void hle_atan2(CpuContext& c)  { c.v[0].set_scalar_zero<double>(std::atan2(c.v[0].f64_at(0), c.v[1].f64_at(0))); }
void hle_sqrt(CpuContext& c)   { c.v[0].set_scalar_zero<double>(std::sqrt(c.v[0].f64_at(0))); }
void hle_pow(CpuContext& c)    { c.v[0].set_scalar_zero<double>(std::pow(c.v[0].f64_at(0), c.v[1].f64_at(0))); }
void hle_exp(CpuContext& c)    { c.v[0].set_scalar_zero<double>(std::exp(c.v[0].f64_at(0))); }
void hle_math_log(CpuContext& c) { c.v[0].set_scalar_zero<double>(std::log(c.v[0].f64_at(0))); }
void hle_log10(CpuContext& c)  { c.v[0].set_scalar_zero<double>(std::log10(c.v[0].f64_at(0))); }
void hle_fmod(CpuContext& c)   { c.v[0].set_scalar_zero<double>(std::fmod(c.v[0].f64_at(0), c.v[1].f64_at(0))); }
void hle_modf(CpuContext& c)   {
    double ip = 0.0;
    const double frac = std::modf(c.v[0].f64_at(0), &ip);
    if (c.x[0]) mem_write<double>(c.x[0], ip);
    c.v[0].set_scalar_zero<double>(frac);
}

// qsort & bsearch with guest comparator callbacks
void hle_qsort(CpuContext& ctx) {
    const u64 base = ctx.x[0];
    const std::size_t nmemb = static_cast<std::size_t>(ctx.x[1]);
    const std::size_t size = static_cast<std::size_t>(ctx.x[2]);
    const u64 cmp_fn = ctx.x[3];
    if (nmemb <= 1 || size == 0) return;

    // Sort index array using stable_sort and permute guest elements cleanly
    std::vector<std::size_t> order(nmemb);
    for (std::size_t i = 0; i < nmemb; ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return invoke_guest_cmp(ctx, cmp_fn, base + a * size, base + b * size) < 0;
    });
    std::vector<u8> tmp(nmemb * size);
    for (std::size_t i = 0; i < nmemb; ++i) {
        std::memcpy(tmp.data() + i * size, g_mem_base + base + order[i] * size, size);
    }
    std::memcpy(g_mem_base + base, tmp.data(), nmemb * size);
}

void hle_bsearch(CpuContext& ctx) {
    const u64 key = ctx.x[0];
    const u64 base = ctx.x[1];
    const std::size_t nmemb = static_cast<std::size_t>(ctx.x[2]);
    const std::size_t size = static_cast<std::size_t>(ctx.x[3]);
    const u64 cmp_fn = ctx.x[4];
    std::size_t lo = 0, hi = nmemb;
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        const u64 elem = base + mid * size;
        const i32 c = invoke_guest_cmp(ctx, cmp_fn, key, elem);
        if (c == 0) { ctx.x[0] = elem; return; }
        if (c < 0) hi = mid;
        else lo = mid + 1;
    }
    ctx.x[0] = 0;
}

// Minimal C FILE* stdio wrappers (fallback for non-nn::fs file reads)
std::mutex g_file_mtx;
std::unordered_map<u64, FILE*> g_c_files;
u64 g_next_cfile_va = 0x07090000ULL;

void hle_fopen(CpuContext& ctx) {
    const std::string path = read_guest_cstr(ctx.x[0]);
    const std::string mode = read_guest_cstr(ctx.x[1]);
    hle_log("libc", "fopen(\"%s\", \"%s\")", path.c_str(), mode.c_str());
    FILE* f = std::fopen(path.c_str(), mode.c_str());
    if (!f) { ctx.x[0] = 0; return; }
    std::lock_guard<std::mutex> lk(g_file_mtx);
    const u64 h = g_next_cfile_va;
    g_next_cfile_va += 16;
    g_c_files[h] = f;
    ctx.x[0] = h;
}
void hle_fclose(CpuContext& ctx) {
    std::lock_guard<std::mutex> lk(g_file_mtx);
    auto it = g_c_files.find(ctx.x[0]);
    if (it != g_c_files.end()) { std::fclose(it->second); g_c_files.erase(it); }
    ctx.x[0] = 0;
}
void hle_fread(CpuContext& ctx) {
    FILE* f = nullptr;
    { std::lock_guard<std::mutex> lk(g_file_mtx); auto it = g_c_files.find(ctx.x[3]); if (it != g_c_files.end()) f = it->second; }
    ctx.x[0] = f ? std::fread(g_mem_base + ctx.x[0], static_cast<std::size_t>(ctx.x[1]), static_cast<std::size_t>(ctx.x[2]), f) : 0ULL;
}
void hle_fseek(CpuContext& ctx) {
    FILE* f = nullptr;
    { std::lock_guard<std::mutex> lk(g_file_mtx); auto it = g_c_files.find(ctx.x[0]); if (it != g_c_files.end()) f = it->second; }
    ctx.x[0] = f ? static_cast<u64>(static_cast<u32>(_fseeki64(f, static_cast<i64>(ctx.x[1]), static_cast<int>(ctx.x[2])))) : static_cast<u64>(-1LL);
}
void hle_ftell(CpuContext& ctx) {
    FILE* f = nullptr;
    { std::lock_guard<std::mutex> lk(g_file_mtx); auto it = g_c_files.find(ctx.x[0]); if (it != g_c_files.end()) f = it->second; }
    ctx.x[0] = f ? static_cast<u64>(_ftelli64(f)) : static_cast<u64>(-1LL);
}

// C++ Runtime / ABI / libc++
// Returns 1 to the one thread that must run the constructor; the others wait until it is done and get 0.
void hle_cxa_guard_acquire(CpuContext& ctx) {
    const u64 guard = ctx.x[0];
    const auto self = std::this_thread::get_id();
    std::unique_lock<std::mutex> lk(g_cxa_guard_mtx);
    while (true) {
        if (mem_read<u8>(guard) != 0) {
            ctx.x[0] = 0;
            return;
        }
        const auto [it, inserted] = g_cxa_guards_running.try_emplace(guard, self);
        if (inserted) break;
        if (it->second == self) {
            std::fprintf(stderr, "[b2_hle] ERROR: recursive static initialization (guard=0x%llx, lr=0x%llx)\n",
                         static_cast<unsigned long long>(guard), static_cast<unsigned long long>(ctx.lr()));
            break;
        }
        g_cxa_guard_cv.wait(lk);
    }
    ctx.x[0] = 1;
}
void hle_cxa_guard_release(CpuContext& ctx) {
    {
        std::lock_guard<std::mutex> lk(g_cxa_guard_mtx);
        // Guest code tests this byte with LDARB, without taking the lock
        std::atomic_ref<u8>(*(g_mem_base + ctx.x[0])).store(1u, std::memory_order_release);
        g_cxa_guards_running.erase(ctx.x[0]);
    }
    g_cxa_guard_cv.notify_all();
}
void hle_noop(CpuContext&) {}

void hle_shared_add(CpuContext& ctx) {
    const u64 self = ctx.x[0];
    std::atomic_ref<i64> owners(*reinterpret_cast<i64*>(g_mem_base + self + 8));
    owners.fetch_add(1, std::memory_order_relaxed);
}
void hle_shared_release(CpuContext& ctx) {
    const u64 self = ctx.x[0];
    std::atomic_ref<i64> owners(*reinterpret_cast<i64*>(g_mem_base + self + 8));
    if (owners.fetch_sub(1, std::memory_order_acq_rel) == 0) {
        // Call virtual __on_zero_shared (vtable slot 2)
        const u64 vtbl = mem_read<u64>(self);
        const u64 on_zero = mem_read<u64>(vtbl + 16);
        CpuContext cb{};
        cb.x[0] = self;
        cb.sp() = (ctx.sp() - 0x100) & ~0xFULL;
        dispatch_indirect(cb, on_zero);
        // Release weak count
        std::atomic_ref<i64> weak(*reinterpret_cast<i64*>(g_mem_base + self + 16));
        if (weak.fetch_sub(1, std::memory_order_acq_rel) == 0) {
            const u64 on_zero_weak = mem_read<u64>(vtbl + 32);
            cb.x[0] = self;
            dispatch_indirect(cb, on_zero_weak);
        }
        ctx.x[0] = 1;
        return;
    }
    ctx.x[0] = 0;
}
void hle_shared_get_deleter(CpuContext& ctx) { ctx.x[0] = 0; }

void hle_libcxx_sort_i32(CpuContext& ctx) {
    i32* first = reinterpret_cast<i32*>(g_mem_base + ctx.x[0]);
    i32* last  = reinterpret_cast<i32*>(g_mem_base + ctx.x[1]);
    std::sort(first, last);
}
void hle_libcxx_sort_i64(CpuContext& ctx) {
    i64* first = reinterpret_cast<i64*>(g_mem_base + ctx.x[0]);
    i64* last  = reinterpret_cast<i64*>(g_mem_base + ctx.x[1]);
    std::sort(first, last);
}

void hle_libcxx_string_assign(CpuContext& ctx) {
    const u64 self = ctx.x[0];
    const u64 src = ctx.x[1];
    const u64 n = ctx.x[2];
    const u8 tag = mem_read<u8>(self);
    const bool is_long = (tag & 1u) != 0;
    if (n < 23 && !is_long) {
        mem_write<u8>(self, static_cast<u8>(n << 1));
        if (n > 0) std::memcpy(g_mem_base + self + 1, g_mem_base + src, static_cast<std::size_t>(n));
        mem_write<u8>(self + 1 + n, 0);
    } else {
        u64 cap = is_long ? (mem_read<u64>(self) & ~1ULL) : 0ULL;
        u64 buf = is_long ? mem_read<u64>(self + 16) : 0ULL;
        if (n + 1 > cap) {
            const u64 new_cap = ((n + 16) & ~15ULL);
            CpuContext mc{};
            mc.x[0] = new_cap;
            mc.sp() = (ctx.sp() - 0x200) & ~0xFULL;
            dispatch_indirect(mc, g_image_base + 0x11fc504ULL);  // malloc
            if (is_long && buf) {
                CpuContext fc{};
                fc.x[0] = buf;
                fc.sp() = mc.sp();
                dispatch_indirect(fc, g_image_base + 0x11fc55cULL);  // free
            }
            buf = mc.x[0];
            cap = new_cap;
            mem_write<u64>(self, cap | 1ULL);
            mem_write<u64>(self + 16, buf);
        }
        mem_write<u64>(self + 8, n);
        if (n > 0) std::memcpy(g_mem_base + buf, g_mem_base + src, static_cast<std::size_t>(n));
        mem_write<u8>(buf + n, 0);
    }
    ctx.x[0] = self;
}

void hle_libcxx_string_dtor(CpuContext& ctx) {
    const u64 self = ctx.x[0];
    if ((mem_read<u8>(self) & 1u) != 0) {
        const u64 buf = mem_read<u64>(self + 16);
        if (buf) {
            CpuContext fc{};
            fc.x[0] = buf;
            fc.sp() = (ctx.sp() - 0x200) & ~0xFULL;
            dispatch_indirect(fc, g_image_base + 0x11fc55cULL);  // free
        }
        mem_write<u64>(self, 0);
        mem_write<u64>(self + 8, 0);
        mem_write<u64>(self + 16, 0);
    }
}

void hle_abort(CpuContext& ctx) {
    hle_error("FATAL", "Guest called abort() (lr=0x%llx)", static_cast<unsigned long long>(ctx.lr()));
    std::exit(100);
}
void hle_assert_fail(CpuContext& ctx) {
    const std::string expr = read_guest_cstr(ctx.x[0]);
    const std::string file = read_guest_cstr(ctx.x[1]);
    hle_error("FATAL", "__assert_fail(\"%s\", \"%s\", %u)", expr.c_str(), file.c_str(), static_cast<unsigned>(ctx.x[2]));
    std::exit(101);
}

}  // namespace

void register_all_libc() {
    register_import("memcpy", &hle_memcpy);
    register_import("memmove", &hle_memmove);
    register_import("memset", &hle_memset);
    register_import("memcmp", &hle_memcmp);
    register_import("memchr", &hle_memchr);
    register_import("strlen", &hle_strlen);
    register_import("strnlen", &hle_strnlen);
    register_import("strcmp", &hle_strcmp);
    register_import("strncmp", &hle_strncmp);
    register_import("strcasecmp", &hle_strcasecmp);
    register_import("strncasecmp", &hle_strncasecmp);
    register_import("strcpy", &hle_strcpy);
    register_import("strncpy", &hle_strncpy);
    register_import("strcat", &hle_strcat);
    register_import("strncat", &hle_strncat);
    register_import("strchr", &hle_strchr);
    register_import("strrchr", &hle_strrchr);
    register_import("strstr", &hle_strstr);
    register_import("strcspn", &hle_strcspn);
    register_import("strpbrk", &hle_strpbrk);
    register_import("strtok", &hle_strtok);
    register_import("strdup", &hle_strdup);
    register_import("wcslen", &hle_wcslen);
    register_import("wcscmp", &hle_wcscmp);
    register_import("wcscpy", &hle_wcscpy);
    register_import("wcsrtombs", &hle_wcsrtombs);

    register_import("snprintf", &hle_snprintf);
    register_import("sprintf", &hle_sprintf);
    register_import("vsnprintf", &hle_vsnprintf);
    register_import("vsprintf", &hle_vsprintf);
    register_import("printf", &hle_printf);
    register_import("fprintf", &hle_fprintf);
    register_import("puts", &hle_puts);
    register_import("swprintf", &hle_swprintf);
    register_import("sscanf", &hle_sscanf);

    register_import("atoi", &hle_atoi);
    register_import("atol", &hle_atol);
    register_import("atof", &hle_atof);
    register_import("strtol", &hle_strtol);
    register_import("strtoul", &hle_strtoul);
    register_import("strtoull", &hle_strtoul);
    register_import("strtod", &hle_strtod);
    register_import("tolower", &hle_tolower);
    register_import("toupper", &hle_toupper);
    register_import("isspace", &hle_isspace);
    register_import("isprint", &hle_isprint);
    register_import("isxdigit", &hle_isxdigit);
    register_import("isalnum", &hle_isalnum);
    register_import("abs", &hle_abs);
    register_import("div", &hle_div);
    register_import("rand", &hle_rand);
    register_import("__errno_location", &hle_errno_location);
    register_import("getenv", &hle_getenv);
    register_import("time", &hle_time);
    register_import("gmtime", &hle_gmtime);
    register_import("strerror", &hle_strerror);

    register_import("sinf", &hle_sinf);
    register_import("cosf", &hle_cosf);
    register_import("tanf", &hle_tanf);
    register_import("asinf", &hle_asinf);
    register_import("acosf", &hle_acosf);
    register_import("atanf", &hle_atanf);
    register_import("atan2f", &hle_atan2f);
    register_import("sqrtf", &hle_sqrtf);
    register_import("powf", &hle_powf);
    register_import("expf", &hle_expf);
    register_import("exp2f", &hle_exp2f);
    register_import("logf", &hle_logf);
    register_import("log10f", &hle_log10f);
    register_import("fmodf", &hle_fmodf);
    register_import("modff", &hle_modff);
    register_import("sin", &hle_sin);
    register_import("cos", &hle_cos);
    register_import("tan", &hle_tan);
    register_import("atan2", &hle_atan2);
    register_import("sqrt", &hle_sqrt);
    register_import("pow", &hle_pow);
    register_import("exp", &hle_exp);
    register_import("log", &hle_math_log);
    register_import("log10", &hle_log10);
    register_import("fmod", &hle_fmod);
    register_import("modf", &hle_modf);

    register_import("qsort", &hle_qsort);
    register_import("bsearch", &hle_bsearch);
    register_import("fopen", &hle_fopen);
    register_import("fclose", &hle_fclose);
    register_import("fread", &hle_fread);
    register_import("fseek", &hle_fseek);
    register_import("ftell", &hle_ftell);

    register_import("__cxa_guard_acquire", &hle_cxa_guard_acquire);
    register_import("__cxa_guard_release", &hle_cxa_guard_release);
    register_import("__nnmusl_init_dso", &hle_noop);
    register_import("__nnmusl_fini_dso", &hle_noop);
    register_import("__nnDetailNintendoSdkNsoFile", &hle_noop);
    register_import("_ZNSt3__119__shared_weak_count12__add_sharedEv", &hle_shared_add);
    register_import("_ZNSt3__119__shared_weak_count16__release_sharedEv", &hle_shared_release);
    register_import("_ZNSt3__119__shared_weak_countD2Ev", &hle_noop);
    register_import("_ZNKSt3__119__shared_weak_count13__get_deleterERKSt9type_info", &hle_shared_get_deleter);
    register_import("_ZNSt3__16__sortIRNS_6__lessIiiEEPiEEvT0_S5_T_", &hle_libcxx_sort_i32);
    register_import("_ZNSt3__16__sortIRNS_6__lessIllEEPlEEvT0_S5_T_", &hle_libcxx_sort_i64);
    register_import("_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6assignEPKcm", &hle_libcxx_string_assign);
    register_import("_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev", &hle_libcxx_string_dtor);
    register_import("abort", &hle_abort);
    register_import("__assert_fail", &hle_assert_fail);
}

}  // namespace b2::hle
