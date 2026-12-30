#include "gfx/vk_context.hpp"

#include "gfx/gpu_caps.hpp"
#include "gfx/upscaler.hpp"
#include "platform/host_input.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <utility>

namespace b2::gfx {

namespace {

VKAPI_ATTR VkBool32 VKAPI_CALL vk_debug_callback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT,
    const VkDebugUtilsMessengerCallbackDataEXT* data,
    void*) {
    const char* tag = "INFO";
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) tag = "ERROR";
    else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) tag = "WARN";
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        std::fprintf(stderr, "[Vulkan:%s] %s\n", tag, data->pMessage ? data->pMessage : "");
        std::fflush(stderr);
    }
    return VK_FALSE;
}

bool has_extension(const std::vector<VkExtensionProperties>& exts, const char* name) {
    for (const auto& e : exts) {
        if (std::strcmp(e.extensionName, name) == 0) return true;
    }
    return false;
}

void add_names(std::vector<const char*>& names, const std::vector<const char*>& more) {
    for (const char* name : more) {
        if (std::ranges::none_of(names, [&](const char* known) { return std::strcmp(known, name) == 0; })) names.push_back(name);
    }
}

bool has_layer(const std::vector<VkLayerProperties>& layers, const char* name) {
    for (const auto& l : layers) {
        if (std::strcmp(l.layerName, name) == 0) return true;
    }
    return false;
}

template <typename T>
void turn_on_also(T& features, const VkBaseOutStructure* more) {
    constexpr usize kFirst = sizeof(VkBaseOutStructure);
    std::array<VkBool32, (sizeof(T) - kFirst) / sizeof(VkBool32)> ours, theirs;
    std::memcpy(ours.data(), reinterpret_cast<const u8*>(&features) + kFirst, sizeof(ours));
    std::memcpy(theirs.data(), reinterpret_cast<const u8*>(more) + kFirst, sizeof(theirs));
    for (usize i = 0; i < ours.size(); ++i) ours[i] |= theirs[i];
    std::memcpy(reinterpret_cast<u8*>(&features) + kFirst, ours.data(), sizeof(ours));
}

void paint_black(SDL_Window* window) {
    SDL_SyncWindow(window);
    const HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    RECT area{};
    GetClientRect(hwnd, &area);
    const HDC dc = GetDC(hwnd);
    PatBlt(dc, 0, 0, area.right, area.bottom, BLACKNESS);
    ReleaseDC(hwnd, dc);
}

}  // namespace

VkContext::~VkContext() { shutdown(); }

u32 VkContext::wanted_display() const {
    SDL_DisplayID display = SDL_GetPrimaryDisplay();
    int num_displays = 0;
    if (SDL_DisplayID* displays = SDL_GetDisplays(&num_displays)) {
        if (cfg_.monitor >= 1 && cfg_.monitor <= static_cast<u32>(num_displays)) display = displays[cfg_.monitor - 1];
        else std::fprintf(stderr, "[b2_gfx] WARNING: there is no monitor %u, using the main one.\n", cfg_.monitor);
        SDL_free(displays);
    }
    return display;
}

void VkContext::place_window(u32 display, int w, int h) {
    const int centered = static_cast<int>(SDL_WINDOWPOS_CENTERED_DISPLAY(display));
    SDL_SetWindowSize(window_, w, h);
    SDL_SetWindowPosition(window_, centered, centered);
}

bool VkContext::create_window(std::string& err) {
    const u32 display = wanted_display();
    int w = 0, h = 0;
    window_size(display, w, h);
    // Hidden until it is in place, in the right mode and with a graphics card that can draw in it
    window_ = SDL_CreateWindow(cfg_.title.c_str(), w, h, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN);
    if (!window_) {
        err = std::string("SDL_CreateWindow failed: ") + SDL_GetError();
        return false;
    }
    place_window(display, w, h);
    set_window_mode(cfg_.window_mode);
    return true;
}

void VkContext::window_size(u32 display, int& w, int& h) const {
    w = b2::platform::kWindowWidth;
    h = b2::platform::kWindowHeight;
    if (cfg_.width == 0 || cfg_.window_mode == b2::platform::WindowMode::Fullscreen) return;
    const int wanted_w = static_cast<int>(cfg_.width), wanted_h = static_cast<int>(cfg_.height);
    const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(display);
    if (desktop && (wanted_w > desktop->w || wanted_h > desktop->h)) {
        std::fprintf(stderr, "[b2_gfx] WARNING: a window of %dx%d does not fit in the monitor, using %dx%d.\n", wanted_w, wanted_h, w, h);
        return;
    }
    w = wanted_w;
    h = wanted_h;
}

void VkContext::update_cursor() {
    if (cursor_always_ || window_mode_ == b2::platform::WindowMode::Window) SDL_ShowCursor();
    else SDL_HideCursor();
}

void VkContext::show_cursor(bool always) {
    cursor_always_ = always;
    if (window_) update_cursor();
}

void VkContext::set_vsync(bool on) {
    cfg_.vsync = on;
    swapchain_stale_ = true;
}

void VkContext::set_every_picture(bool on) {
    if (cfg_.every_picture == on) return;
    cfg_.every_picture = on;
    swapchain_stale_ = true;
}

