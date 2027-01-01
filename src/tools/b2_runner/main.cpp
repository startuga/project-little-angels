#include "common/cpu.hpp"
#include "common/product.hpp"
#include "common/version.hpp"
#include "gfx/nvn_vulkan.hpp"
#include "hle/hle_fs.hpp"
#include "hle/hle_registry.hpp"
#include "platform/host_audio.hpp"
#include "platform/host_input.hpp"
#include "platform/settings.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/game_options.hpp"
#include "runtime/image_loader.hpp"
#include "runtime/memory.hpp"

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_messagebox.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#include <timeapi.h>
#include <tlhelp32.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <unordered_map>
#include <vector>

static LONG WINAPI b2_crash_handler(EXCEPTION_POINTERS* ep) {
    const auto* r = ep->ExceptionRecord;
    std::fprintf(stderr,
                 "\n[b2_runner] HARDWARE EXCEPTION 0x%08lx at host RIP=0x%llx\n",
                 static_cast<unsigned long>(r->ExceptionCode),
                 static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(r->ExceptionAddress)));
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2) {
        const std::uintptr_t fault_host = static_cast<std::uintptr_t>(r->ExceptionInformation[1]);
        const std::uintptr_t base_host = reinterpret_cast<std::uintptr_t>(b2::rt::g_mem_base);
        const auto guest_off = static_cast<long long>(fault_host - base_host);
        std::fprintf(stderr,
                     "  Access Violation (%s) at host=0x%llx (guest_offset=0x%llx, rel_image=0x%llx)\n",
                     r->ExceptionInformation[0] == 0 ? "READ" : "WRITE",
                     static_cast<unsigned long long>(fault_host),
                     static_cast<unsigned long long>(guest_off),
                     static_cast<unsigned long long>(guest_off - static_cast<long long>(b2::rt::g_image_base)));
    }
    HANDLE proc = GetCurrentProcess();
    CONTEXT ctx_copy = *ep->ContextRecord;
    STACKFRAME64 frame{};
    frame.AddrPC.Offset = ctx_copy.Rip;
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrFrame.Offset = ctx_copy.Rbp;
    frame.AddrFrame.Mode = AddrModeFlat;
    frame.AddrStack.Offset = ctx_copy.Rsp;
    frame.AddrStack.Mode = AddrModeFlat;
    alignas(SYMBOL_INFO) char sym_buf[sizeof(SYMBOL_INFO) + 256]{};
    auto* sym = reinterpret_cast<SYMBOL_INFO*>(sym_buf);
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 255;
    std::fprintf(stderr, "  Backtrace:\n");
    for (int i = 0; i < 20; ++i) {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, GetCurrentThread(), &frame, &ctx_copy,
                         nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr)) break;
        if (frame.AddrPC.Offset == 0) break;
        DWORD64 disp = 0;
        if (SymFromAddr(proc, frame.AddrPC.Offset, &disp, sym)) {
            std::fprintf(stderr, "    #%02d %s + 0x%llx\n", i, sym->Name, static_cast<unsigned long long>(disp));
        } else {
            std::fprintf(stderr, "    #%02d 0x%llx\n", i, static_cast<unsigned long long>(frame.AddrPC.Offset));
        }
    }
    std::fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}

#endif

// In the translated game code. Declared here because the installer brings this file already compiled.
namespace b2::gen {
void register_main_functions(b2::rt::u64 image_base);
}

namespace b2::hle {
extern std::uint64_t g_nvn_max_frames;
extern std::uint32_t g_nvn_vsync_ms;
extern std::string g_nvn_dump_dir;
}

// Prints the reason and also shows it in a dialog: after a double click nobody sees the console text.
static int fail(const std::string& message) {
    std::cerr << "[b2_runner] ERROR: " << message << "\n";
    if (!b2::gfx::nvn_config().headless) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, b2::kProductName, message.c_str(), nullptr);
    }
    return 1;
}

