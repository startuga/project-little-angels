#include "gfx/upscaler.hpp"

#include "gfx/vk_context.hpp"
#include "platform/upscaler_files.hpp"

#include <vk/ffx_api_vk.h>
#include <ffx_upscale.h>

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <numbers>
#include <utility>

namespace b2::gfx {

namespace {

using platform::DlssModel;
using platform::UpscalerQuality;

struct Library {
    HMODULE module = nullptr;
    Library() = default;
    Library(Library&& o) noexcept : module(std::exchange(o.module, nullptr)) {}
    Library& operator=(Library&&) = delete;
    ~Library() {
        if (module) FreeLibrary(module);
    }
    // Only this file. What it uses comes from its own folder or from Windows.
    bool load(const std::filesystem::path& file, std::string& why) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(file, ec)) {
            why = "the file " + file.filename().string() + " is missing";
            return false;
        }
        module = LoadLibraryExW(std::filesystem::absolute(file, ec).c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (module) return true;
        const DWORD error = GetLastError();
        why = file.filename().string() + (error == ERROR_MOD_NOT_FOUND ? " needs the Microsoft Visual C++ Redistributable (x64), which this PC does not have"
                                                                       : " cannot be loaded, error " + std::to_string(error));
        return false;
    }
    template <typename F>
    bool find(F& function, const char* name) const {
        function = reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(module, name)));
        return function != nullptr;
    }
};

std::string hex(u32 value) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%08x", value);
    return text;
}

// ---- FSR ----

void tell_fsr(u32 type, const wchar_t* message) {
    std::fprintf(stderr, "[b2_gfx] %s: FSR: %ls\n", type == FFX_API_MESSAGE_TYPE_ERROR ? "ERROR" : "WARNING", message);
}

class Fsr final : public Upscaler {
public:
    ~Fsr() override { stop(); }

    bool load(const std::filesystem::path& folder, std::string& why) {
        if (!library_.load(folder / platform::file_of(platform::Upscaler::Fsr)->name, why)) return false;
        if (library_.find(create_, "ffxCreateContext") && library_.find(destroy_, "ffxDestroyContext") && library_.find(query_, "ffxQuery") &&
            library_.find(dispatch_, "ffxDispatch")) {
            return true;
        }
        why = "its file is not the expected one";
        return false;
    }

