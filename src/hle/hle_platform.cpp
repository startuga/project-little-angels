#include "hle/hle_registry.hpp"

#include "platform/host_audio.hpp"
#include "platform/host_input.hpp"
#include "runtime/game_clock.hpp"
#include "runtime/game_options.hpp"
#include "runtime/image_loader.hpp"
#include "runtime/memory.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace b2::hle {

namespace {

using namespace b2::rt;

// =============================================================================
// nn::oe & nn::settings
// =============================================================================

void hle_oe_init(CpuContext&) { hle_log("nn::oe", "Initialize()"); }
std::string g_system_language = "en-US";

void hle_oe_get_desired_lang(CpuContext& ctx) {
    // Packed into 64-bit nn::settings::LanguageCode, padded with zeros
    u64 code = 0;
    std::memcpy(&code, g_system_language.data(), std::min<std::size_t>(g_system_language.size(), 8));
    ctx.x[0] = code;
}
void hle_oe_get_focus_state(CpuContext& ctx) { ctx.x[0] = 1; /* FocusState_InFocus */ }
void hle_oe_try_pop_notif(CpuContext& ctx) { ctx.x[0] = 0; /* false */ }
void hle_oe_noop(CpuContext&) {}
void hle_settings_make_lang(CpuContext& ctx) {
    // Map nn::settings::Language enum -> LanguageCode ("ja", "en-US", "fr", "de", "it", "es", ...)
    static constexpr const char* kLangs[] = {
        "ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl", "pt", "ru", "zh-TW",
        "en-GB", "fr-CA", "es-419", "zh-Hans", "zh-Hant"
    };
    const u32 idx = static_cast<u32>(ctx.x[0]);
    const char* s = (idx < sizeof(kLangs) / sizeof(kLangs[0])) ? kLangs[idx] : "en-US";
    u64 code = 0;
    std::memcpy(&code, s, std::min<std::size_t>(std::strlen(s), 8));
    ctx.x[0] = code;
}
void hle_settings_lang_eq(CpuContext& ctx) {
    ctx.x[0] = (mem_read<u64>(ctx.x[0]) == mem_read<u64>(ctx.x[1])) ? 1 : 0;
}

// =============================================================================
// nn::account
// =============================================================================

constexpr u64 kFakeUidLo = 0x1234567890ABCDEFULL;
constexpr u64 kFakeUidHi = 0x0000000000000001ULL;

void hle_acc_init(CpuContext&) { hle_log("nn::account", "Initialize()"); }
void hle_acc_open_preselected(CpuContext& ctx) {
    if (ctx.x[0]) {
        mem_write<u64>(ctx.x[0] + 0, kFakeUidLo);
        mem_write<u64>(ctx.x[0] + 8, kFakeUidHi);
    }
    hle_log("nn::account", "OpenPreselectedUser -> OK");
    ctx.x[0] = 0;
}
void hle_acc_get_uid(CpuContext& ctx) {
    if (ctx.x[0]) {
        mem_write<u64>(ctx.x[0] + 0, kFakeUidLo);
        mem_write<u64>(ctx.x[0] + 8, kFakeUidHi);
    }
    ctx.x[0] = 0;
}
void hle_acc_get_nickname(CpuContext& ctx) {
    if (ctx.x[0]) {
        std::memset(g_mem_base + ctx.x[0], 0, 33);
        std::strcpy(reinterpret_cast<char*>(g_mem_base + ctx.x[0]), "Bayonetta");
    }
    ctx.x[0] = 0;
}
void hle_acc_list_all(CpuContext& ctx) {
    if (ctx.x[0]) mem_write<i32>(ctx.x[0], 1);
    if (ctx.x[1] && ctx.x[2] >= 1) {
        mem_write<u64>(ctx.x[1] + 0, kFakeUidLo);
        mem_write<u64>(ctx.x[1] + 8, kFakeUidHi);
    }
    ctx.x[0] = 0;
}
void hle_acc_user_exists(CpuContext& ctx) {
    if (ctx.x[0]) mem_write<u8>(ctx.x[0], 1);
    ctx.x[0] = 0;
}
void hle_acc_nsa_avail(CpuContext& ctx) {
    if (ctx.x[0]) mem_write<u8>(ctx.x[0], 0);
    ctx.x[0] = 0;
}
void hle_acc_fail_offline(CpuContext& ctx) { ctx.x[0] = 0x2007Cu; /* Account NSA unavailable offline */ }
void hle_acc_async_has_done(CpuContext& ctx) { if (ctx.x[1]) mem_write<u8>(ctx.x[1], 1); ctx.x[0] = 0; }
void hle_acc_noop_ok(CpuContext& ctx) { ctx.x[0] = 0; }

// =============================================================================
// nn::time
// =============================================================================

void hle_time_init(CpuContext& ctx) { hle_log("nn::time", "Initialize()"); ctx.x[0] = 0; }
void hle_time_fini(CpuContext& ctx) { ctx.x[0] = 0; }
void hle_time_get_current(CpuContext& ctx) {
    if (ctx.x[0]) mem_write<i64>(ctx.x[0], static_cast<i64>(std::time(nullptr)));
    ctx.x[0] = 0;
}
void hle_time_to_calendar(CpuContext& ctx) {
    const u64 cal_va = ctx.x[0];
    const u64 add_va = ctx.x[1];
    const std::time_t tt = static_cast<std::time_t>(mem_read<i64>(ctx.x[2]));
    std::tm tm_v{};
    localtime_s(&tm_v, &tt);
    if (cal_va) {
        mem_write<i32>(cal_va + 0, tm_v.tm_year + 1900);
        mem_write<i8>(cal_va + 4, static_cast<i8>(tm_v.tm_mon + 1));
        mem_write<i8>(cal_va + 5, static_cast<i8>(tm_v.tm_mday));
        mem_write<i8>(cal_va + 6, static_cast<i8>(tm_v.tm_hour));
        mem_write<i8>(cal_va + 7, static_cast<i8>(tm_v.tm_min));
        mem_write<i8>(cal_va + 8, static_cast<i8>(tm_v.tm_sec));
    }
    if (add_va) std::memset(g_mem_base + add_va, 0, 24);
    ctx.x[0] = 0;
}

// =============================================================================
// nn::vi (Display / Layer / NativeWindow)
// =============================================================================

void hle_vi_init(CpuContext&) { hle_log("nn::vi", "Initialize()"); }
void hle_vi_fini(CpuContext&) {}
void hle_vi_open_display(CpuContext& ctx) {
    if (ctx.x[0]) mem_write<u64>(ctx.x[0], 0x07060000ULL);
    hle_log("nn::vi", "OpenDefaultDisplay -> 0x07060000");
    ctx.x[0] = 0;
}
void hle_vi_create_layer(CpuContext& ctx) {
    if (ctx.x[0]) mem_write<u64>(ctx.x[0], 0x07060100ULL);
    hle_log("nn::vi", "CreateLayer -> 0x07060100");
    ctx.x[0] = 0;
}
void hle_vi_get_native_window(CpuContext& ctx) {
    if (ctx.x[0]) mem_write<u64>(ctx.x[0], 0x07060200ULL);
    hle_log("nn::vi", "GetNativeWindow -> 0x07060200");
    ctx.x[0] = 0;
}
void hle_vi_noop_ok(CpuContext& ctx) { ctx.x[0] = 0; }

// =============================================================================
// nn::hid (Phase 4: SDL3 Keyboard/Mouse [Bayonetta PC layout] + Gamepad + Rumble)
// =============================================================================

void hle_hid_init_npad(CpuContext&) { hle_log("nn::hid", "InitializeNpad()"); }

void hle_hid_get_style_set(CpuContext& ctx) {
    // x0 = const NpadIdType& id (0x00 = No1, 0x01..0x07 = No2..No8, 0x20 = Handheld)
    const u32 id = ctx.x[0] ? mem_read<u32>(ctx.x[0]) : 0u;
    if (id == 0u) {
        ctx.x[0] = 1u;  // NpadStyleFullKey (Pro Controller Player 1)
    } else {
        ctx.x[0] = 0u;  // Disconnected
    }
}

void hle_hid_get_npad_state(CpuContext& ctx) {
    // x0 = NpadFullKeyState* or NpadHandheldState*
    // x1 = const NpadIdType& id
    // Layout (0x28 bytes):
    //   +0x00: i64 samplingNumber
    //   +0x08: u64 buttons
    //   +0x10: i32 analogStickL.x, +0x14: analogStickL.y
    //   +0x18: i32 analogStickR.x, +0x1C: analogStickR.y
    //   +0x20: u32 attributes (bit 0 = IsConnected, bit 1 = IsWired)
    const u64 st = ctx.x[0];
    if (!st) return;
    const u32 id = ctx.x[1] ? mem_read<u32>(ctx.x[1]) : 0u;
    std::memset(g_mem_base + st, 0, 0x28);
    if (id != 0u && id != 0x20u) return;

    if (g_image_base != 0) b2::platform::input_set_menu(b2::rt::menu_waiting());
    const auto snap = id == 0u ? b2::platform::input_take_npad_snapshot() : b2::platform::input_get_npad_snapshot();
    if (id == 0u) b2::rt::g_mouse_turn = {snap.mouse_yaw, snap.mouse_pitch, snap.mouse_on_stick};
    mem_write<i64>(st + 0x00, snap.sampling_number);
    mem_write<u64>(st + 0x08, snap.buttons);
    mem_write<i32>(st + 0x10, snap.stick_lx);
    mem_write<i32>(st + 0x14, snap.stick_ly);
    mem_write<i32>(st + 0x18, snap.stick_rx);
    mem_write<i32>(st + 0x1C, snap.stick_ry);
    mem_write<u32>(st + 0x20, snap.attributes | 2u);  // IsConnected | IsWired
}

void hle_hid_get_touch(CpuContext& ctx) {
    // x0 = TouchScreenState<1>* out, x1 = int count. State (0x38 bytes): +0x00 i64 samplingNumber, +0x08 i32 touch count.
    // The game ignores the return value and reads the state from its stack, so leaving it unwritten makes stack
    // garbage look like a finger: the touch "back" arrow shows up and cutscenes open the Pause Menu.
    const u64 out = ctx.x[0];
    const i32 max_states = static_cast<i32>(ctx.x[1]);
    if (!out || max_states < 1) {
        ctx.x[0] = 0;
        return;
    }
    std::memset(g_mem_base + out, 0, 0x38);
    mem_write<i64>(out, b2::platform::input_get_npad_snapshot().sampling_number);
    ctx.x[0] = 1;
}

void hle_hid_get_six_axis(CpuContext& ctx) {
    // x0 = SixAxisSensorState* out (0x60 bytes). All zero = sensor not connected (attributes at +0x58, bit 0).
    if (ctx.x[0]) std::memset(g_mem_base + ctx.x[0], 0, 0x60);
}

void hle_hid_get_kbd(CpuContext& ctx) {
    const u64 st = ctx.x[0];
    if (!st) return;
    std::memset(g_mem_base + st, 0, 0x38);
    const auto snap = b2::platform::input_get_npad_snapshot();
    u64 bits[4]{};
    b2::platform::input_get_keyboard_bitmap(bits);
    mem_write<i64>(st + 0x00, snap.sampling_number);
    mem_write<u64>(st + 0x10, bits[0]);
    mem_write<u64>(st + 0x18, bits[1]);
    mem_write<u64>(st + 0x20, bits[2]);
    mem_write<u64>(st + 0x28, bits[3]);
}

void hle_hid_get_vib_handles(CpuContext& ctx) {
    // x0 = VibrationDeviceHandle* out, x1 = int count, x2 = const NpadIdType& id, x3 = styleSet
    const u32 id = ctx.x[2] ? mem_read<u32>(ctx.x[2]) : 0u;
    if (ctx.x[0] && ctx.x[1] >= 1 && id == 0u) {
        mem_write<u32>(ctx.x[0], 1u);
        ctx.x[0] = 1;
        return;
    }
    ctx.x[0] = 0;
}

void hle_hid_get_vib_info(CpuContext& ctx) {
    if (ctx.x[0]) {
        mem_write<u32>(ctx.x[0] + 0, 1u);  // VibrationDeviceType_LinearResonantActuator
        mem_write<u32>(ctx.x[0] + 4, 0u);  // Position_None
    }
}

void hle_hid_send_vib(CpuContext& ctx) {
    // x1 = const VibrationValue& { float ampLow, float freqLow, float ampHigh, float freqHigh }
    if (!ctx.x[1]) return;
    const float amp_lo = mem_read<float>(ctx.x[1] + 0x00);
    const float amp_hi = mem_read<float>(ctx.x[1] + 0x08);
    b2::platform::input_set_rumble(amp_lo, amp_hi);
}

void hle_hid_get_handles(CpuContext& ctx) { ctx.x[0] = 0; }
void hle_hid_noop(CpuContext&) {}

// =============================================================================
// nn::audio (Phase 4: Real SDL3 48 kHz S16LE AudioOut Streaming!)
// =============================================================================

struct GuestAudioOut {
    std::mutex mtx;  // Guards everything here, the SDL stream included
    std::atomic<bool> started{false};
    bool pump_running = false;
    bool held = false;  // Together with the time of the game
    u64 event_va = 0;
    u32 sample_rate = 48000;
    u32 channels = 2;
    std::deque<u64> pending_bufs;
    std::deque<u64> released_bufs;
    b2::platform::HostAudioOut host;
    u64 pcm_buffers_played = 0;
    u64 underruns = 0;
    std::chrono::steady_clock::time_point silent_until{};  // Without a sound output: when the last buffer would end
    u64 va = 0;
};
std::mutex g_aud_mtx;
std::unordered_map<u64, GuestAudioOut*> g_audio_outs;

GuestAudioOut* get_audio_out(u64 va) {
    std::lock_guard<std::mutex> lk(g_aud_mtx);
    auto*& p = g_audio_outs[va];
    if (!p) p = new GuestAudioOut();
    return p;
}

void audio_out_signal_event(u64 event_va, bool signal) {
    if (!event_va) return;
    const char* sym = signal ? "_ZN2nn2os11SignalEventEPNS0_9EventTypeE"
                             : "_ZN2nn2os10ClearEventEPNS0_9EventTypeE";
    if (auto fn = find_import(sym)) {
        CpuContext sc{};
        sc.x[0] = event_va;
        fn(sc);
    }
}

// Plays the next guest buffer, if there is room for it, and returns how long to wait before the next try. It holds the
// lock for the whole buffer: once CloseAudioOut returns, nothing here touches the SDL stream or the game's event.
std::chrono::microseconds audio_out_pump(GuestAudioOut& ao) {
    using namespace std::chrono_literals;
    std::unique_lock<std::mutex> lk(ao.mtx);
    if (!ao.started.load(std::memory_order_relaxed)) return 4ms;
    ao.host.follow_volume();
    if (ao.held != game_time_held()) {
        ao.held = !ao.held;
        ao.host.set_started(!ao.held);
    }
    // The game times its sound, and its videos, by these buffers: with nothing to play them, the clock gives the pace
    const auto now = std::chrono::steady_clock::now();
    if (ao.held) {
        ao.silent_until = std::max(ao.silent_until, now);
        return 2ms;
    }
    const u32 bytes_per_sec = std::max(1u, ao.sample_rate * ao.channels * 2u);
    // Keep ~45ms audio cushion in SDL3 stream for smooth, crackle-free playback
    const int max_queued = static_cast<int>((bytes_per_sec * 45ULL) / 1000ULL);
    const bool silent = !ao.host.has_output();
    const int queued = silent ? 0 : ao.host.queued_bytes();
    if (queued > max_queued || ao.pending_bufs.empty()) return 2ms;
    if (silent && now < ao.silent_until) {
        return std::min<std::chrono::microseconds>(std::chrono::ceil<std::chrono::microseconds>(ao.silent_until - now), 20ms);
    }

    const u64 buf_va = ao.pending_bufs.front();
    ao.pending_bufs.pop_front();
    const u64 data_ptr = mem_read<u64>(buf_va + 0x08);
    const u64 data_sz = mem_read<u64>(buf_va + 0x18);
    if (!silent && ao.pcm_buffers_played > 8 && queued == 0) ++ao.underruns;
    bool report = false;
    if (data_ptr >= 0x10000ULL && data_sz > 0 && data_ptr + data_sz <= g_mem_size) {
        ao.host.submit_pcm_s16(g_mem_base + data_ptr, static_cast<std::size_t>(data_sz));
        if (now - ao.silent_until > 50ms) ao.silent_until = now;  // A short delay is made up for, like the cushion does
        ao.silent_until += std::chrono::microseconds(data_sz * 1000000ULL / bytes_per_sec);
        ++ao.pcm_buffers_played;
        report = ao.pcm_buffers_played == 1 || (ao.pcm_buffers_played % 100) == 0;
    }
    // The event mirrors "released_bufs is not empty", so both change under the same lock.
    ao.released_bufs.push_back(buf_va);
    audio_out_signal_event(ao.event_va, true);
    if (report) {
        const u64 va = ao.va, played = ao.pcm_buffers_played, underruns = ao.underruns;
        const int now_queued = ao.host.queued_bytes();
        lk.unlock();
        hle_log("b2_audio", "out=0x%llx played=%llu sz=%llu queued=%dB underruns=%llu",
                static_cast<unsigned long long>(va), static_cast<unsigned long long>(played),
                static_cast<unsigned long long>(data_sz), now_queued, static_cast<unsigned long long>(underruns));
    }
    return 2ms;
}

void hle_aud_init_param(CpuContext& ctx) {
    if (ctx.x[0]) {
        mem_write<i32>(ctx.x[0] + 0, 48000);
        mem_write<u16>(ctx.x[0] + 4, 2);
    }
}
void hle_aud_open_default(CpuContext& ctx) {
    auto* ao = get_audio_out(ctx.x[0]);
    u32 rate = 48000;
    u32 ch = 2;
    if (ctx.x[2]) {
        const i32 req_rate = mem_read<i32>(ctx.x[2] + 0);
        const u16 req_ch = mem_read<u16>(ctx.x[2] + 4);
        if (req_rate >= 8000 && req_rate <= 96000) rate = static_cast<u32>(req_rate);
        if (req_ch >= 1 && req_ch <= 6) ch = static_cast<u32>(req_ch);
    }
    // The game asks for 6 and then for how many it got, and mixes for those: its table goes from mono to 7.1. The movie
    // player has an output of its own, kept in the memory of the program and not in the heap, that only takes 2 or 6.
    if (ch == 6) {
        const u32 wanted = b2::platform::channels_to_mix();
        if (ctx.x[0] >= b2::rt::kHeapBase) ch = wanted;
        else if (wanted <= 2) ch = 2;
    }
    std::lock_guard<std::mutex> lk(ao->mtx);
    ao->va = ctx.x[0];
    ao->event_va = ctx.x[1];
    ao->sample_rate = rate;
    ao->channels = ch;
    ao->host.open(rate, ch);
    std::fprintf(stderr, "[b2_audio] OpenDefaultAudioOut(out=0x%llx, event=0x%llx, %u Hz, %u ch)\n",
                 static_cast<unsigned long long>(ctx.x[0]), static_cast<unsigned long long>(ctx.x[1]),
                 rate, ch);
    std::fflush(stderr);
    if (!ao->pump_running) {
        ao->pump_running = true;
        std::thread([ao] {
            for (;;) std::this_thread::sleep_for(audio_out_pump(*ao));
        }).detach();
    }
    ctx.x[0] = 0;
}
void hle_aud_start(CpuContext& ctx) {
    auto* ao = get_audio_out(ctx.x[0]);
    {
        std::lock_guard<std::mutex> lk(ao->mtx);
        ao->started.store(true);
        ao->host.set_started(!ao->held);
    }
    hle_log("nn::audio", "StartAudioOut(out=0x%llx)", static_cast<unsigned long long>(ctx.x[0]));
    ctx.x[0] = 0;
}
void hle_aud_stop(CpuContext& ctx) {
    auto* ao = get_audio_out(ctx.x[0]);
    {
        std::lock_guard<std::mutex> lk(ao->mtx);
        ao->started.store(false);
        ao->host.set_started(false);
    }
    std::fprintf(stderr, "[b2_audio] StopAudioOut(out=0x%llx)\n", static_cast<unsigned long long>(ctx.x[0]));
    ctx.x[0] = 0;
}
void hle_aud_close(CpuContext& ctx) {
    auto* ao = get_audio_out(ctx.x[0]);
    {
        std::lock_guard<std::mutex> lk(ao->mtx);
        ao->started.store(false);
        ao->host.close();
        ao->event_va = 0;  // The game may free its event and buffers now
        ao->pending_bufs.clear();
        ao->released_bufs.clear();
        ao->silent_until = {};
    }
    std::fprintf(stderr, "[b2_audio] CloseAudioOut(out=0x%llx)\n", static_cast<unsigned long long>(ctx.x[0]));
}
void hle_aud_get_state(CpuContext& ctx) { ctx.x[0] = get_audio_out(ctx.x[0])->started.load() ? 0 : 1; /* 0=Started,1=Stopped */ }
void hle_aud_get_rate(CpuContext& ctx) { ctx.x[0] = get_audio_out(ctx.x[0])->sample_rate; }
void hle_aud_get_ch(CpuContext& ctx) { ctx.x[0] = get_audio_out(ctx.x[0])->channels; }
void hle_aud_get_fmt(CpuContext& ctx) { ctx.x[0] = 2; /* SampleFormat_PcmInt16 */ }
void hle_aud_get_name(CpuContext& ctx) {
    static u64 name_va = 0;
    if (!name_va) {
        name_va = 0x07068000ULL;
        std::strcpy(reinterpret_cast<char*>(g_mem_base + name_va), "DeviceOut");
    }
    ctx.x[0] = name_va;
}
void hle_aud_set_buf_info(CpuContext& ctx) {
    // Store data ptr & size directly inside AudioOutBuffer guest struct (offsets +0x08, +0x10, +0x18)
    const u64 buf_va = ctx.x[0];
    mem_write<u64>(buf_va + 0x08, ctx.x[1]);  // buffer ptr
    mem_write<u64>(buf_va + 0x10, ctx.x[2]);  // buffer size
    mem_write<u64>(buf_va + 0x18, ctx.x[3]);  // data size
}
void hle_aud_get_buf_ptr(CpuContext& ctx)  { ctx.x[0] = mem_read<u64>(ctx.x[0] + 0x08); }
void hle_aud_get_buf_size(CpuContext& ctx) { ctx.x[0] = mem_read<u64>(ctx.x[0] + 0x18); }
void hle_aud_append_buf(CpuContext& ctx) {
    auto* ao = get_audio_out(ctx.x[0]);
    {
        std::lock_guard<std::mutex> lk(ao->mtx);
        ao->pending_bufs.push_back(ctx.x[1]);
    }
    ctx.x[0] = 1;  // true
}
void hle_aud_get_released_buf(CpuContext& ctx) {
    auto* ao = get_audio_out(ctx.x[0]);
    u64 b = 0;
    {
        std::lock_guard<std::mutex> lk(ao->mtx);
        if (!ao->released_bufs.empty()) {
            b = ao->released_bufs.front();
            ao->released_bufs.pop_front();
        }
        if (ao->released_bufs.empty()) audio_out_signal_event(ao->event_va, false);
    }
    ctx.x[0] = b;
}
void hle_aud_list_devices(CpuContext& ctx) {
    if (ctx.x[0] && ctx.x[1] >= 1) {
        std::memset(g_mem_base + ctx.x[0], 0, 256);
        std::strcpy(reinterpret_cast<char*>(g_mem_base + ctx.x[0]), "AudioTvOutput");
        ctx.x[0] = 1;
        return;
    }
    ctx.x[0] = 0;
}
void hle_aud_set_vol(CpuContext& ctx) {
    const float vol = ctx.v[0].f32_at(0);
    hle_log("nn::audio", "SetAudioDeviceOutputVolume(vol=%.4f)", static_cast<double>(vol));
    std::lock_guard<std::mutex> lk(g_aud_mtx);
    for (auto& [_, ao] : g_audio_outs) {
        std::lock_guard<std::mutex> out_lk(ao->mtx);
        ao->host.set_volume(vol);
    }
}

// =============================================================================
// nn::pl (SharedFont), nn::fontll (ScalableFontEngine), nn::err, nn::codec
// =============================================================================

void hle_pl_load_state(CpuContext& ctx) { ctx.x[0] = 1; /* LoadState_Loaded */ }
void hle_pl_font_addr(CpuContext& ctx)  { ctx.x[0] = 0x07050000ULL; /* zeroed dummy font page */ }
void hle_pl_font_size(CpuContext& ctx)  { ctx.x[0] = 0x1000u; }

void hle_fontll_ret0(CpuContext& ctx) { ctx.x[0] = 0; }
void hle_fontll_ret1(CpuContext& ctx) { ctx.x[0] = 1; }
void hle_fontll_noop(CpuContext&) {}
void hle_fontll_init(CpuContext& ctx) {
    // Store work buffer ptr at self+0
    if (ctx.x[0]) mem_write<u64>(ctx.x[0], ctx.x[1]);
    ctx.x[0] = 0;
}
void hle_fontll_get_workbuf(CpuContext& ctx) {
    ctx.x[0] = ctx.x[0] ? mem_read<u64>(ctx.x[0]) : 0ULL;
}
void hle_fontll_get_metrics(CpuContext& ctx) {
    if (ctx.x[1]) std::memset(g_mem_base + ctx.x[1], 0, 32);
    ctx.x[0] = 0;
}
void hle_fontll_acquire_glyph(CpuContext& ctx) {
    // Return pointer to a clean empty 32-byte GlyphMap struct in HLE globals
    static u64 glyph_va = 0x07069000ULL;
    std::memset(g_mem_base + glyph_va, 0, 64);
    mem_write<u16>(glyph_va + 8, 1);   // width=1
    mem_write<u16>(glyph_va + 10, 1);  // height=1
    ctx.x[0] = glyph_va;
}

void hle_err_show(CpuContext& ctx) {
    hle_log("nn::err", "ShowError(0x%llx)", static_cast<unsigned long long>(ctx.x[0]));
}
void hle_err_invalid_code(CpuContext& ctx) { ctx.x[0] = 0; }
void hle_err_is_valid(CpuContext& ctx) { ctx.x[0] = 0; }

void hle_codec_opus_ctor(CpuContext&) { hle_log("nn::codec", "HardwareOpusDecoder::ctor()"); }

}  // namespace