void VkContext::set_light(b2::platform::Hdr hdr, u32 peak, u32 picture, u32 hud, bool srgb_gamma) {
    if (cfg_.hdr != hdr) told_light_.reset();
    cfg_.hdr = hdr;
    cfg_.hdr_peak = peak;
    cfg_.hdr_picture = picture;
    cfg_.hdr_hud = hud;
    cfg_.hdr_srgb_gamma = srgb_gamma;
    swapchain_stale_ = true;  // The next one reads them
}

void VkContext::change_window(b2::platform::WindowMode mode, u32 width, u32 height, u32 monitor) {
    using b2::platform::WindowMode;
    if (!window_) return;
    const bool moved = monitor != cfg_.monitor;
    const bool resized = width != cfg_.width || height != cfg_.height || cfg_.window_mode == WindowMode::Fullscreen;
    cfg_.window_mode = mode;
    cfg_.width = width;
    cfg_.height = height;
    cfg_.monitor = monitor;
    const SDL_DisplayID display = moved ? wanted_display() : SDL_GetDisplayForWindow(window_);
    int w = 0, h = 0;
    window_size(display, w, h);
    if (moved) {  // The ones over a whole monitor belong to it
        if (window_mode_ != WindowMode::Window) set_window_mode(WindowMode::Window);
        if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(window_);
        place_window(display, w, h);
        SDL_SyncWindow(window_);
    }
    set_window_mode(mode);
    if (mode == WindowMode::Window && (resized || moved)) place_window(display, w, h);
    swapchain_stale_ = true;
}

void VkContext::set_window_mode(b2::platform::WindowMode mode) {
    using b2::platform::WindowMode;
    const WindowMode previous = window_mode_;
    window_mode_ = mode;
    bool ok = true;
    if (previous == WindowMode::Window) {
        SDL_GetWindowSize(window_, &windowed_w_, &windowed_h_);
        SDL_GetWindowPosition(window_, &windowed_x_, &windowed_y_);
    }
    if (mode == WindowMode::Window) {
        ok = SDL_SetWindowFullscreen(window_, false);
        SDL_SyncWindow(window_);
        if (previous == WindowMode::Fullscreen && !(SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED)) {
            // The display scale can change together with the resolution, and SDL then restores the wrong size
            SDL_SetWindowSize(window_, windowed_w_, windowed_h_);
            SDL_SetWindowPosition(window_, windowed_x_, windowed_y_);
        }
    } else {
        SDL_DisplayMode closest{};
        const SDL_DisplayMode* wanted = nullptr;  // None: a borderless window over the whole monitor
        const SDL_DisplayID display = SDL_GetDisplayForWindow(window_);
        const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(display);
        if (mode == WindowMode::Fullscreen && desktop) {
            const auto find = [&](int w, int h) {
                if (SDL_GetClosestFullscreenDisplayMode(display, w, h, 0.0f, false, &closest) && closest.w == w && closest.h == h) wanted = &closest;
            };
            if (cfg_.width != 0) {
                find(static_cast<int>(cfg_.width), static_cast<int>(cfg_.height));
                if (!wanted) {
                    std::fprintf(stderr, "[b2_gfx] WARNING: the monitor has no %ux%u mode, using %dx%d.\n", cfg_.width, cfg_.height, desktop->w, desktop->h);
                }
            }
            if (!wanted) find(desktop->w, desktop->h);
        }
        ok = SDL_SetWindowFullscreenMode(window_, wanted) && SDL_SetWindowFullscreen(window_, true);
    }
    update_cursor();
    if (!ok) std::fprintf(stderr, "[b2_gfx] WARNING: could not change the window mode: %s\n", SDL_GetError());
}