    bool device_needs(VkInstance, VkPhysicalDevice gpu, std::vector<const char*>& extensions, void*& features) override {
        // It uses these where the card has them, without asking whether they were turned on
        u32 count = 0;
        vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> known(count);
        vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, known.data());
        const bool has_derivatives = std::ranges::any_of(
            known, [](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME) == 0; });
        VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR has_groups{};
        has_groups.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR;
        VkPhysicalDeviceVulkan13Features has13{};
        has13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        if (has_derivatives) has13.pNext = &has_groups;
        VkPhysicalDeviceVulkan12Features has12{};
        has12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        has12.pNext = &has13;
        VkPhysicalDeviceVulkan11Features has11{};
        has11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
        has11.pNext = &has12;
        VkPhysicalDeviceFeatures2 has{};
        has.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        has.pNext = &has11;
        vkGetPhysicalDeviceFeatures2(gpu, &has);
        features_ = {};
        features_.sType = has.sType;
        features_.pNext = &features11_;
        features_.features.shaderInt16 = has.features.shaderInt16;
        features_.features.shaderStorageImageReadWithoutFormat = has.features.shaderStorageImageReadWithoutFormat;
        features_.features.shaderStorageImageWriteWithoutFormat = has.features.shaderStorageImageWriteWithoutFormat;
        features11_ = {};
        features11_.sType = has11.sType;
        features11_.pNext = &features12_;
        features11_.storageBuffer16BitAccess = has11.storageBuffer16BitAccess;
        features12_ = {};
        features12_.sType = has12.sType;
        features12_.pNext = &features13_;
        features12_.shaderFloat16 = has12.shaderFloat16;
        features13_ = {};
        features13_.sType = has13.sType;
        features13_.subgroupSizeControl = has13.subgroupSizeControl;
        features13_.computeFullSubgroups = has13.computeFullSubgroups;
        if (has_derivatives) {
            extensions.push_back(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME);
            derivatives_ = has_groups;
            derivatives_.pNext = nullptr;
            features13_.pNext = &derivatives_;
        }
        features = &features_;
        return true;
    }

    bool start(VkContext& vk, const Setup& setup, std::string& why) override {
        stop();
        backend_ = {};
        backend_.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
        backend_.deviceContext = {vk.device(), vk.physical_device(), vkGetDeviceProcAddr};
        version_ = {};
        version_.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION, &backend_.header};
        version_.version = FFX_UPSCALER_VERSION;
        desc_ = {};
        desc_.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, &version_.header};
        desc_.flags = setup.more_light ? FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE : FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
        desc_.maxRenderSize = {setup.scene.width, setup.scene.height};
        desc_.maxUpscaleSize = {setup.result.width, setup.result.height};
        desc_.fpMessage = &tell_fsr;
        if (const ffxReturnCode_t r = create_(&context_, &desc_.header, nullptr); r != FFX_API_RETURN_OK) {
            context_ = nullptr;
            why = "FSR cannot start, error " + std::to_string(r);
            return false;
        }
        setup_ = setup;
        ffxQueryGetProviderVersion used{};
        used.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
        used_version_ = query_(&context_, &used.header) == FFX_API_RETURN_OK && used.versionName ? used.versionName : "";
        return true;
    }

    void stop() override {
        if (context_) destroy_(&context_, nullptr);
        context_ = nullptr;
    }

    bool draw(VkCommandBuffer cmd, const Picture& p) override {
        const auto resource = [](const Image& i, bool written) {
            FfxApiResource r{};
            r.resource = reinterpret_cast<void*>(i.image);
            r.state = written ? FFX_API_RESOURCE_STATE_UNORDERED_ACCESS : FFX_API_RESOURCE_STATE_COMPUTE_READ;
            r.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
            r.description.format = ffxApiGetSurfaceFormatVK(i.format);
            r.description.width = i.size.width;
            r.description.height = i.size.height;
            r.description.depth = r.description.mipCount = 1;
            r.description.usage = written ? FFX_API_RESOURCE_USAGE_UAV : FFX_API_RESOURCE_USAGE_READ_ONLY;
            return r;
        };
        ffxDispatchDescUpscale d{};
        d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
        d.commandList = cmd;
        d.color = resource(p.color, false);
        d.depth = resource(p.depth, false);
        d.motionVectors = resource(p.motion, false);
        d.output = resource(p.result, true);
        d.jitterOffset = {p.jitter_x, p.jitter_y};
        d.motionVectorScale = {1.0f, 1.0f};
        d.renderSize = {setup_.scene.width, setup_.scene.height};
        d.upscaleSize = {setup_.result.width, setup_.result.height};
        d.frameTimeDelta = p.milliseconds;
        d.preExposure = 1.0f;
        d.reset = p.first;
        d.cameraNear = p.near_plane;
        d.cameraFar = p.far_plane;
        d.cameraFovAngleVertical = p.field_of_view;
        d.viewSpaceToMetersFactor = 1.0f;
        d.flags = setup_.more_light ? 0u : FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
        return dispatch_(&context_, &d.header) == FFX_API_RETURN_OK;
    }

    std::string name() const override { return "FSR " + used_version_; }

private:
    Library library_;
    PfnFfxCreateContext create_ = nullptr;
    PfnFfxDestroyContext destroy_ = nullptr;
    PfnFfxQuery query_ = nullptr;
    PfnFfxDispatch dispatch_ = nullptr;
    VkPhysicalDeviceFeatures2 features_{};
    VkPhysicalDeviceVulkan11Features features11_{};
    VkPhysicalDeviceVulkan12Features features12_{};
    VkPhysicalDeviceVulkan13Features features13_{};
    VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR derivatives_{};
    // The library may look at these for as long as it is started
    ffxCreateContextDescUpscale desc_{};
    ffxCreateContextDescUpscaleVersion version_{};
    ffxCreateBackendVKDesc backend_{};
    ffxContext context_ = nullptr;
    Setup setup_;
    std::string used_version_;
};

// ---- XeSS ----