static void apply_settings(const b2::platform::Settings& s) {
    auto& gfx = b2::gfx::nvn_config();
    gfx.window_mode = s.window_mode;
    gfx.width = s.resolution_width;
    gfx.height = s.resolution_height;
    gfx.shape_width = b2::platform::kAspectRatios[s.aspect_ratio].width;
    gfx.shape_height = b2::platform::kAspectRatios[s.aspect_ratio].height;
    gfx.internal_height = s.internal_height;
    gfx.shadow_scale = s.shadow_scale;
    gfx.clean_shadows = s.clean_shadows;
    gfx.ambient_occlusion = s.ambient_occlusion;
    gfx.upscaler = s.upscaler;
    gfx.upscaler_quality = s.upscaler_quality;
    gfx.dlss_model = s.dlss_model;
    gfx.anisotropy = s.anisotropy;
    gfx.sharper_textures = s.sharper_textures;
    gfx.hud_quality = s.hud_quality;
    gfx.button_icons = s.button_icons;
    gfx.gpu_texture_decoding = s.gpu_texture_decoding;
    gfx.monitor = s.monitor;
    gfx.vsync = s.vsync;
    gfx.hdr = s.hdr;
    gfx.hdr_peak = s.hdr_peak;
    gfx.hdr_picture = s.hdr_picture;
    gfx.hdr_hud = s.hdr_hud;
    gfx.hdr_srgb_gamma = s.hdr_srgb_gamma;
    gfx.hdr_highlights = s.hdr_highlights;
    static_assert(b2::platform::kFrameRates[0] == b2::gfx::kGameFrameRate);
    gfx.frame_rate = s.frame_rate;
    b2::rt::g_game_options.scenes_60fps = s.cutscenes_60fps;
    static_assert(b2::platform::kFieldsOfView[0] == b2::rt::kGameFieldOfView);
    b2::rt::g_game_options.field_of_view = static_cast<float>(s.field_of_view);
    b2::rt::g_game_options.object_distance = static_cast<float>(s.object_distance);
    b2::rt::g_game_options.shadow_distance = static_cast<float>(s.shadow_distance);
    b2::rt::g_game_options.steady_shadows = s.steady_shadows;
    gfx.log_performance = s.log && s.log_performance;
    b2::hle::g_trace_hle = s.log && s.log_game_calls;
    auto& audio = b2::platform::audio_config();
    audio.master_volume = s.loudness();
    audio.channels = b2::platform::kSoundOutputs[s.sound_output].channels;
    auto& input = b2::platform::input_config();
    input.mouse_speed = s.mouse_speed;
    input.invert_mouse_y = s.invert_mouse_y;
    b2::hle::set_system_language(s.language);
}