bool VkContext::init(const VkContextConfig& cfg, std::string& err) {
    cfg_ = cfg;
    headless_ = cfg.headless;
    validation_enabled_ = cfg.enable_validation;

    if (volkInitialize() != VK_SUCCESS) {  // There is no vulkan-1.dll, which comes with the drivers
        err = no_gpu_message({});
        return false;
    }

    std::vector<const char*> inst_exts;
    if (!headless_) {
        // Closing the window asks for confirmation (see poll_events), so it must not post SDL_EVENT_QUIT by itself.
        SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
            err = std::string("SDL_Init failed: ") + SDL_GetError();
            return false;
        }
        if (!create_window(err)) return false;
        Uint32 sdl_ext_count = 0;
        const char* const* sdl_exts = SDL_Vulkan_GetInstanceExtensions(&sdl_ext_count);
        if (!sdl_exts) {
            err = std::string("SDL_Vulkan_GetInstanceExtensions failed: ") + SDL_GetError();
            return false;
        }
        for (Uint32 i = 0; i < sdl_ext_count; ++i) inst_exts.push_back(sdl_exts[i]);
    }

    u32 avail_ext_cnt = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &avail_ext_cnt, nullptr);
    std::vector<VkExtensionProperties> avail_exts(avail_ext_cnt);
    vkEnumerateInstanceExtensionProperties(nullptr, &avail_ext_cnt, avail_exts.data());

    u32 avail_layer_cnt = 0;
    vkEnumerateInstanceLayerProperties(&avail_layer_cnt, nullptr);
    std::vector<VkLayerProperties> avail_layers(avail_layer_cnt);
    vkEnumerateInstanceLayerProperties(&avail_layer_cnt, avail_layers.data());

    // Needed by VK_EXT_full_screen_exclusive
    const bool has_surface_caps2 = !headless_ && has_extension(avail_exts, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
    if (has_surface_caps2) inst_exts.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);

    has_hdr_formats_ = !headless_ && has_extension(avail_exts, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
    if (has_hdr_formats_) inst_exts.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);

    usable_upscalers_ = cfg_.upscalers;
    std::erase_if(usable_upscalers_, [&](Upscaler* u) {
        const std::vector<const char*> needed = u->instance_extensions();
        if (!std::ranges::all_of(needed, [&](const char* name) { return has_extension(avail_exts, name); })) return true;
        add_names(inst_exts, needed);
        return false;
    });

    std::vector<const char*> layers;
    bool use_debug_utils = false;
    if (validation_enabled_) {
        if (has_layer(avail_layers, "VK_LAYER_KHRONOS_validation")) {
            layers.push_back("VK_LAYER_KHRONOS_validation");
            if (has_extension(avail_exts, VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
                inst_exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
                use_debug_utils = true;
            }
            std::fprintf(stderr, "[b2_gfx] VK_LAYER_KHRONOS_validation ENABLED\n");
        } else {
            std::fprintf(stderr, "[b2_gfx] WARNING: VK_LAYER_KHRONOS_validation requested but not installed\n");
        }
    }

    auto app_info = vk_init<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
    app_info.pApplicationName = kProductName;
    app_info.applicationVersion = VK_MAKE_VERSION(0, 3, 0);
    app_info.pEngineName = "b2recomp";
    app_info.engineVersion = VK_MAKE_VERSION(0, 3, 0);
    app_info.apiVersion = VK_API_VERSION_1_3;

    auto ici = vk_init<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    ici.pApplicationInfo = &app_info;
    ici.enabledLayerCount = static_cast<u32>(layers.size());
    ici.ppEnabledLayerNames = layers.data();
    ici.enabledExtensionCount = static_cast<u32>(inst_exts.size());
    ici.ppEnabledExtensionNames = inst_exts.data();

    if (const VkResult r = vkCreateInstance(&ici, nullptr, &instance_); r != VK_SUCCESS) {
        instance_ = VK_NULL_HANDLE;
        err = no_vulkan_message(r);
        return false;
    }
    volkLoadInstanceOnly(instance_);

    if (use_debug_utils && vkCreateDebugUtilsMessengerEXT) {
        auto dci = vk_init<VkDebugUtilsMessengerCreateInfoEXT>(VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
        dci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        dci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        dci.pfnUserCallback = &vk_debug_callback;
        vkCreateDebugUtilsMessengerEXT(instance_, &dci, nullptr, &debug_messenger_);
    }

    if (!headless_) {
        if (!SDL_Vulkan_CreateSurface(window_, instance_, nullptr, &surface_)) {
            err = std::string("SDL_Vulkan_CreateSurface failed: ") + SDL_GetError();
            return false;
        }
    }

    if (!pick_gpu(err)) return false;

    u32 dev_ext_cnt = 0;
    vkEnumerateDeviceExtensionProperties(phys_dev_, nullptr, &dev_ext_cnt, nullptr);
    std::vector<VkExtensionProperties> dev_exts(dev_ext_cnt);
    vkEnumerateDeviceExtensionProperties(phys_dev_, nullptr, &dev_ext_cnt, dev_exts.data());

    std::vector<const char*> enabled_dev_exts;
    if (!headless_) enabled_dev_exts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    if (has_surface_caps2 && has_extension(dev_exts, VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME)) {
        enabled_dev_exts.push_back(VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME);
        has_full_screen_exclusive_ = true;
    }
    has_hdr_metadata_ = has_hdr_formats_ && has_extension(dev_exts, VK_EXT_HDR_METADATA_EXTENSION_NAME);
    if (has_hdr_metadata_) enabled_dev_exts.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);
    if (has_extension(dev_exts, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME)) {
        enabled_dev_exts.push_back(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
        auto host_props = vk_init<VkPhysicalDeviceExternalMemoryHostPropertiesEXT>(
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT);
        auto props2 = vk_init<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
        props2.pNext = &host_props;
        vkGetPhysicalDeviceProperties2(phys_dev_, &props2);
        host_import_align_ = host_props.minImportedHostPointerAlignment;
    }

    if (has_extension(dev_exts, VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME) &&
        has_extension(dev_exts, VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME)) {
        auto lib_feats = vk_init<VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT>(
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT);
        auto query_feats = vk_init<VkPhysicalDeviceFeatures2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
        query_feats.pNext = &lib_feats;
        vkGetPhysicalDeviceFeatures2(phys_dev_, &query_feats);
        auto lib_props = vk_init<VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT>(
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT);
        auto query_props = vk_init<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
        query_props.pNext = &lib_props;
        vkGetPhysicalDeviceProperties2(phys_dev_, &query_props);
        if (lib_feats.graphicsPipelineLibrary && lib_props.graphicsPipelineLibraryFastLinking) {
            enabled_dev_exts.push_back(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
            enabled_dev_exts.push_back(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);
            has_pipeline_library_ = true;
        }
    }

    const auto create_device = [&] {
        auto feats2 = vk_init<VkPhysicalDeviceFeatures2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
        feats2.features = features_;
        auto vk11 = vk_init<VkPhysicalDeviceVulkan11Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES);
        auto vk12 = enabled_features12();
        auto vk13 = enabled_features13();
        feats2.pNext = &vk11;
        vk11.pNext = &vk12;
        vk12.pNext = &vk13;
        auto pipeline_lib = vk_init<VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT>(
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT);
        if (has_pipeline_library_) {
            pipeline_lib.graphicsPipelineLibrary = VK_TRUE;
            vk13.pNext = &pipeline_lib;
        }
        std::vector<const char*> extensions = enabled_dev_exts;
        std::erase_if(usable_upscalers_, [&](Upscaler* u) {
            std::vector<const char*> needed;
            void* features = nullptr;
            if (!u->device_needs(instance_, phys_dev_, needed, features)) return true;
            if (!std::ranges::all_of(needed, [&](const char* name) { return has_extension(dev_exts, name); })) return true;
            add_names(extensions, needed);
            for (auto* more = static_cast<VkBaseOutStructure*>(features); more != nullptr;) {
                VkBaseOutStructure* const next = more->pNext;
                switch (more->sType) {
                    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2: turn_on_also(feats2, more); break;
                    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES: turn_on_also(vk11, more); break;
                    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES: turn_on_also(vk12, more); break;
                    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES: turn_on_also(vk13, more); break;
                    default: {
                        // No structure can be there twice
                        auto* known = static_cast<VkBaseOutStructure*>(vk13.pNext);
                        while (known && known->sType != more->sType) known = known->pNext;
                        if (!known) {
                            more->pNext = static_cast<VkBaseOutStructure*>(vk13.pNext);
                            vk13.pNext = more;
                        } else if (more->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR) {
                            turn_on_also(*reinterpret_cast<VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR*>(known), more);
                        } else {
                            return true;  // Of a size that is not known here
                        }
                    }
                }
                more = next;
            }
            return false;
        });

        const float q_prio = 1.0f;
        auto qci = vk_init<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
        qci.queueFamilyIndex = gfx_queue_family_;
        qci.queueCount = 1;
        qci.pQueuePriorities = &q_prio;

        auto dci = vk_init<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
        dci.pNext = &feats2;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = static_cast<u32>(extensions.size());
        dci.ppEnabledExtensionNames = extensions.data();
        const VkResult made = vkCreateDevice(phys_dev_, &dci, nullptr, &device_);
        if (made == VK_SUCCESS) features_ = feats2.features;
        return made;
    };
    // An upscaler that cannot work must not keep the game from starting
    VkResult made = create_device();
    while (made != VK_SUCCESS && !usable_upscalers_.empty()) {
        usable_upscalers_.pop_back();
        made = create_device();
    }
    if (made != VK_SUCCESS) {
        device_ = VK_NULL_HANDLE;
        err = driver_error("vkCreateDevice", made);
        return false;
    }
    volkLoadDevice(device_);
    vkGetDeviceQueue(device_, gfx_queue_family_, 0, &gfx_queue_);

    auto cpci = vk_init<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = gfx_queue_family_;
    if (const VkResult r = vkCreateCommandPool(device_, &cpci, nullptr, &cmd_pool_); r != VK_SUCCESS) {
        err = driver_error("vkCreateCommandPool", r);
        return false;
    }

    if (!headless_) {
        SDL_ShowWindow(window_);
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window_, &w, &h);
        if (!create_swapchain(static_cast<u32>(std::max(w, 1)), static_cast<u32>(std::max(h, 1)), err)) return false;
    }
    b2::platform::input_init(window_);

    std::fprintf(stderr, "[b2_gfx] Vulkan ready (headless=%d, pipeline library=%d, host memory import=%d, swapchain=%ux%u)\n",
                 headless_ ? 1 : 0, has_pipeline_library_ ? 1 : 0, host_import_align_ ? 1 : 0,
                 swapchain_extent_.width, swapchain_extent_.height);
    std::fflush(stderr);
    return true;
}

