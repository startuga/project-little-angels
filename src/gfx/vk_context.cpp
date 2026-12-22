#include "gfx/vk_context.hpp"

#include "platform/host_input.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>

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

bool has_layer(const std::vector<VkLayerProperties>& layers, const char* name) {
    for (const auto& l : layers) {
        if (std::strcmp(l.layerName, name) == 0) return true;
    }
    return false;
}

}  // namespace

VkContext::~VkContext() { shutdown(); }

bool VkContext::create_window(std::string& err) {
    // Shown only once it is in place and in the right mode, so that it does not jump around the screen
    window_ = SDL_CreateWindow(cfg_.title.c_str(), static_cast<int>(cfg_.width), static_cast<int>(cfg_.height),
                               SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN);
    if (!window_) {
        err = std::string("SDL_CreateWindow failed: ") + SDL_GetError();
        return false;
    }
    int num_displays = 0;
    if (SDL_DisplayID* displays = SDL_GetDisplays(&num_displays)) {
        const bool found = cfg_.monitor >= 1 && cfg_.monitor <= static_cast<u32>(num_displays);
        if (!found) std::fprintf(stderr, "[b2_gfx] WARNING: there is no monitor %u, using the main one.\n", cfg_.monitor);
        const SDL_DisplayID display = found ? displays[cfg_.monitor - 1] : SDL_GetPrimaryDisplay();
        const int centered = static_cast<int>(SDL_WINDOWPOS_CENTERED_DISPLAY(display));
        SDL_SetWindowPosition(window_, centered, centered);
        SDL_free(displays);
    }
    set_window_mode(cfg_.window_mode);
    SDL_ShowWindow(window_);
    return true;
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
        SDL_ShowCursor();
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
            const int w = cfg_.fullscreen_width ? static_cast<int>(cfg_.fullscreen_width) : desktop->w;
            const int h = cfg_.fullscreen_height ? static_cast<int>(cfg_.fullscreen_height) : desktop->h;
            if (SDL_GetClosestFullscreenDisplayMode(display, w, h, 0.0f, false, &closest)) wanted = &closest;
            if (!wanted || wanted->w != w || wanted->h != h) {
                std::fprintf(stderr, "[b2_gfx] WARNING: the monitor has no %dx%d mode, using %dx%d.\n", w, h,
                             wanted ? wanted->w : desktop->w, wanted ? wanted->h : desktop->h);
            }
        }
        ok = SDL_SetWindowFullscreenMode(window_, wanted) && SDL_SetWindowFullscreen(window_, true);
        SDL_HideCursor();
    }
    if (!ok) std::fprintf(stderr, "[b2_gfx] WARNING: could not change the window mode: %s\n", SDL_GetError());
}

