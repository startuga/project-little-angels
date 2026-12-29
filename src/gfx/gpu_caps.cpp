#include "gfx/gpu_caps.hpp"

#include <algorithm>

namespace b2::gfx {

namespace {

template <typename Features>
struct Feature {
    const char* name;
    VkBool32 Features::*member;
};

#define B2_FEATURE(type, name) {#name, &type::name}

constexpr Feature<VkPhysicalDeviceFeatures> kNeeded[] = {
    B2_FEATURE(VkPhysicalDeviceFeatures, independentBlend),
    B2_FEATURE(VkPhysicalDeviceFeatures, textureCompressionBC),
    B2_FEATURE(VkPhysicalDeviceFeatures, shaderSampledImageArrayDynamicIndexing),
};
constexpr Feature<VkPhysicalDeviceFeatures> kOptional[] = {
    B2_FEATURE(VkPhysicalDeviceFeatures, depthBiasClamp),
    B2_FEATURE(VkPhysicalDeviceFeatures, depthBounds),
    B2_FEATURE(VkPhysicalDeviceFeatures, depthClamp),
    B2_FEATURE(VkPhysicalDeviceFeatures, dualSrcBlend),
    B2_FEATURE(VkPhysicalDeviceFeatures, fillModeNonSolid),
    B2_FEATURE(VkPhysicalDeviceFeatures, largePoints),
    B2_FEATURE(VkPhysicalDeviceFeatures, occlusionQueryPrecise),
    B2_FEATURE(VkPhysicalDeviceFeatures, samplerAnisotropy),
    B2_FEATURE(VkPhysicalDeviceFeatures, shaderStorageImageArrayDynamicIndexing),
    B2_FEATURE(VkPhysicalDeviceFeatures, shaderStorageImageExtendedFormats),
    B2_FEATURE(VkPhysicalDeviceFeatures, wideLines),
};
constexpr Feature<VkPhysicalDeviceVulkan12Features> kNeeded12[] = {
    B2_FEATURE(VkPhysicalDeviceVulkan12Features, descriptorBindingPartiallyBound),
    B2_FEATURE(VkPhysicalDeviceVulkan12Features, descriptorBindingSampledImageUpdateAfterBind),
    B2_FEATURE(VkPhysicalDeviceVulkan12Features, descriptorBindingUpdateUnusedWhilePending),
    B2_FEATURE(VkPhysicalDeviceVulkan12Features, samplerMirrorClampToEdge),
};
constexpr Feature<VkPhysicalDeviceVulkan13Features> kNeeded13[] = {
    B2_FEATURE(VkPhysicalDeviceVulkan13Features, dynamicRendering),
    B2_FEATURE(VkPhysicalDeviceVulkan13Features, maintenance4),
    B2_FEATURE(VkPhysicalDeviceVulkan13Features, shaderDemoteToHelperInvocation),
    B2_FEATURE(VkPhysicalDeviceVulkan13Features, synchronization2),
};

#undef B2_FEATURE

template <typename Features, std::size_t N>
void add_missing(std::string& names, const Features& supported, const Feature<Features> (&needed)[N]) {
    for (const auto& f : needed) {
        if (!(supported.*f.member)) names += (names.empty() ? "" : ", ") + std::string(f.name);
    }
}

template <typename Features, std::size_t N>
void turn_on(Features& features, const Feature<Features> (&needed)[N]) {
    for (const auto& f : needed) features.*f.member = VK_TRUE;
}

std::string version_text(u32 version) {
    return std::to_string(VK_API_VERSION_MAJOR(version)) + "." + std::to_string(VK_API_VERSION_MINOR(version));
}

GpuCaps query_gpu(VkPhysicalDevice gpu) {
    GpuCaps caps;
    caps.device = gpu;
    vkGetPhysicalDeviceProperties(gpu, &caps.props);
    vkGetPhysicalDeviceFeatures(gpu, &caps.features);
    if (caps.props.apiVersion < VK_API_VERSION_1_3) return caps;

    caps.props12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES;
    VkPhysicalDeviceProperties2 props2{};
    props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props2.pNext = &caps.props12;
    vkGetPhysicalDeviceProperties2(gpu, &props2);

    caps.features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    caps.features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    caps.features12.pNext = &caps.features13;
    VkPhysicalDeviceFeatures2 features2{};
    features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features2.pNext = &caps.features12;
    vkGetPhysicalDeviceFeatures2(gpu, &features2);
    caps.features12.pNext = nullptr;  // It would point into this copy of the struct
    return caps;
}

}  // namespace

std::vector<GpuCaps> query_gpus(VkInstance instance, const std::function<bool(VkPhysicalDevice, u32 family)>& can_show) {
    u32 count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());

    std::vector<GpuCaps> gpus;
    for (VkPhysicalDevice device : devices) {
        GpuCaps caps = query_gpu(device);
        u32 family_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count, nullptr);
        std::vector<VkQueueFamilyProperties> families(family_count);
        vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count, families.data());
        u32 family = 0;
        while (family < family_count && !((families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) && can_show(device, family))) ++family;
        caps.shows_window = family < family_count;
        caps.queue_family = family;
        gpus.push_back(caps);
    }
    return gpus;
}