// Picks the graphics card, and tells the player what is wrong when none can run the game.
bool VkContext::pick_gpu(std::string& err) {
    const std::vector<GpuCaps> all = query_gpus(instance_, [&](VkPhysicalDevice gpu, u32 family) {
        VkBool32 present = headless_ ? VK_TRUE : VK_FALSE;
        if (!headless_) vkGetPhysicalDeviceSurfaceSupportKHR(gpu, family, surface_, &present);
        return present == VK_TRUE;
    });
    int best_score = -1;
    for (const GpuCaps& caps : all) {
        const std::string problem = gpu_problem(caps);
        std::fprintf(stderr, "[b2_gfx] Graphics card \"%s\", Vulkan %u.%u.%u, %s %s%s%s\n", caps.props.deviceName,
                     VK_API_VERSION_MAJOR(caps.props.apiVersion), VK_API_VERSION_MINOR(caps.props.apiVersion),
                     VK_API_VERSION_PATCH(caps.props.apiVersion), caps.props12.driverName, caps.props12.driverInfo,
                     problem.empty() ? "" : ": not used, ", problem.c_str());
        if (!problem.empty() || gpu_score(caps) <= best_score) continue;
        best_score = gpu_score(caps);
        phys_dev_ = caps.device;
        gfx_queue_family_ = caps.queue_family;
        device_name_ = caps.props.deviceName;
        features_ = enabled_features(caps);
        limits_ = caps.props.limits;
    }
    if (phys_dev_ == VK_NULL_HANDLE) {
        err = no_gpu_message(all);
        return false;
    }
    if (all.size() > 1) std::fprintf(stderr, "[b2_gfx] Using \"%s\"\n", device_name_.c_str());
    vkGetPhysicalDeviceMemoryProperties(phys_dev_, &mem_props_);
    return true;
}