bool VkContext::init(const VkContextConfig& cfg, std::string& err) {
    cfg_ = cfg;
    headless_ = cfg.headless;
    validation_enabled_ = cfg.enable_validation;

    if (volkInitialize() != VK_SUCCESS) {
        err = "volkInitialize() failed — no Vulkan ICD/loader found on host";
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
    app_info.pApplicationName = "Bayonetta 2 Static Recompilation";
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

    if (vkCreateInstance(&ici, nullptr, &instance_) != VK_SUCCESS) {
        err = "vkCreateInstance(Vulkan 1.3) failed";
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

    // Pick best Vulkan 1.3 discrete GPU
    u32 gpu_cnt = 0;
    vkEnumeratePhysicalDevices(instance_, &gpu_cnt, nullptr);
    if (gpu_cnt == 0) {
        err = "No Vulkan physical devices found";
        return false;
    }
    std::vector<VkPhysicalDevice> gpus(gpu_cnt);
    vkEnumeratePhysicalDevices(instance_, &gpu_cnt, gpus.data());

    int best_score = -1;
    for (VkPhysicalDevice gpu : gpus) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(gpu, &props);
        if (props.apiVersion < VK_API_VERSION_1_3) continue;

        u32 qf_cnt = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &qf_cnt, nullptr);
        std::vector<VkQueueFamilyProperties> qfs(qf_cnt);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &qf_cnt, qfs.data());

        int found_qf = -1;
        for (u32 i = 0; i < qf_cnt; ++i) {
            if (!(qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
            if (!headless_) {
                VkBool32 present = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(gpu, i, surface_, &present);
                if (!present) continue;
            }
            found_qf = static_cast<int>(i);
            break;
        }
        if (found_qf < 0) continue;

        int score = 10;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score += 1000;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score += 100;
        if (score > best_score) {
            best_score = score;
            phys_dev_ = gpu;
            gfx_queue_family_ = static_cast<u32>(found_qf);
            device_name_ = props.deviceName;
        }
    }

    if (phys_dev_ == VK_NULL_HANDLE) {
        err = "No suitable Vulkan 1.3 graphics GPU found";
        return false;
    }

    vkGetPhysicalDeviceMemoryProperties(phys_dev_, &mem_props_);

    u32 dev_ext_cnt = 0;
    vkEnumerateDeviceExtensionProperties(phys_dev_, nullptr, &dev_ext_cnt, nullptr);
    std::vector<VkExtensionProperties> dev_exts(dev_ext_cnt);
    vkEnumerateDeviceExtensionProperties(phys_dev_, nullptr, &dev_ext_cnt, dev_exts.data());

    std::vector<const char*> enabled_dev_exts;
    if (!headless_) enabled_dev_exts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    if (has_extension(dev_exts, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME)) {
        enabled_dev_exts.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
        has_eds3_ = true;
    }
    if (has_extension(dev_exts, VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME)) {
        enabled_dev_exts.push_back(VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME);
        has_vids_ = true;
    }
    if (has_extension(dev_exts, VK_EXT_COLOR_WRITE_ENABLE_EXTENSION_NAME)) {
        enabled_dev_exts.push_back(VK_EXT_COLOR_WRITE_ENABLE_EXTENSION_NAME);
        has_cwe_ = true;
    }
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

    auto feats2 = vk_init<VkPhysicalDeviceFeatures2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
    feats2.features.independentBlend = VK_TRUE;
    feats2.features.samplerAnisotropy = VK_TRUE;
    feats2.features.depthClamp = VK_TRUE;
    feats2.features.depthBounds = VK_TRUE;
    feats2.features.fillModeNonSolid = VK_TRUE;
    feats2.features.multiViewport = VK_TRUE;
    feats2.features.textureCompressionBC = VK_TRUE;
    feats2.features.shaderSampledImageArrayDynamicIndexing = VK_TRUE;
    feats2.features.shaderStorageBufferArrayDynamicIndexing = VK_TRUE;
    feats2.features.shaderUniformBufferArrayDynamicIndexing = VK_TRUE;
    feats2.features.shaderInt64 = VK_TRUE;
    feats2.features.dualSrcBlend = VK_TRUE;
    feats2.features.fragmentStoresAndAtomics = VK_TRUE;
    VkPhysicalDeviceFeatures supported{};
    vkGetPhysicalDeviceFeatures(phys_dev_, &supported);
    has_precise_occlusion_ = (supported.occlusionQueryPrecise == VK_TRUE);
    feats2.features.occlusionQueryPrecise = supported.occlusionQueryPrecise;

    auto vk12 = vk_init<VkPhysicalDeviceVulkan12Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    vk12.descriptorIndexing = VK_TRUE;
    vk12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
    vk12.descriptorBindingPartiallyBound = VK_TRUE;
    vk12.descriptorBindingVariableDescriptorCount = VK_TRUE;
    vk12.runtimeDescriptorArray = VK_TRUE;
    vk12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
    vk12.bufferDeviceAddress = VK_TRUE;
    vk12.timelineSemaphore = VK_TRUE;
    vk12.scalarBlockLayout = VK_TRUE;
    vk12.samplerMirrorClampToEdge = VK_TRUE;

    auto vk13 = vk_init<VkPhysicalDeviceVulkan13Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    vk13.dynamicRendering = VK_TRUE;
    vk13.synchronization2 = VK_TRUE;
    vk13.shaderDemoteToHelperInvocation = VK_TRUE;
    vk13.maintenance4 = VK_TRUE;

    feats2.pNext = &vk12;
    vk12.pNext = &vk13;
    void** tail = &vk13.pNext;

    auto eds3 = vk_init<VkPhysicalDeviceExtendedDynamicState3FeaturesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT);
    if (has_eds3_) {
        eds3.extendedDynamicState3PolygonMode = VK_TRUE;
        eds3.extendedDynamicState3ColorBlendEnable = VK_TRUE;
        eds3.extendedDynamicState3ColorBlendEquation = VK_TRUE;
        eds3.extendedDynamicState3ColorWriteMask = VK_TRUE;
        eds3.extendedDynamicState3DepthClampEnable = VK_TRUE;
        *tail = &eds3;
        tail = &eds3.pNext;
    }

    auto vids = vk_init<VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT);
    if (has_vids_) {
        vids.vertexInputDynamicState = VK_TRUE;
        *tail = &vids;
        tail = &vids.pNext;
    }

    auto pipeline_lib = vk_init<VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT>(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT);
    if (has_pipeline_library_) {
        pipeline_lib.graphicsPipelineLibrary = VK_TRUE;
        *tail = &pipeline_lib;
        tail = &pipeline_lib.pNext;
    }

    const float q_prio = 1.0f;
    auto qci = vk_init<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    qci.queueFamilyIndex = gfx_queue_family_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &q_prio;

    auto dci = vk_init<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    dci.pNext = &feats2;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<u32>(enabled_dev_exts.size());
    dci.ppEnabledExtensionNames = enabled_dev_exts.data();

    if (vkCreateDevice(phys_dev_, &dci, nullptr, &device_) != VK_SUCCESS) {
        err = "vkCreateDevice(Vulkan 1.3) failed";
        return false;
    }
    volkLoadDevice(device_);
    vkGetDeviceQueue(device_, gfx_queue_family_, 0, &gfx_queue_);

    auto cpci = vk_init<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = gfx_queue_family_;
    if (vkCreateCommandPool(device_, &cpci, nullptr, &cmd_pool_) != VK_SUCCESS) {
        err = "vkCreateCommandPool failed";
        return false;
    }

    if (!headless_) {
        if (!create_swapchain(cfg.width, cfg.height, err)) return false;
    }
    b2::platform::input_init(window_);

    std::fprintf(stderr,
                 "[b2_gfx] Vulkan 1.3 ready on \"%s\" (headless=%d, EDS3=%d, VIDS=%d, swapchain=%ux%u)\n",
                 device_name_.c_str(), headless_ ? 1 : 0, has_eds3_ ? 1 : 0, has_vids_ ? 1 : 0,
                 swapchain_extent_.width, swapchain_extent_.height);
    std::fflush(stderr);
    return true;
}