// The functions of libxess.dll that are used here and what they take, written for this project after the documentation of Intel
namespace xess {

using Handle = struct Context*;
constexpr i32 kSuccess = 0;  // Less than 0 is an error, more is a warning
enum Quality : i32 { kUltraPerformance = 100, kPerformance = 101, kBalanced = 102, kQuality = 103, kNativeAa = 106 };
constexpr u32 kColorsOfScreen = 1u << 6;

struct Version {
    u16 major, minor, patch, reserved;
};
struct Picture {
    VkImageView view;
    VkImage image;
    VkImageSubresourceRange range;
    VkFormat format;
    u32 width, height;
};
static_assert(sizeof(Picture) == 48);
struct Execute {
    Picture color, velocity, depth, exposure, responsive_mask, output;
    float jitter[2], exposure_scale;
    u32 reset, input[2];
    u32 color_base[2], velocity_base[2], depth_base[2], mask_base[2], reserved[2], output_base[2];
};
static_assert(sizeof(Execute) == 6 * 48 + 72);
struct Init {
    u32 output[2];
    i32 quality;
    u32 flags, creation_node_mask, visible_node_mask;
    VkDeviceMemory buffer_memory;
    u64 buffer_offset;
    VkDeviceMemory texture_memory;
    u64 texture_offset;
    VkPipelineCache pipelines;
};
static_assert(sizeof(Init) == 64);

}  // namespace xess

class Xess final : public Upscaler {
public:
    ~Xess() override { stop(); }

    bool load(const std::filesystem::path& folder, std::string& why) {
        if (!library_.load(folder / platform::file_of(platform::Upscaler::Xess)->name, why)) return false;
        if (library_.find(get_version_, "xessGetVersion") && library_.find(instance_extensions_, "xessVKGetRequiredInstanceExtensions") &&
            library_.find(device_extensions_, "xessVKGetRequiredDeviceExtensions") && library_.find(device_features_, "xessVKGetRequiredDeviceFeatures") &&
            library_.find(create_, "xessVKCreateContext") && library_.find(init_, "xessVKInit") && library_.find(execute_, "xessVKExecute") &&
            library_.find(destroy_, "xessDestroyContext") && library_.find(use_old_ratios_, "xessForceLegacyScaleFactors")) {
            return true;
        }
        why = "its file is not the expected one";
        return false;
    }

    std::vector<const char*> instance_extensions() override {
        u32 count = 0, version = 0;
        const char* const* names = nullptr;
        if (instance_extensions_(&count, &names, &version) < xess::kSuccess) return {};
        return {names, names + count};
    }

    bool device_needs(VkInstance instance, VkPhysicalDevice gpu, std::vector<const char*>& extensions, void*& features) override {
        u32 count = 0;
        const char* const* names = nullptr;
        if (device_extensions_(instance, gpu, &count, &names) < xess::kSuccess) return false;
        extensions.assign(names, names + count);
        features = nullptr;
        return device_features_(instance, gpu, &features) >= xess::kSuccess;
    }

    bool start(VkContext& vk, const Setup& setup, std::string& why) override {
        stop();
        if (const i32 r = create_(vk.instance(), vk.physical_device(), vk.device(), &context_); r < xess::kSuccess) {
            context_ = nullptr;
            why = "XeSS cannot start, error " + std::to_string(r);
            return false;
        }
        use_old_ratios_(context_, true);  // "Quality" is 1.5 times as with the others, and not 1.7
        xess::Init init{};
        init.output[0] = setup.result.width;
        init.output[1] = setup.result.height;
        init.quality = quality_of(setup.quality);
        init.flags = setup.more_light ? 0u : xess::kColorsOfScreen;
        if (const i32 r = init_(context_, &init); r < xess::kSuccess) {
            stop();
            why = "XeSS cannot start with this size, error " + std::to_string(r);
            return false;
        }
        setup_ = setup;
        return true;
    }

    void stop() override {
        if (context_) destroy_(context_);
        context_ = nullptr;
    }

    bool draw(VkCommandBuffer cmd, const Picture& p) override {
        const auto picture = [](const Image& i) {
            return xess::Picture{i.view, i.image, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}, i.format, i.size.width, i.size.height};
        };
        xess::Execute e{};
        e.color = picture(p.color);
        e.velocity = picture(p.motion);
        e.depth = picture(p.depth);
        e.output = picture(p.result);
        e.jitter[0] = p.jitter_x;
        e.jitter[1] = p.jitter_y;
        e.exposure_scale = 1.0f;
        e.reset = p.first ? 1u : 0u;
        e.input[0] = setup_.scene.width;
        e.input[1] = setup_.scene.height;
        return execute_(context_, cmd, &e) >= xess::kSuccess;
    }

    std::string name() const override {
        xess::Version v{};
        get_version_(&v);
        return "XeSS " + std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
    }