bool VkContext::image_format_has(VkFormat format, VkFormatFeatureFlags needed) const {
    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(phys_dev_, format, &props);
    return (props.optimalTilingFeatures & needed) == needed;
}

void VkContext::show_error(const std::string& message) const {
    std::fprintf(stderr, "[b2_gfx] ERROR: %s\n", message.c_str());
    std::fflush(stderr);
    if (!headless_) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, kProductName, message.c_str(), nullptr);
}

bool VkContext::create_swapchain(u32 w, u32 h, std::string& err) {
    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys_dev_, surface_, &caps);

    u32 fmt_cnt = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys_dev_, surface_, &fmt_cnt, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(fmt_cnt);
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys_dev_, surface_, &fmt_cnt, fmts.data());

    using b2::platform::Hdr;
    struct Way {
        Hdr signal;
        VkFormat format;
        VkColorSpaceKHR space;
    };
    // Not an sRGB format: the image of the game is already encoded for the screen
    std::vector<Way> ways = {{Hdr::Off, VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}, {Hdr::Off, VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}};
    const ScreenLight light = read_screen_light();
    if (light.signal != Hdr::Off) {  // If one of the two does not work the other one shows the same
        const std::vector<Way> hdr10 = {{Hdr::Hdr10, VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT}, {Hdr::Hdr10, VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT}};
        const Way scrgb{Hdr::ScRgb, VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT};
        ways.insert(ways.begin(), hdr10.begin(), hdr10.end());
        ways.insert(light.signal == Hdr::ScRgb ? ways.begin() : ways.begin() + 2, scrgb);
    }
    const VkSurfaceFormatKHR* chosen = nullptr;
    screen_light_ = light;
    for (const Way& way : ways) {
        for (const auto& f : fmts) {
            if (chosen || f.format != way.format || f.colorSpace != way.space) continue;
            chosen = &f;
            screen_light_.signal = way.signal;
        }
    }
    if (screen_light_.signal == Hdr::Off) screen_light_.picture = screen_light_.hud;
    if (!chosen) {
        err = "The graphics card \"" + device_name_ + "\" has no way to show the image of the game in a window.";
        return false;
    }
    swapchain_format_ = chosen->format;

    if (caps.currentExtent.width != 0xFFFFFFFFu) {
        swapchain_extent_ = caps.currentExtent;
    } else {
        swapchain_extent_.width = std::clamp(w, caps.minImageExtent.width, caps.maxImageExtent.width);
        swapchain_extent_.height = std::clamp(h, caps.minImageExtent.height, caps.maxImageExtent.height);
    }

    u32 img_count = std::max(caps.minImageCount, 3u);
    if (caps.maxImageCount > 0 && img_count > caps.maxImageCount) img_count = caps.maxImageCount;

    // MAILBOX is tear-free with low latency and no 60->30Hz double-drop cliff, since our own pacer keeps the 60 Hz.
    // Without vsync, IMMEDIATE shows the frame at once, even in the middle of a screen refresh.
    VkPresentModeKHR chosen_present_mode = VK_PRESENT_MODE_FIFO_KHR;
    {
        u32 pm_cnt = 0;
        vkGetPhysicalDeviceSurfacePresentModesKHR(phys_dev_, surface_, &pm_cnt, nullptr);
        std::vector<VkPresentModeKHR> pms(pm_cnt);
        if (pm_cnt > 0) vkGetPhysicalDeviceSurfacePresentModesKHR(phys_dev_, surface_, &pm_cnt, pms.data());
        const auto has = [&](VkPresentModeKHR pm) { return std::find(pms.begin(), pms.end(), pm) != pms.end(); };
        if (!cfg_.vsync && has(VK_PRESENT_MODE_IMMEDIATE_KHR)) chosen_present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        else if (!shows_every_picture() && has(VK_PRESENT_MODE_MAILBOX_KHR)) chosen_present_mode = VK_PRESENT_MODE_MAILBOX_KHR;
    }

    auto sci = vk_init<VkSwapchainCreateInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
    sci.surface = surface_;
    sci.minImageCount = img_count;
    sci.imageFormat = chosen->format;
    sci.imageColorSpace = chosen->colorSpace;
    sci.imageExtent = swapchain_extent_;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode = chosen_present_mode;
    sci.clipped = VK_TRUE;
    // Drivers take over the screen for any window that covers it, unless told not to: Alt+Tab then goes through a black
    // screen, and nothing of Windows can be seen over the game. The fullscreen mode is for those who want that. It goes by
    // the settings and not by the mode of the moment, because a window that was denied it once does not get it back.
    auto exclusive = vk_init<VkSurfaceFullScreenExclusiveInfoEXT>(VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT);
    exclusive.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT;
    if (has_full_screen_exclusive_ && cfg_.window_mode != b2::platform::WindowMode::Fullscreen) sci.pNext = &exclusive;

    if (const VkResult r = vkCreateSwapchainKHR(device_, &sci, nullptr, &swapchain_); r != VK_SUCCESS) {
        swapchain_ = VK_NULL_HANDLE;
        err = driver_error("vkCreateSwapchainKHR", r);
        return false;
    }

    ++swapchain_serial_;
    read_refresh_rate();
    tell_screen_light();

    u32 real_cnt = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &real_cnt, nullptr);
    swapchain_images_.resize(real_cnt);
    vkGetSwapchainImagesKHR(device_, swapchain_, &real_cnt, swapchain_images_.data());

    swapchain_views_.resize(real_cnt, VK_NULL_HANDLE);
    for (u32 i = 0; i < real_cnt; ++i) {
        auto ivci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        ivci.image = swapchain_images_[i];
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = swapchain_format_;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(device_, &ivci, nullptr, &swapchain_views_[i]) != VK_SUCCESS) {
            err = "vkCreateImageView(swapchain) failed";
            return false;
        }
    }
    return true;
}