bool VkContext::create_swapchain(u32 w, u32 h, std::string& err) {
    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys_dev_, surface_, &caps);

    u32 fmt_cnt = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys_dev_, surface_, &fmt_cnt, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(fmt_cnt);
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys_dev_, surface_, &fmt_cnt, fmts.data());

    VkSurfaceFormatKHR chosen = fmts[0];
    for (const auto& f : fmts) {
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = f;
            break;
        }
    }
    swapchain_format_ = chosen.format;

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
        else if (has(VK_PRESENT_MODE_MAILBOX_KHR)) chosen_present_mode = VK_PRESENT_MODE_MAILBOX_KHR;
    }

    auto sci = vk_init<VkSwapchainCreateInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
    sci.surface = surface_;
    sci.minImageCount = img_count;
    sci.imageFormat = chosen.format;
    sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent = swapchain_extent_;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode = chosen_present_mode;
    sci.clipped = VK_TRUE;

    if (vkCreateSwapchainKHR(device_, &sci, nullptr, &swapchain_) != VK_SUCCESS) {
        err = "vkCreateSwapchainKHR failed";
        return false;
    }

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

    vkDeviceWaitIdle(device_);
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
    // In fullscreen mode the game minimizes when another window takes the focus, and the question would go with it
    const b2::platform::WindowMode mode = window_mode_;
    if (mode == b2::platform::WindowMode::Fullscreen) set_window_mode(b2::platform::WindowMode::Window);
    constexpr int kQuit = 1;
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, "Keep playing"},
        {0, kQuit, "Quit"},
    };
    SDL_MessageBoxData box{};
    box.flags = SDL_MESSAGEBOX_WARNING;
    box.window = window_;
    box.title = "Quit Bayonetta 2?";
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
        if (ev.type == SDL_EVENT_KEY_DOWN && (ev.key.mod & SDL_KMOD_ALT) &&
            (ev.key.scancode == SDL_SCANCODE_RETURN || ev.key.scancode == SDL_SCANCODE_KP_ENTER)) {
            if (!ev.key.repeat) {
                using b2::platform::WindowMode;
                const WindowMode full = cfg_.window_mode == WindowMode::Window ? WindowMode::Borderless : cfg_.window_mode;
                set_window_mode(window_mode_ == WindowMode::Window ? full : WindowMode::Window);
            }
            continue;  // Enter is also Kick, so the game must not see it
        }
        b2::platform::input_handle_sdl_event(ev, window_);
    }
    return true;
}

u32 VkContext::find_memory_type(u32 type_bits, VkMemoryPropertyFlags props) const {
    for (u32 i = 0; i < mem_props_.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) && (mem_props_.memoryTypes[i].propertyFlags & props) == props) {
            return i;
        }
    }
    return 0;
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
    const bool type_ok = (type_bits & (1u << type)) && (mem_props_.memoryTypes[type].propertyFlags & kCoherent) == kCoherent;

    auto import = vk_init<VkImportMemoryHostPointerInfoEXT>(VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT);
    import.handleType = kHandleType;
    import.pHostPointer = ptr;
    auto mai = vk_init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    mai.pNext = &import;
    mai.allocationSize = size;
    mai.memoryTypeIndex = type;
    if (type_ok && req.size <= size && vkAllocateMemory(device_, &mai, nullptr, &mem) == VK_SUCCESS) {
        if (vkBindBufferMemory(device_, buf, mem, 0) == VK_SUCCESS) return true;
        vkFreeMemory(device_, mem, nullptr);
    }
    vkDestroyBuffer(device_, buf, nullptr);
    buf = VK_NULL_HANDLE;
    mem = VK_NULL_HANDLE;
    return false;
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
    vkQueueSubmit(gfx_queue_, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(gfx_queue_);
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