int main(int argc, char** argv) {
#ifdef _WIN32
    if (!b2::cpu_has_fma3()) return fail(b2::kNeedsFma3);
#endif
    auto& gfx_cfg = b2::gfx::nvn_config();
    auto& in_cfg = b2::platform::input_config();
    auto& aud_cfg = b2::platform::audio_config();

    // The settings file comes first, so that the command line wins. Headless runs are tests: they only use a file they name.
    std::filesystem::path settings_path;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: b2_runner [<path_to_main_nso>] [--config <file>] [--romfs <dir>] [--save <dir>] "
                         "[--mode window|borderless|fullscreen] [--language CODE] [--mute] [--volume F] "
                         "[--mouse-speed F] [--invert-mouse-y] [--quiet] "
                         "[--max-frames N] [--vsync-ms N] [--headless] [--uncapped] [--vk-validation] "
                         "[--screenshot <dir>] [--dump-gfx <dir>] [--auto-input SCRIPT] [--profile]\n"
                         "What is not given here comes from b2recomp.ini, next to the program.\n";
            return 0;
        }
        if (arg == "--headless") gfx_cfg.headless = true;
        if (arg == "--config" && i + 1 < argc) settings_path = argv[++i];
    }
    if (settings_path.empty() && !gfx_cfg.headless) {
        if (const char* program_dir = SDL_GetBasePath()) settings_path = std::filesystem::path(program_dir) / "b2recomp.ini";
    }
    std::printf("[b2_runner] %s, version %s\n", b2::kProductName, b2::version_text());
    std::filesystem::path main_nso, romfs_dir, save_dir;
    std::optional<b2::platform::SettingsFile> settings;
    if (!settings_path.empty()) {
        settings.emplace(std::filesystem::absolute(settings_path));
        std::printf("[b2_runner] Settings: %s\n", settings->path().string().c_str());
        apply_settings(settings->values());
        gfx_cfg.upscaler_folder = settings->path().parent_path() / b2::platform::kUpscalerFolder;
        gfx_cfg.settings = &*settings;
        gfx_cfg.copy_save = b2::hle::fs_copy_savedata;
        main_nso = settings->resolve(settings->values().main_file);
        romfs_dir = settings->resolve(settings->values().romfs_dir);
        save_dir = settings->resolve(settings->values().save_dir);
    }

    bool explicit_audio_flag = false;
    bool enable_profile = false;
    int first_option = 1;
    if (argc > 1 && !std::string(argv[1]).starts_with("--")) {
        main_nso = argv[1];
        first_option = 2;
    }
    for (int i = first_option; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--romfs" && i + 1 < argc) romfs_dir = argv[++i];
        else if (arg == "--profile") enable_profile = true;
        else if (arg == "--save" && i + 1 < argc) save_dir = argv[++i];
        else if (arg == "--config" && i + 1 < argc) ++i;  // Read above
        else if (arg == "--mode" && i + 1 < argc) {
            if (!b2::platform::parse_window_mode(argv[++i], gfx_cfg.window_mode)) {
                return fail("--mode takes window, borderless or fullscreen.");
            }
        } else if (arg == "--language" && i + 1 < argc) {
            const std::string code = argv[++i];
            if (!b2::platform::is_game_language(code)) return fail("The game has no language \"" + code + "\".");
            b2::hle::set_system_language(code);
        }
        else if (arg == "--max-frames" && i + 1 < argc) {
            const auto n = std::strtoull(argv[++i], nullptr, 10);
            b2::hle::g_nvn_max_frames = n;
            gfx_cfg.max_frames = n;
        } else if (arg == "--vsync-ms" && i + 1 < argc) {
            const auto ms = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
            b2::hle::g_nvn_vsync_ms = ms;
            gfx_cfg.vsync_ms = ms;
        } else if (arg == "--headless") {
            gfx_cfg.headless = true;
        } else if (arg == "--uncapped") {
            gfx_cfg.uncapped = true;
        } else if (arg == "--vk-validation") {
            gfx_cfg.vk_validation = true;
        } else if (arg == "--screenshot" && i + 1 < argc) {
            gfx_cfg.screenshot_dir = argv[++i];
        } else if (arg == "--dump-gfx" && i + 1 < argc) {
            const std::string d = argv[++i];
            b2::hle::g_nvn_dump_dir = d;
            gfx_cfg.dump_gfx_dir = d;
        } else if (arg == "--mute") {
            aud_cfg.muted = true;
            explicit_audio_flag = true;
        } else if (arg == "--audio") {
            aud_cfg.muted = false;
            explicit_audio_flag = true;
        } else if (arg == "--volume" && i + 1 < argc) {
            aud_cfg.master_volume = std::strtof(argv[++i], nullptr);
        } else if (arg == "--mouse-speed" && i + 1 < argc) {
            in_cfg.mouse_speed = std::strtof(argv[++i], nullptr);
        } else if (arg == "--invert-mouse-y") {
            in_cfg.invert_mouse_y = true;
        } else if (arg == "--auto-input" && i + 1 < argc) {
            in_cfg.auto_input_script = argv[++i];
        } else if (arg == "--quiet") {
            b2::hle::g_trace_hle = false;
        }
    }
    if (gfx_cfg.headless && !explicit_audio_flag) {
        aud_cfg.muted = true;
    }

    std::error_code ec;
    if (!std::filesystem::is_regular_file(main_nso, ec) || !std::filesystem::is_directory(romfs_dir, ec)) {
        std::string message = "The game files were not found.\n\nmain: " + main_nso.string() + "\nromfs: " + romfs_dir.string();
        if (settings) {
            settings->save();  // Leaves a file to fill in on the first start
            message += "\n\nOpen this file and fill in \"main\" and \"romfs\":\n" + settings->path().string();
        }
        return fail(message);
    }
    if (save_dir.empty()) save_dir = std::filesystem::current_path() / "savedata";
    if (settings) {
        // Folders given once on the command line are remembered, so that a double click is enough from then on
        const auto remember = [&](const char* key, const std::string& known, const std::filesystem::path& used) {
            if (known.empty()) settings->set("game", key, std::filesystem::absolute(used).lexically_normal().string());
        };
        remember("main", settings->values().main_file, main_nso);
        remember("romfs", settings->values().romfs_dir, romfs_dir);
        remember("save", settings->values().save_dir, save_dir);
        settings->save();
    }