// What Windows says of the screen that the window is on, with what was chosen in its place
ScreenLight VkContext::read_screen_light() const {
    ScreenLight light;
    light.srgb_gamma = cfg_.hdr_srgb_gamma;
    if (!has_hdr_formats_) return light;
    const SDL_PropertiesID props = SDL_GetWindowProperties(window_);
    if (SDL_GetBooleanProperty(props, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false)) light.signal = cfg_.hdr;
    constexpr float kNitsOfOne = 80;  // In scRGB, the unit of these properties
    const float white = kNitsOfOne * SDL_GetFloatProperty(props, SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT, 1.0f);
    const auto chosen = [](u32 nits, float automatic) { return nits != 0 ? static_cast<float>(nits) : automatic; };
    const float times_white = SDL_GetFloatProperty(props, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 1.0f);
    constexpr float kUsualPeak = 1000;  // For a screen that does not say its own
    light.peak = chosen(cfg_.hdr_peak, times_white > 1 ? white * times_white : kUsualPeak);
    light.picture = chosen(cfg_.hdr_picture, white);
    light.hud = chosen(cfg_.hdr_hud, light.picture);
    return light;
}

void VkContext::tell_screen_light() {
    using b2::platform::Hdr;
    if (cfg_.hdr == Hdr::Off) return;
    const ScreenLight& l = screen_light_;
    if (std::exchange(told_light_, l) != l) {  // Not each time that the size of the window changes
        if (l.signal != Hdr::Off) {
            std::fprintf(stderr, "[b2_gfx] HDR: %s, up to %.0f nits, white at %.0f in the picture and %.0f in the HUD\n", l.signal == Hdr::Hdr10 ? "HDR10" : "scRGB", l.peak, l.picture, l.hud);
        } else {
            std::fprintf(stderr, "[b2_gfx] HDR: off, because %s\n", read_screen_light().signal == Hdr::Off ? "Windows does not have it on for this screen" : "the driver does not offer it");
        }
    }
    if (l.signal != Hdr::Hdr10 || !has_hdr_metadata_) return;
    // Some screens change the picture by what this says. It asks them for nothing, because it is already made for them.
    auto metadata = vk_init<VkHdrMetadataEXT>(VK_STRUCTURE_TYPE_HDR_METADATA_EXT);
    metadata.displayPrimaryRed = {0.708f, 0.292f};  // BT.2020
    metadata.displayPrimaryGreen = {0.170f, 0.797f};
    metadata.displayPrimaryBlue = {0.131f, 0.046f};
    metadata.whitePoint = {0.3127f, 0.3290f};
    metadata.maxLuminance = metadata.maxContentLightLevel = l.peak;
    metadata.maxFrameAverageLightLevel = std::min(l.picture, l.peak);
    vkSetHdrMetadataEXT(device_, 1, &swapchain_, &metadata);
}

void VkContext::read_refresh_rate() {
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_));
    refresh_rate_ = mode ? mode->refresh_rate : 0.0f;
}

void VkContext::destroy_swapchain() {
    if (device_ == VK_NULL_HANDLE) return;
    for (VkImageView iv : swapchain_views_) {
        if (iv != VK_NULL_HANDLE) vkDestroyImageView(device_, iv, nullptr);
    }
    swapchain_views_.clear();
    swapchain_images_.clear();
    if (swapchain_ != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
}

bool VkContext::ensure_swapchain() {
    if (headless_ || device_ == VK_NULL_HANDLE) return false;
    if (swapchain_ != VK_NULL_HANDLE && !swapchain_stale_) return true;

    VkSurfaceCapabilitiesKHR caps{};
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys_dev_, surface_, &caps) != VK_SUCCESS) return false;
    if (caps.currentExtent.width == 0 || caps.currentExtent.height == 0) return false;  // Minimized
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);

    std::lock_guard lk(swapchain_mtx_);
    wait_idle();
    destroy_swapchain();
    std::string err;
    if (!create_swapchain(static_cast<u32>(std::max(w, 1)), static_cast<u32>(std::max(h, 1)), err)) {
        std::fprintf(stderr, "[b2_gfx] ERROR: could not resize the window output: %s\n", err.c_str());
        destroy_swapchain();
        return false;
    }
    swapchain_stale_ = false;
    return true;
}