private:
    static i32 quality_of(UpscalerQuality quality) {
        switch (quality) {
            case UpscalerQuality::NativeAa: return xess::kNativeAa;
            case UpscalerQuality::Balanced: return xess::kBalanced;
            case UpscalerQuality::Performance: return xess::kPerformance;
            case UpscalerQuality::UltraPerformance: return xess::kUltraPerformance;
            default: return xess::kQuality;
        }
    }

    Library library_;
    i32 (*get_version_)(xess::Version*) = nullptr;
    i32 (*instance_extensions_)(u32* count, const char* const** names, u32* least_vulkan) = nullptr;
    i32 (*device_extensions_)(VkInstance, VkPhysicalDevice, u32* count, const char* const** names) = nullptr;
    i32 (*device_features_)(VkInstance, VkPhysicalDevice, void** features) = nullptr;
    i32 (*create_)(VkInstance, VkPhysicalDevice, VkDevice, xess::Handle*) = nullptr;
    i32 (*init_)(xess::Handle, const xess::Init*) = nullptr;
    i32 (*execute_)(xess::Handle, VkCommandBuffer, const xess::Execute*) = nullptr;
    i32 (*destroy_)(xess::Handle) = nullptr;
    i32 (*use_old_ratios_)(xess::Handle, bool) = nullptr;
    xess::Handle context_ = nullptr;
    Setup setup_;
};

// ---- DLSS ----

// The part of NVIDIA's NGX that is used here, written for this project after its documentation. The driver has the library that
// starts DLSS, and it loads the file with DLSS itself.
namespace ngx {

using Result = u32;
constexpr Result kSuccess = 1;
constexpr u32 kVersion = 0x15;  // Of the functions
constexpr u32 kSuperSampling = 1;
constexpr u32 kOtherEngine = 0;
enum Quality : u32 { kPerformance = 0, kBalanced = 1, kQuality = 2, kUltraPerformance = 3, kDlaa = 5 };
enum Flags : u32 { kMoreLight = 1u << 0, kSmallMotion = 1u << 1, kAutoExposure = 1u << 6 };
constexpr const char* kProject = "6c1f7ab2-3d0e-4d9b-9a57-1f5c2be0a441";  // Made up for this project. Programs that NVIDIA does not know need one.

struct Handle {
    u32 id;
};
struct Paths {
    const wchar_t* const* paths;
    u32 count;
};
struct Logging {
    void (*tell)(const char* message, u32 level, u32 feature);
    u32 level;
    bool only_tell;
};
struct Common {
    Paths paths;
    void* internal;
    Logging logging;
};
struct Picture {
    VkImageView view;
    VkImage image;
    VkImageSubresourceRange range;
    VkFormat format;
    u32 width, height;
    u32 kind;  // 0 = image
    bool written;
};
static_assert(offsetof(Picture, kind) == 48);

// The values go through an object of C++, with functions for each type that all have the same name. The compiler of NVIDIA puts those
// in its table from the last to the first, which another compiler would not do, so the table is used by hand.
class Values {
public:
    enum Entry { kSetPointer = 0, kSetInt = 3, kSetUint = 4, kSetFloat = 6, kSetU64 = 7, kGetInt = 11, kGetUint = 12, kGetFloat = 14 };
    void set(const char* name, void* value) { call<void, void*>(kSetPointer, name, value); }
    void set(const char* name, i32 value) { call<void, i32>(kSetInt, name, value); }
    void set(const char* name, u32 value) { call<void, u32>(kSetUint, name, value); }
    void set(const char* name, float value) { call<void, float>(kSetFloat, name, value); }
    bool get(const char* name, i32& value) { return call<Result, i32*>(kGetInt, name, &value) == kSuccess; }
    bool get(const char* name, u32& value) { return call<Result, u32*>(kGetUint, name, &value) == kSuccess; }
    bool get(const char* name, float& value) { return call<Result, float*>(kGetFloat, name, &value) == kSuccess; }

private:
    template <typename R, typename T>
    R call(Entry entry, const char* name, T value) {
        return reinterpret_cast<R (*)(Values*, const char*, T)>(table_[entry])(this, name, value);
    }
    void** table_;
};

}  // namespace ngx