#ifdef _WIN32
    timeBeginPeriod(1);
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    SetUnhandledExceptionFilter(&b2_crash_handler);
#endif

    // 1. Initialize HLE import registry BEFORE loading relocations (so GLOB_DAT/ABS64 bind handlers)
    b2::hle::init_all_hle();
    b2::hle::fs_set_romfs_root(romfs_dir);
    b2::hle::fs_set_savedata_root(save_dir);

    // 2. Load `main` NSO into guest 6 GiB arena & apply all 99,585 .rela.dyn relocations
    b2::rt::LoadedGameImage img{};
    std::string err;
    if (!b2::rt::load_main_image_for_runtime(main_nso, img, err)) {
        return fail("Could not load the game from " + main_nso.string() + ":\n" + err);
    }

    std::printf("[b2_runner] Loaded main of the game (Build ID %s) at guest base 0x%llx\n",
                img.nso.build_id_hex().c_str(),
                static_cast<unsigned long long>(img.image_base));
    std::printf("[b2_runner] Applied %llu relocations (%llu unresolved). .init_array=%zu\n",
                static_cast<unsigned long long>(img.relocs_applied),
                static_cast<unsigned long long>(img.relocs_unresolved),
                img.mod0.init_array.size());
    std::printf("[b2_runner] Entrypoints: nninitStartup=0x%llx, _init=0x%llx, nnMain=0x%llx\n",
                static_cast<unsigned long long>(img.nn_init_startup_va),
                static_cast<unsigned long long>(img.init_va),
                static_cast<unsigned long long>(img.nn_main_va));
    std::fflush(stdout);

    // 3. Register all 49,470 recompiled functions + 472 PLT thunks into O(1) dispatch table
    b2::gen::register_main_functions(img.image_base);

    // 4. Prepare main thread CpuContext
    b2::rt::CpuContext ctx{};
    ctx.sp() = img.main_stack_top;

    // 5. Phase 2 Boot Step A: nninitStartup()
    std::printf("\n[b2_runner] === STEP 1: Calling nninitStartup() ===\n");
    std::fflush(stdout);
    b2::rt::dispatch_indirect(ctx, img.image_base + img.nn_init_startup_va);
    std::printf("[b2_runner] === nninitStartup() RETURNED SUCCESSFULLY! ===\n");
    std::fflush(stdout);

    // 6. Phase 2 Boot Step B: 162 C++ static constructors in .init_array
    std::printf("\n[b2_runner] === STEP 2: Running %zu .init_array constructors ===\n",
                img.mod0.init_array.size());
    std::fflush(stdout);
    for (std::size_t i = 0; i < img.mod0.init_array.size(); ++i) {
        const b2::u64 ctor_rel = img.mod0.init_array[i];
        if (ctor_rel == 0 || ctor_rel == ~0ULL) continue;
        // Note: .init_array entries in .data were relocated by R_AARCH64_RELATIVE!
        // Read the relocated value from guest memory (or use image_base + mod0.init_array[i]).
        const b2::u64 ctor_va = img.image_base + ctor_rel;
        b2::rt::dispatch_indirect(ctx, ctor_va);
    }
    std::printf("[b2_runner] === All %zu .init_array constructors RETURNED SUCCESSFULLY! ===\n",
                img.mod0.init_array.size());
    std::fflush(stdout);

    // 7. Phase 2 Boot Step C: nnMain()!