// Lock-On is Alt and items are on 1-4, so Alt+F4 is easy to hit in a fight: never lose progress without asking.
bool VkContext::confirm_close() {
    std::fprintf(stderr, "[b2_gfx] Window close requested, asking for confirmation.\n");
    std::fflush(stderr);
    const b2::platform::WindowMode mode = window_mode_;
    if (mode == b2::platform::WindowMode::Fullscreen) {
        // In this mode the game minimizes when another window takes the focus, and the question would go with it
        set_window_mode(b2::platform::WindowMode::Borderless);
        // Nothing can be seen over the exclusive screen, which lasts until the swapchain goes. The next frame makes another.
        {
            std::lock_guard lk(swapchain_mtx_);
            wait_idle();
            destroy_swapchain();
        }
        paint_black(window_);  // Or what is behind the game shows through
    }
    constexpr int kQuit = 1;
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, "Keep playing"},
        {0, kQuit, "Quit"},
    };
    SDL_MessageBoxData box{};
    box.flags = SDL_MESSAGEBOX_WARNING;
    box.window = window_;
    box.title = "Quit the game?";
    box.message = "Progress since the last save will be lost.";
    box.numbuttons = static_cast<int>(std::size(buttons));
    box.buttons = buttons;
    int choice = 0;
    if (!SDL_ShowMessageBox(&box, &choice)) return true;  // no dialog available: honour the request
    SDL_FlushEvent(SDL_EVENT_WINDOW_CLOSE_REQUESTED);      // repeated clicks must not reopen it
    if (choice != kQuit && window_mode_ != mode) set_window_mode(mode);
    return choice == kQuit;
}

bool VkContext::poll_events() {
    if (headless_) return true;
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_EVENT_QUIT) {
            std::fprintf(stderr, "[b2_gfx] Quit requested by the console or the system.\n");
            return false;
        }
        if (ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && confirm_close()) return false;
        if (ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) swapchain_stale_ = true;
        if (ev.type == SDL_EVENT_WINDOW_HDR_STATE_CHANGED && has_hdr_formats_ && cfg_.hdr != b2::platform::Hdr::Off) swapchain_stale_ = true;  // Also for a window that goes to another screen
        if (ev.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED) read_refresh_rate();
        if (ev.type == SDL_EVENT_WINDOW_RESIZED && window_mode_ == b2::platform::WindowMode::Fullscreen) {
            // Coming back to another resolution can change the display scale, and Windows then resizes the window as well
            int w = 0, h = 0;
            const SDL_DisplayMode* mode = SDL_GetWindowFullscreenMode(window_);
            if (mode && SDL_GetWindowSize(window_, &w, &h) && (w != mode->w || h != mode->h)) set_window_mode(window_mode_);
        }
        if (ev.type == SDL_EVENT_KEY_DOWN && (ev.key.mod & SDL_KMOD_ALT) &&
            (ev.key.scancode == SDL_SCANCODE_RETURN || ev.key.scancode == SDL_SCANCODE_KP_ENTER)) {
            if (!ev.key.repeat) {
                using b2::platform::WindowMode;
                const WindowMode full = cfg_.window_mode == WindowMode::Window ? WindowMode::Borderless : cfg_.window_mode;
                set_window_mode(window_mode_ == WindowMode::Window ? full : WindowMode::Window);
            }
            continue;  // Enter is also Kick, so the game must not see it
        }
        if (event_taker_ && event_taker_(ev)) continue;
        b2::platform::input_handle_sdl_event(ev, window_);
    }
    return true;
}

VkDeviceSize VkContext::card_memory() const {
    VkDeviceSize most = 0;
    for (u32 i = 0; i < mem_props_.memoryHeapCount; ++i) {
        const VkMemoryHeap& heap = mem_props_.memoryHeaps[i];
        if (heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) most = std::max(most, heap.size);
    }
    return most;
}

u32 VkContext::find_memory_type(u32 type_bits, VkMemoryPropertyFlags props, VkMemoryPropertyFlags without) const {
    for (u32 i = 0; i < mem_props_.memoryTypeCount; ++i) {
        const VkMemoryPropertyFlags flags = mem_props_.memoryTypes[i].propertyFlags;
        if ((type_bits & (1u << i)) && (flags & props) == props && (flags & without) == 0) return i;
    }
    return UINT32_MAX;
}