void set_system_language(const std::string& code) { g_system_language = code; }

void register_all_platform() {
    register_import("_ZN2nn2oe10InitializeEv", &hle_oe_init);
    register_import("_ZN2nn2oe18GetDesiredLanguageEv", &hle_oe_get_desired_lang);
    register_import("_ZN2nn2oe20GetCurrentFocusStateEv", &hle_oe_get_focus_state);
    register_import("_ZN2nn2oe25TryPopNotificationMessageEPj", &hle_oe_try_pop_notif);
    register_import("_ZN2nn2oe20SetFocusHandlingModeENS0_17FocusHandlingModeE", &hle_oe_noop);
    register_import("_ZN2nn2oe27SetPerformanceConfigurationENS0_15PerformanceModeEi", &hle_oe_noop);
    register_import("_ZN2nn2oe15EnableRecordingEv", &hle_oe_noop);
    register_import("_ZN2nn2oe16DisableRecordingEv", &hle_oe_noop);
    register_import("_ZN2nn2oe31LeaveExitRequestHandlingSectionEv", &hle_oe_noop);
    register_import("_ZN2nn8settings12LanguageCode4MakeENS0_8LanguageE", &hle_settings_make_lang);
    register_import("_ZN2nn8settingseqERKNS0_12LanguageCodeES3_", &hle_settings_lang_eq);

    register_import("_ZN2nn7account10InitializeEv", &hle_acc_init);
    register_import("_ZN2nn7account19OpenPreselectedUserEPNS0_10UserHandleE", &hle_acc_open_preselected);
    register_import("_ZN2nn7account9GetUserIdEPNS0_3UidERKNS0_10UserHandleE", &hle_acc_get_uid);
    register_import("_ZN2nn7account11GetNicknameEPNS0_8NicknameERKNS0_3UidE", &hle_acc_get_nickname);
    register_import("_ZN2nn7account12ListAllUsersEPiPNS0_3UidEi", &hle_acc_list_all);
    register_import("_ZN2nn7account16GetUserExistenceEPbRKNS0_3UidE", &hle_acc_user_exists);
    register_import("_ZN2nn7account8OpenUserEPNS0_10UserHandleERKNS0_3UidE", &hle_acc_open_preselected);
    register_import("_ZN2nn7account9CloseUserERKNS0_10UserHandleE", &hle_oe_noop);
    register_import("_ZN2nn7account32IsNetworkServiceAccountAvailableEPbRKNS0_10UserHandleE", &hle_acc_nsa_avail);
    register_import("_ZN2nn7account26GetNetworkServiceAccountIdEPNS0_23NetworkServiceAccountIdERKNS0_10UserHandleE", &hle_acc_fail_offline);
    register_import("_ZN2nn7account36EnsureNetworkServiceAccountAvailableERKNS0_10UserHandleE", &hle_acc_fail_offline);
    register_import("_ZN2nn7account37LoadNetworkServiceAccountIdTokenCacheEPmPcmRKNS0_10UserHandleE", &hle_acc_fail_offline);
    register_import("_ZN2nn7account44EnsureNetworkServiceAccountIdTokenCacheAsyncEPNS0_12AsyncContextERKNS0_10UserHandleE", &hle_acc_fail_offline);
    register_import("_ZN2nn7account12AsyncContextC1Ev", &hle_oe_noop);
    register_import("_ZN2nn7account12AsyncContextD1Ev", &hle_oe_noop);
    register_import("_ZN2nn7account12AsyncContext14GetSystemEventEPNS_2os11SystemEventE", &hle_acc_noop_ok);
    register_import("_ZN2nn7account12AsyncContext9GetResultEv", &hle_acc_fail_offline);
    register_import("_ZN2nn7account12AsyncContext6CancelEv", &hle_acc_noop_ok);
    register_import("_ZN2nn7account12AsyncContext7HasDoneEPb", &hle_acc_async_has_done);

    register_import("_ZN2nn4time10InitializeEv", &hle_time_init);
    register_import("_ZN2nn4time8FinalizeEv", &hle_time_fini);
    register_import("_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", &hle_time_get_current);
    register_import("_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeE", &hle_time_to_calendar);

    register_import("_ZN2nn2vi10InitializeEv", &hle_vi_init);
    register_import("_ZN2nn2vi8FinalizeEv", &hle_vi_fini);
    register_import("_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", &hle_vi_open_display);
    register_import("_ZN2nn2vi12CloseDisplayEPNS0_7DisplayE", &hle_oe_noop);
    register_import("_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", &hle_vi_create_layer);
    register_import("_ZN2nn2vi12DestroyLayerEPNS0_5LayerE", &hle_oe_noop);
    register_import("_ZN2nn2vi19SetLayerScalingModeEPNS0_5LayerENS0_11ScalingModeE", &hle_vi_noop_ok);
    register_import("_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", &hle_vi_get_native_window);

    register_import("_ZN2nn3hid14InitializeNpadEv", &hle_hid_init_npad);
    register_import("_ZN2nn3hid24SetSupportedNpadStyleSetENS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", &hle_hid_noop);
    register_import("_ZN2nn3hid22SetSupportedNpadIdTypeEPKjm", &hle_hid_noop);
    register_import("_ZN2nn3hid15GetNpadStyleSetERKj", &hle_hid_get_style_set);
    register_import("_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj", &hle_hid_get_npad_state);
    register_import("_ZN2nn3hid12GetNpadStateEPNS0_17NpadHandheldStateERKj", &hle_hid_get_npad_state);
    register_import("_ZN2nn3hid21InitializeTouchScreenEv", &hle_hid_noop);
    register_import("_ZN2nn3hid20GetTouchScreenStatesILm1EEEiPNS0_16TouchScreenStateIXT_EEEi", &hle_hid_get_touch);
    register_import("_ZN2nn3hid18InitializeKeyboardEv", &hle_hid_noop);
    register_import("_ZN2nn3hid16GetKeyboardStateEPNS0_13KeyboardStateE", &hle_hid_get_kbd);
    register_import("_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", &hle_hid_get_handles);
    register_import("_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE", &hle_hid_noop);
    register_import("_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE", &hle_hid_get_six_axis);
    register_import("_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", &hle_hid_get_vib_handles);
    register_import("_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE", &hle_hid_noop);
    register_import("_ZN2nn3hid22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE", &hle_hid_get_vib_info);
    register_import("_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE", &hle_hid_send_vib);

    register_import("_ZN2nn5audio27InitializeAudioOutParameterEPNS0_17AudioOutParameterE", &hle_aud_init_param);
    register_import("_ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutEPNS_2os11SystemEventERKNS0_17AudioOutParameterE", &hle_aud_open_default);
    register_import("_ZN2nn5audio13StartAudioOutEPNS0_8AudioOutE", &hle_aud_start);
    register_import("_ZN2nn5audio12StopAudioOutEPNS0_8AudioOutE", &hle_aud_stop);
    register_import("_ZN2nn5audio13CloseAudioOutEPNS0_8AudioOutE", &hle_aud_close);
    register_import("_ZN2nn5audio16GetAudioOutStateEPKNS0_8AudioOutE", &hle_aud_get_state);
    register_import("_ZN2nn5audio21GetAudioOutSampleRateEPKNS0_8AudioOutE", &hle_aud_get_rate);
    register_import("_ZN2nn5audio23GetAudioOutChannelCountEPKNS0_8AudioOutE", &hle_aud_get_ch);
    register_import("_ZN2nn5audio23GetAudioOutSampleFormatEPKNS0_8AudioOutE", &hle_aud_get_fmt);
    register_import("_ZN2nn5audio15GetAudioOutNameEPKNS0_8AudioOutE", &hle_aud_get_name);
    register_import("_ZN2nn5audio21SetAudioOutBufferInfoEPNS0_14AudioOutBufferEPvmm", &hle_aud_set_buf_info);
    register_import("_ZN2nn5audio28GetAudioOutBufferDataPointerEPKNS0_14AudioOutBufferE", &hle_aud_get_buf_ptr);
    register_import("_ZN2nn5audio25GetAudioOutBufferDataSizeEPKNS0_14AudioOutBufferE", &hle_aud_get_buf_size);
    register_import("_ZN2nn5audio20AppendAudioOutBufferEPNS0_8AudioOutEPNS0_14AudioOutBufferE", &hle_aud_append_buf);
    register_import("_ZN2nn5audio25GetReleasedAudioOutBufferEPNS0_8AudioOutE", &hle_aud_get_released_buf);
    register_import("_ZN2nn5audio19ListAudioDeviceNameEPNS0_15AudioDeviceNameEi", &hle_aud_list_devices);
    register_import("_ZN2nn5audio26SetAudioDeviceOutputVolumeEPKNS0_15AudioDeviceNameEf", &hle_aud_set_vol);

    register_import("_ZN2nn2pl22GetSharedFontLoadStateENS0_14SharedFontTypeE", &hle_pl_load_state);
    register_import("_ZN2nn2pl20GetSharedFontAddressENS0_14SharedFontTypeE", &hle_pl_font_addr);
    register_import("_ZN2nn2pl17GetSharedFontSizeENS0_14SharedFontTypeE", &hle_pl_font_size);

    register_import("_ZN2nn6fontll18ScalableFontEngineC1Ev", &hle_fontll_noop);
    register_import("_ZN2nn6fontll18ScalableFontEngineD1Ev", &hle_fontll_noop);
    register_import("_ZN2nn6fontll18ScalableFontEngine10InitializeEPvj", &hle_fontll_init);
    register_import("_ZN2nn6fontll18ScalableFontEngine8FinalizeEv", &hle_fontll_ret0);
    register_import("_ZN2nn6fontll18ScalableFontEngine8LoadFontEPcPKvjj", &hle_fontll_ret0);
    register_import("_ZN2nn6fontll18ScalableFontEngine7SetFontEPc", &hle_fontll_ret0);
    register_import("_ZN2nn6fontll18ScalableFontEngine8SetScaleEiiii", &hle_fontll_ret0);
    register_import("_ZN2nn6fontll18ScalableFontEngine8SetFlagsENS1_5FlagsE", &hle_fontll_ret0);
    register_import("_ZN2nn6fontll18ScalableFontEngine13SetBoldWeightEi", &hle_fontll_ret0);
    register_import("_ZN2nn6fontll18ScalableFontEngine15SetOutlineWidthEt", &hle_fontll_ret0);
    register_import("_ZN2nn6fontll18ScalableFontEngine8GetErrorEv", &hle_fontll_ret0);
    register_import("_ZN2nn6fontll18ScalableFontEngine22GetPointerToWorkBufferEv", &hle_fontll_get_workbuf);
    register_import("_ZN2nn6fontll18ScalableFontEngine14GetFontMetricsEPNS0_7MetricsE", &hle_fontll_get_metrics);
    register_import("_ZN2nn6fontll18ScalableFontEngine15CheckGlyphExistEj", &hle_fontll_ret1);
    register_import("_ZN2nn6fontll18ScalableFontEngine15AcquireGlyphmapEjt", &hle_fontll_acquire_glyph);
    register_import("_ZN2nn6fontll18ScalableFontEngine13ReleasesGlyphEPv", &hle_fontll_ret0);
    register_import("_ZN2nn6fontll18ScalableFontEngine10GetAdvanceEPsS2_PiS3_jt", &hle_fontll_ret0);
    register_import("_ZN2nn6fontll18ScalableFontEngine10GetKerningEPiS2_jj", &hle_fontll_ret0);
    register_import("_ZN2nn6fontll24ScalableFontEngineHelper6DecodeEPKvj", &hle_fontll_ret0);

    register_import("_ZN2nn3err9ShowErrorENS_6ResultE", &hle_err_show);
    register_import("_ZN2nn3err9ShowErrorENS0_9ErrorCodeE", &hle_err_show);
    register_import("_ZN2nn3err9ErrorCode19GetInvalidErrorCodeEv", &hle_err_invalid_code);
    register_import("_ZNK2nn3err9ErrorCode7IsValidEv", &hle_err_is_valid);

    register_import("_ZN2nn5codec19HardwareOpusDecoderC1Ei", &hle_codec_opus_ctor);
}

}  // namespace b2::hle