class Dlss final : public Upscaler {
public:
    ~Dlss() override {
        stop();
        if (values_) destroy_values_(values_);
        if (device_ != VK_NULL_HANDLE) shutdown_();
    }

    bool load(const std::filesystem::path& folder, std::string& why) {
        folder_ = folder.wstring();
        std::error_code ec;
        if (!std::filesystem::is_regular_file(folder / platform::file_of(platform::Upscaler::Dlss)->name, ec)) {
            why = "the file nvngx_dlss.dll is missing";
            return false;
        }
        wchar_t driver[MAX_PATH] = {};
        DWORD size = sizeof(driver);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore", L"FullPath", RRF_RT_REG_SZ, nullptr, driver, &size) != ERROR_SUCCESS) {
            why = "it needs an NVIDIA GeForce RTX and its driver";
            return false;
        }
        if (!library_.load(std::filesystem::path(driver) / "_nvngx.dll", why)) return false;
        if (library_.find(extensions_, "NVSDK_NGX_VULKAN_RequiredExtensions") && library_.find(init_, "NVSDK_NGX_VULKAN_Init_ProjectID_Ext") &&
            library_.find(shutdown_, "NVSDK_NGX_VULKAN_Shutdown") && library_.find(capabilities_, "NVSDK_NGX_VULKAN_GetCapabilityParameters") &&
            library_.find(destroy_values_, "NVSDK_NGX_VULKAN_DestroyParameters") && library_.find(create_, "NVSDK_NGX_VULKAN_CreateFeature1") &&
            library_.find(evaluate_, "NVSDK_NGX_VULKAN_EvaluateFeature") && library_.find(release_, "NVSDK_NGX_VULKAN_ReleaseFeature")) {
            return true;
        }
        why = "the NVIDIA driver is too old";
        return false;
    }

    std::vector<const char*> instance_extensions() override {
        needed_extensions();
        return instance_;
    }

    bool device_needs(VkInstance, VkPhysicalDevice, std::vector<const char*>& extensions, void*& features) override {
        if (!needed_extensions()) return false;
        extensions = device_extensions_;
        features12_ = {};
        features12_.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        features12_.bufferDeviceAddress = VK_TRUE;
        features = &features12_;
        return true;
    }

    bool start(VkContext& vk, const Setup& setup, std::string& why) override {
        stop();
        if (!values_) {
            const wchar_t* const paths[] = {folder_.c_str()};
            const ngx::Common common{{paths, 1}, nullptr, {nullptr, 0, true}};
            std::error_code ec;
            const std::filesystem::path logs = std::filesystem::temp_directory_path(ec);  // Where it writes, if told so in Windows
            const ngx::Result r = init_(ngx::kProject, ngx::kOtherEngine, "1.0", logs.c_str(), vk.instance(), vk.physical_device(), vk.device(), vkGetInstanceProcAddr,
                                        vkGetDeviceProcAddr, ngx::kVersion, &common);
            if (r != ngx::kSuccess) {
                why = "DLSS cannot start, error " + hex(r);
                return false;
            }
            device_ = vk.device();
            if (const ngx::Result got = capabilities_(&values_); got != ngx::kSuccess || !values_) {
                values_ = nullptr;
                why = "DLSS cannot start, error " + hex(got);
                return false;
            }
        }
        // Whether the table is the expected one
        i32 whole = 0;
        float part = 0;
        u32 bits = 0;
        values_->set("Width", 1280u);
        values_->set("Sharpness", 0.25f);
        if (!values_->get("Width", bits) || bits != 1280 || !values_->get("Sharpness", part) || part != 0.25f) {
            why = "the NVIDIA driver is not one that this version knows";
            return false;
        }
        if (!values_->get("SuperSampling.Available", whole) || whole == 0) {
            i32 old = 0;
            values_->get("SuperSampling.NeedsUpdatedDriver", old);
            values_->get("SuperSampling.FeatureInitResult", bits);
            why = old ? "DLSS needs a newer NVIDIA driver" : "this graphics card has no DLSS, error " + hex(bits);
            return false;
        }
        values_->set("CreationNodeMask", 1u);
        values_->set("VisibilityNodeMask", 1u);
        values_->set("Width", setup.scene.width);
        values_->set("Height", setup.scene.height);
        values_->set("OutWidth", setup.result.width);
        values_->set("OutHeight", setup.result.height);
        values_->set("PerfQualityValue", static_cast<i32>(quality_of(setup.quality)));
        values_->set("DLSS.Feature.Create.Flags", static_cast<i32>(ngx::kSmallMotion | (setup.more_light ? ngx::kMoreLight | ngx::kAutoExposure : 0u)));
        values_->set("DLSS.Enable.Output.Subrects", 0);
        values_->set(model_value(setup.quality), model_number(setup.model));
        VkCommandBuffer cmd = vk.begin_immediate();
        const ngx::Result r = create_(device_, cmd, ngx::kSuperSampling, values_, &feature_);
        vk.end_immediate(cmd);
        if (r != ngx::kSuccess) {
            feature_ = nullptr;
            why = "DLSS cannot start with this size, error " + hex(r);
            return false;
        }
        setup_ = setup;
        return true;
    }

    void stop() override {
        if (feature_) release_(feature_);
        feature_ = nullptr;
    }

    bool draw(VkCommandBuffer cmd, const Picture& p) override {
        const auto picture = [](const Image& i, bool written) {
            return ngx::Picture{i.view, i.image, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}, i.format, i.size.width, i.size.height, 0, written};
        };
        ngx::Picture color = picture(p.color, false), depth = picture(p.depth, false), motion = picture(p.motion, false), result = picture(p.result, true);
        values_->set("Color", static_cast<void*>(&color));
        values_->set("Depth", static_cast<void*>(&depth));
        values_->set("MotionVectors", static_cast<void*>(&motion));
        values_->set("Output", static_cast<void*>(&result));
        values_->set("Jitter.Offset.X", p.jitter_x);
        values_->set("Jitter.Offset.Y", p.jitter_y);
        values_->set("Sharpness", 0.0f);
        values_->set("Reset", p.first ? 1 : 0);
        values_->set("MV.Scale.X", 1.0f);
        values_->set("MV.Scale.Y", 1.0f);
        values_->set("DLSS.Render.Subrect.Dimensions.Width", setup_.scene.width);
        values_->set("DLSS.Render.Subrect.Dimensions.Height", setup_.scene.height);
        values_->set("DLSS.Pre.Exposure", 1.0f);
        values_->set("DLSS.Exposure.Scale", 1.0f);
        values_->set("FrameTimeDeltaInMsec", p.milliseconds);
        return evaluate_(cmd, feature_, values_, nullptr) == ngx::kSuccess;
    }

    std::string name() const override {
        // The driver can use a newer one than that of the file
        const std::string model = setup_.model == DlssModel::Automatic ? "" : std::string(" with model ") + " JKLM"[static_cast<usize>(setup_.model)];
        const std::wstring file = folder_ + L"\\nvngx_dlss.dll";
        std::vector<u8> info(GetFileVersionInfoSizeW(file.c_str(), nullptr));
        VS_FIXEDFILEINFO* version = nullptr;
        UINT size = 0;
        if (info.empty() || !GetFileVersionInfoW(file.c_str(), 0, static_cast<DWORD>(info.size()), info.data()) ||
            !VerQueryValueW(info.data(), L"\\", reinterpret_cast<void**>(&version), &size) || !version) {
            return "DLSS" + model;
        }
        return "DLSS " + std::to_string(HIWORD(version->dwFileVersionMS)) + "." + std::to_string(LOWORD(version->dwFileVersionMS)) + "." + std::to_string(HIWORD(version->dwFileVersionLS)) +
               model;
    }