bool VkContext::import_host_buffer(void* ptr, VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& buf, VkDeviceMemory& mem) const {
    buf = VK_NULL_HANDLE;
    mem = VK_NULL_HANDLE;
    if (host_import_align_ == 0 || !ptr || size == 0) return false;
    if ((reinterpret_cast<std::uintptr_t>(ptr) | size) & (host_import_align_ - 1)) return false;

    constexpr auto kHandleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    auto ptr_props = vk_init<VkMemoryHostPointerPropertiesEXT>(VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT);
    if (vkGetMemoryHostPointerPropertiesEXT(device_, kHandleType, ptr, &ptr_props) != VK_SUCCESS) return false;

    auto ext_ci = vk_init<VkExternalMemoryBufferCreateInfo>(VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO);
    ext_ci.handleTypes = kHandleType;
    auto bci = vk_init<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    bci.pNext = &ext_ci;
    bci.size = size;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device_, &bci, nullptr, &buf) != VK_SUCCESS) {
        buf = VK_NULL_HANDLE;
        return false;
    }

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, buf, &req);
    constexpr VkMemoryPropertyFlags kCoherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const u32 type_bits = req.memoryTypeBits & ptr_props.memoryTypeBits;
    const u32 type = find_memory_type(type_bits, kCoherent);

    auto import = vk_init<VkImportMemoryHostPointerInfoEXT>(VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT);
    import.handleType = kHandleType;
    import.pHostPointer = ptr;
    auto mai = vk_init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    mai.pNext = &import;
    mai.allocationSize = size;
    mai.memoryTypeIndex = type;
    if (type != UINT32_MAX && req.size <= size && vkAllocateMemory(device_, &mai, nullptr, &mem) == VK_SUCCESS) {
        if (vkBindBufferMemory(device_, buf, mem, 0) == VK_SUCCESS) return true;
        vkFreeMemory(device_, mem, nullptr);
    }
    vkDestroyBuffer(device_, buf, nullptr);
    buf = VK_NULL_HANDLE;
    mem = VK_NULL_HANDLE;
    return false;
}

VkImageMemoryBarrier2 image_barrier(VkImage img, VkImageAspectFlags aspect, u32 levels, u32 layers, VkImageLayout old_l, VkImageLayout new_l) {
    auto b = vk_init<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
    b.oldLayout = old_l;
    b.newLayout = new_l;
    b.image = img;
    b.subresourceRange = {aspect, 0, levels, 0, layers};
    return b;
}

void image_barriers(VkCommandBuffer cmd, std::span<const VkImageMemoryBarrier2> barriers) {
    auto dep = vk_init<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dep.imageMemoryBarrierCount = static_cast<u32>(barriers.size());
    dep.pImageMemoryBarriers = barriers.data();
    vkCmdPipelineBarrier2(cmd, &dep);
}

void transition_raw(VkCommandBuffer cmd, VkImage img, VkImageAspectFlags aspect, u32 levels, u32 layers, VkImageLayout old_l, VkImageLayout new_l) {
    if (old_l == new_l) return;
    const VkImageMemoryBarrier2 b = image_barrier(img, aspect, levels, layers, old_l, new_l);
    image_barriers(cmd, {&b, 1});
}

VkResult VkContext::submit(u32 count, const VkSubmitInfo* infos, VkFence fence) {
    std::lock_guard lk(queue_mtx_);
    return vkQueueSubmit(gfx_queue_, count, infos, fence);
}

VkResult VkContext::present(const VkPresentInfoKHR& info) {
    std::lock_guard lk(queue_mtx_);
    return vkQueuePresentKHR(gfx_queue_, &info);
}

void VkContext::wait_idle() {
    std::lock_guard lk(queue_mtx_);
    vkDeviceWaitIdle(device_);
}

VkCommandBuffer VkContext::begin_immediate() {
    auto ai = vk_init<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    ai.commandPool = cmd_pool_;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(device_, &ai, &cmd);
    auto bi = vk_init<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    return cmd;
}

void VkContext::end_immediate(VkCommandBuffer cmd) {
    vkEndCommandBuffer(cmd);
    auto si = vk_init<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    submit(1, &si, VK_NULL_HANDLE);
    wait_idle();
    vkFreeCommandBuffers(device_, cmd_pool_, 1, &cmd);
}

void VkContext::shutdown() {
    if (device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device_);
        destroy_swapchain();
        if (cmd_pool_ != VK_NULL_HANDLE) {
            vkDestroyCommandPool(device_, cmd_pool_, nullptr);
            cmd_pool_ = VK_NULL_HANDLE;
        }
        vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }
    if (surface_ != VK_NULL_HANDLE && instance_ != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(instance_, surface_, nullptr);
        surface_ = VK_NULL_HANDLE;
    }
    if (debug_messenger_ != VK_NULL_HANDLE && instance_ != VK_NULL_HANDLE && vkDestroyDebugUtilsMessengerEXT) {
        vkDestroyDebugUtilsMessengerEXT(instance_, debug_messenger_, nullptr);
        debug_messenger_ = VK_NULL_HANDLE;
    }
    if (instance_ != VK_NULL_HANDLE) {
        vkDestroyInstance(instance_, nullptr);
        instance_ = VK_NULL_HANDLE;
    }
    if (window_) {
        b2::platform::input_shutdown();
        SDL_DestroyWindow(window_);
        window_ = nullptr;
        SDL_Quit();
    }
}

}  // namespace b2::gfx