std::string gpu_problem(const GpuCaps& gpu) {
    if (gpu.props.apiVersion < VK_API_VERSION_1_3) {
        return "its driver has Vulkan " + version_text(gpu.props.apiVersion) + ", and the game needs 1.3";
    }
    std::string missing;
    add_missing(missing, gpu.features, kNeeded);
    add_missing(missing, gpu.features12, kNeeded12);
    add_missing(missing, gpu.features13, kNeeded13);

    const auto& l = gpu.props.limits;
    const auto& l12 = gpu.props12;
    const struct {
        const char* name;
        u32 has, needs;
    } limits[] = {
        {"maxPerStageDescriptorUniformBuffers", l.maxPerStageDescriptorUniformBuffers, kUniformBuffersPerStage},
        {"maxPerStageDescriptorUpdateAfterBindUniformBuffers", l12.maxPerStageDescriptorUpdateAfterBindUniformBuffers, kUniformBuffersPerStage},
        {"maxUniformBufferRange", l.maxUniformBufferRange, kUniformBufferRange},
        {"maxPerStageDescriptorUpdateAfterBindSampledImages", l12.maxPerStageDescriptorUpdateAfterBindSampledImages, kBindlessTextureBindings * kMaxBindlessTextures},
        {"maxDescriptorSetUpdateAfterBindSampledImages", l12.maxDescriptorSetUpdateAfterBindSampledImages, kBindlessTextureBindings * kMaxBindlessTextures},
        {"maxPerStageDescriptorUpdateAfterBindSamplers", l12.maxPerStageDescriptorUpdateAfterBindSamplers, kMaxBindlessSamplers},
        {"maxDescriptorSetUpdateAfterBindSamplers", l12.maxDescriptorSetUpdateAfterBindSamplers, kMaxBindlessSamplers},
    };
    for (const auto& limit : limits) {
        if (limit.has >= limit.needs) continue;
        missing += (missing.empty() ? "" : ", ") + std::string(limit.name) + " " + std::to_string(limit.needs);
    }
    if (!missing.empty()) return "it lacks functions that the game needs (" + missing + ")";
    if (!gpu.shows_window) return "it cannot draw in a window";
    return {};
}

int gpu_score(const GpuCaps& gpu) {
    // Vulkan on top of Direct3D 12, which Windows can offer next to the real driver of the same card
    if (gpu.props12.driverID == VK_DRIVER_ID_MESA_DOZEN) return 1;
    switch (gpu.props.deviceType) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 4;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 3;
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return 0;
        default: return 2;
    }
}

std::string no_gpu_message(const std::vector<GpuCaps>& gpus) {
    if (gpus.empty()) {
        return "This PC has no Vulkan driver, and the game draws with Vulkan 1.3.\n\n"
               "Install the newest driver of your graphics card, from the website of NVIDIA, AMD or Intel, and try again.";
    }
    std::string text = "The game cannot run on the graphics card of this PC.\n";
    for (const auto& gpu : gpus) text += "\n" + std::string(gpu.props.deviceName) + ": " + gpu_problem(gpu) + ".\n";
    return text + "\nInstall its newest driver, from the website of NVIDIA, AMD or Intel, and try again. "
                  "If that does not help, the game needs a newer graphics card.";
}

std::string no_vulkan_message(VkResult result) {
    const bool no_driver = result == VK_ERROR_INCOMPATIBLE_DRIVER || result == VK_ERROR_EXTENSION_NOT_PRESENT;
    return no_driver ? no_gpu_message({}) : driver_error("vkCreateInstance", result);
}

std::string driver_error(const char* call, VkResult result) {
    return "The driver of the graphics card failed to start (" + std::string(call) + ", error " + std::to_string(result) + ").\n\n"
           "Restart the PC. If that does not help, install the newest driver of the graphics card.";
}

std::string check_this_pc() {
    if (volkInitialize() != VK_SUCCESS) return no_gpu_message({});
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_3;
    const char* const extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = 2;
    info.ppEnabledExtensionNames = extensions;
    VkInstance instance = VK_NULL_HANDLE;
    if (const VkResult r = vkCreateInstance(&info, nullptr, &instance); r != VK_SUCCESS) return no_vulkan_message(r);
    volkLoadInstanceOnly(instance);
    const std::vector<GpuCaps> gpus = query_gpus(instance, [](VkPhysicalDevice gpu, u32 family) {
        return vkGetPhysicalDeviceWin32PresentationSupportKHR(gpu, family) == VK_TRUE;
    });
    vkDestroyInstance(instance, nullptr);
    const bool good = std::ranges::any_of(gpus, [](const GpuCaps& gpu) { return gpu_problem(gpu).empty(); });
    return good ? std::string() : no_gpu_message(gpus);
}

VkPhysicalDeviceFeatures enabled_features(const GpuCaps& gpu) {
    VkPhysicalDeviceFeatures features{};
    turn_on(features, kNeeded);
    for (const auto& f : kOptional) features.*f.member = gpu.features.*f.member;
    return features;
}

VkPhysicalDeviceVulkan12Features enabled_features12() {
    VkPhysicalDeviceVulkan12Features features{};
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    turn_on(features, kNeeded12);
    return features;
}

VkPhysicalDeviceVulkan13Features enabled_features13() {
    VkPhysicalDeviceVulkan13Features features{};
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    turn_on(features, kNeeded13);
    return features;
}

}  // namespace b2::gfx