private:
    static ngx::Quality quality_of(UpscalerQuality quality) {
        switch (quality) {
            case UpscalerQuality::NativeAa: return ngx::kDlaa;
            case UpscalerQuality::Balanced: return ngx::kBalanced;
            case UpscalerQuality::Performance: return ngx::kPerformance;
            case UpscalerQuality::UltraPerformance: return ngx::kUltraPerformance;
            default: return ngx::kQuality;
        }
    }
    // NVIDIA calls the models "render presets". Each quality has a value for its own, and one that DLSS does not know is as 0.
    static const char* model_value(UpscalerQuality quality) {
        switch (quality) {
            case UpscalerQuality::NativeAa: return "DLSS.Hint.Render.Preset.DLAA";
            case UpscalerQuality::Balanced: return "DLSS.Hint.Render.Preset.Balanced";
            case UpscalerQuality::Performance: return "DLSS.Hint.Render.Preset.Performance";
            case UpscalerQuality::UltraPerformance: return "DLSS.Hint.Render.Preset.UltraPerformance";
            default: return "DLSS.Hint.Render.Preset.Quality";
        }
    }
    static u32 model_number(DlssModel model) {
        switch (model) {
            case DlssModel::J: return 10;
            case DlssModel::K: return 11;
            case DlssModel::L: return 12;
            case DlssModel::M: return 13;
            default: return 0;  // NVIDIA chooses
        }
    }
    bool needed_extensions() {
        u32 of_instance = 0, of_device = 0;
        const char **instance_names = nullptr, **device_names = nullptr;
        if (extensions_(&of_instance, &instance_names, &of_device, &device_names) != ngx::kSuccess) return false;
        instance_.assign(instance_names, instance_names + of_instance);
        device_extensions_.assign(device_names, device_names + of_device);
        return true;
    }

    std::wstring folder_;
    Library library_;
    ngx::Result (*extensions_)(u32*, const char***, u32*, const char***) = nullptr;
    ngx::Result (*init_)(const char* project, u32 engine, const char* engine_version, const wchar_t* folder, VkInstance, VkPhysicalDevice, VkDevice,
                         PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, u32 version, const ngx::Common*) = nullptr;
    ngx::Result (*shutdown_)() = nullptr;
    ngx::Result (*capabilities_)(ngx::Values**) = nullptr;
    ngx::Result (*destroy_values_)(ngx::Values*) = nullptr;
    ngx::Result (*create_)(VkDevice, VkCommandBuffer, u32 feature, ngx::Values*, ngx::Handle**) = nullptr;
    ngx::Result (*evaluate_)(VkCommandBuffer, const ngx::Handle*, const ngx::Values*, void* progress) = nullptr;
    ngx::Result (*release_)(ngx::Handle*) = nullptr;
    std::vector<const char*> instance_, device_extensions_;
    VkPhysicalDeviceVulkan12Features features12_{};
    VkDevice device_ = VK_NULL_HANDLE;
    ngx::Values* values_ = nullptr;
    ngx::Handle* feature_ = nullptr;
    Setup setup_;
};