#ifdef _WIN32
    if (enable_profile) {
        const DWORD main_tid = GetCurrentThreadId();
        const DWORD pid = GetCurrentProcessId();
        std::thread([main_tid, pid]() {
            std::this_thread::sleep_for(std::chrono::seconds(13));
            std::unordered_map<DWORD64, std::uint64_t> main_rips;
            std::unordered_map<DWORD64, std::uint64_t> worker_rips;
            const DWORD self_tid = GetCurrentThreadId();
            for (int iter = 0; iter < 300; ++iter) {
                HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
                if (snap != INVALID_HANDLE_VALUE) {
                    THREADENTRY32 te{};
                    te.dwSize = sizeof(te);
                    if (Thread32First(snap, &te)) {
                        do {
                            if (te.th32OwnerProcessID != pid || te.th32ThreadID == self_tid) continue;
                            HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
                            if (!th) continue;
                            if (SuspendThread(th) != static_cast<DWORD>(-1)) {
                                CONTEXT tc{};
                                tc.ContextFlags = CONTEXT_CONTROL;
                                if (GetThreadContext(th, &tc)) {
                                    if (te.th32ThreadID == main_tid) main_rips[tc.Rip]++;
                                    else worker_rips[tc.Rip]++;
                                }
                                ResumeThread(th);
                            }
                            CloseHandle(th);
                        } while (Thread32Next(snap, &te));
                    }
                    CloseHandle(snap);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            HANDLE proc = GetCurrentProcess();
            alignas(SYMBOL_INFO) char sym_buf[sizeof(SYMBOL_INFO) + 256]{};
            auto* sym = reinterpret_cast<SYMBOL_INFO*>(sym_buf);
            sym->SizeOfStruct = sizeof(SYMBOL_INFO);
            sym->MaxNameLen = 255;
            auto dump_top = [&](const char* title, const std::unordered_map<DWORD64, std::uint64_t>& raw) {
                std::unordered_map<std::string, std::uint64_t> by_fn;
                for (const auto& [rip, cnt] : raw) {
                    DWORD64 disp = 0;
                    std::string name;
                    if (SymFromAddr(proc, rip, &disp, sym)) name = sym->Name;
                    else {
                        char hex[32];
                        std::snprintf(hex, sizeof(hex), "0x%llx", static_cast<unsigned long long>(rip));
                        name = hex;
                    }
                    by_fn[name] += cnt;
                }
                std::vector<std::pair<std::uint64_t, std::string>> v;
                for (const auto& [k, c] : by_fn) v.emplace_back(c, k);
                std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                std::fprintf(stderr, "\n=== %s ===\n", title);
                for (std::size_t i = 0; i < std::min<std::size_t>(25, v.size()); ++i) {
                    std::fprintf(stderr, "  %5llu  %s\n", static_cast<unsigned long long>(v[i].first), v[i].second.c_str());
                }
                std::fflush(stderr);
            };
            dump_top("MAIN THREAD TOP FUNCTIONS (300 samples)", main_rips);
            dump_top("WORKER THREADS TOP FUNCTIONS", worker_rips);
        }).detach();
    }
#endif
    std::printf("\n[b2_runner] === STEP 3: Entering nnMain() ===\n");
    std::fflush(stdout);
    b2::rt::dispatch_indirect(ctx, img.image_base + img.nn_main_va);
    std::printf("[b2_runner] === nnMain() RETURNED! ===\n");
    return 0;
}