template <typename T>
std::unique_ptr<Upscaler> loaded(const std::filesystem::path& folder, std::string& why) {
    auto library = std::make_unique<T>();
    if (!library->load(folder, why)) return nullptr;
    return library;
}

float halton(u64 index, u32 base) {
    float result = 0, part = 1;
    for (; index > 0; index /= base) {
        part /= static_cast<float>(base);
        result += part * static_cast<float>(index % base);
    }
    return result;
}

}  // namespace

std::unique_ptr<Upscaler> Upscaler::load(platform::Upscaler which, const std::filesystem::path& folder, std::string& why) {
    switch (which) {
        case platform::Upscaler::Dlss: return loaded<Dlss>(folder, why);
        case platform::Upscaler::Fsr: return loaded<Fsr>(folder, why);
        case platform::Upscaler::Xess: return loaded<Xess>(folder, why);
        default: return nullptr;
    }
}

float Upscaler::ratio(UpscalerQuality quality) {
    switch (quality) {
        case UpscalerQuality::NativeAa: return 1.0f;
        case UpscalerQuality::Balanced: return 1.7f;
        case UpscalerQuality::Performance: return 2.0f;
        case UpscalerQuality::UltraPerformance: return 3.0f;
        default: return 1.5f;
    }
}

Upscaler::Jitter Upscaler::jitter(u64 picture, float ratio) {
    // Eight for each pixel of the result, as all three ask for
    const u64 index = picture % static_cast<u64>(std::ceil(8.0f * ratio * ratio)) + 1;
    return {halton(index, 2) - 0.5f, halton(index, 3) - 0.5f};
}

}  // namespace b2::gfx
