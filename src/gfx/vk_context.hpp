#pragma once

#include "common/product.hpp"
#include "common/types.hpp"
#include "platform/settings.hpp"

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <volk.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

struct SDL_Window;
union SDL_Event;

namespace b2::gfx {

class Upscaler;

// Zero-initialize any Vulkan struct with sType set (clean under -Wmissing-field-initializers).
template <typename T>
constexpr T vk_init(VkStructureType st) {
    T s{};
    s.sType = st;
    return s;
}

// Everything after a barrier waits for everything before it
VkImageMemoryBarrier2 image_barrier(VkImage img, VkImageAspectFlags aspect, u32 levels, u32 layers, VkImageLayout old_l, VkImageLayout new_l);
void image_barriers(VkCommandBuffer cmd, std::span<const VkImageMemoryBarrier2> barriers);
void transition_raw(VkCommandBuffer cmd, VkImage img, VkImageAspectFlags aspect, u32 levels, u32 layers, VkImageLayout old_l, VkImageLayout new_l);

// How bright the window shows the pictures, in nits
struct ScreenLight {
    b2::platform::Hdr signal = b2::platform::Hdr::Off;  // How the window takes them now. Off also when Windows has HDR off for its screen.
    float peak = 0;     // The brightest that the screen can show
    float picture = 0;  // White in what the game draws
    float hud = 0;      // White in what it draws over it
    bool srgb_gamma = false;
    bool operator==(const ScreenLight&) const = default;
};

struct VkContextConfig {
    b2::platform::WindowMode window_mode = b2::platform::WindowMode::Window;
    u32 width = 0;  // Of the window, or of the monitor in fullscreen mode; 0 = automatic
    u32 height = 0;
    u32 monitor = 1;  // 1 = main monitor
    bool vsync = true;
    bool every_picture = false;  // With vsync, none is left out when they come faster than the screen takes them
    b2::platform::Hdr hdr = b2::platform::Hdr::Off;
    u32 hdr_peak = 0, hdr_picture = 0, hdr_hud = 0;  // Nits, or 0 for the ones of Windows
    bool hdr_srgb_gamma = false;
    bool headless = false;
    bool enable_validation = false;
    std::vector<Upscaler*> upscalers;  // What they take is turned on too, if the graphics card has it. The first one matters most.
    std::string title = kProductName;
};

class VkContext {
public:
    VkContext() = default;
    ~VkContext();

    VkContext(const VkContext&) = delete;
    VkContext& operator=(const VkContext&) = delete;

    // `err` is a text for the player.
    bool init(const VkContextConfig& cfg, std::string& err);
    void shutdown();

    bool is_initialized() const { return device_ != VK_NULL_HANDLE; }
    bool is_headless() const { return headless_; }
    // Returns false when the game must exit: the user closed the window and confirmed it, or SDL asked to quit (Ctrl+C).
    bool poll_events();
    // Gets every event before the game. What it answers `true` to does not reach the game.
    void set_event_taker(std::function<bool(const SDL_Event&)> taker) { event_taker_ = std::move(taker); }

    // What the user can change while playing. No other thread can be using the swapchain.
    void set_vsync(bool on);
    void set_every_picture(bool on);
    void set_light(b2::platform::Hdr hdr, u32 peak, u32 picture, u32 hud, bool srgb_gamma);  // As in the configuration
    void change_window(b2::platform::WindowMode mode, u32 width, u32 height, u32 monitor);
    void show_cursor(bool always);  // Also over the whole monitor

    SDL_Window* window() const { return window_; }
    VkInstance instance() const { return instance_; }
    VkPhysicalDevice physical_device() const { return phys_dev_; }
    VkDevice device() const { return device_; }
    u32 graphics_queue_family() const { return gfx_queue_family_; }
    VkCommandPool command_pool() const { return cmd_pool_; }

    // The only ways to use the queue. Any thread can.
    VkResult submit(u32 count, const VkSubmitInfo* infos, VkFence fence);
    VkResult present(const VkPresentInfoKHR& info);
    void wait_idle();

    VkSwapchainKHR swapchain() const { return swapchain_; }
    VkFormat swapchain_format() const { return swapchain_format_; }
    VkExtent2D swapchain_extent() const { return swapchain_extent_; }
    // It changes with the swapchain. Without HDR both whites are the same.
    const ScreenLight& screen_light() const { return screen_light_; }
    const std::vector<VkImage>& swapchain_images() const { return swapchain_images_; }
    const std::vector<VkImageView>& swapchain_views() const { return swapchain_views_; }

    // What was turned on. See gpu_caps.hpp for the ones that may be missing.
    const VkPhysicalDeviceFeatures& features() const { return features_; }
    const VkPhysicalDeviceLimits& limits() const { return limits_; }
    bool image_format_has(VkFormat format, VkFormatFeatureFlags needed) const;
    // Shaders can be compiled on their own and linked into a pipeline at once
    bool has_pipeline_library() const { return has_pipeline_library_; }
    const std::string& device_name() const { return device_name_; }
    bool can_run(const Upscaler& u) const { return std::ranges::find(usable_upscalers_, &u) != usable_upscalers_.end(); }  // One of those in the configuration

    // The first memory type in `type_bits` that has all of `props` and none of `without`, or UINT32_MAX.
    VkDeviceSize card_memory() const;  // The largest part that belongs to the graphics card
    u32 find_memory_type(u32 type_bits, VkMemoryPropertyFlags props, VkMemoryPropertyFlags without = 0) const;

    // Creates a buffer whose storage is `ptr` itself, so later CPU writes reach the GPU without a copy.
    // Fails when VK_EXT_external_memory_host is missing or ptr / size are not aligned (4 KiB on most GPUs).
    bool import_host_buffer(void* ptr, VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& buf, VkDeviceMemory& mem) const;

    // Prints why the game cannot go on and, when it has a window, also shows it in a dialog.
    void show_error(const std::string& message) const;

    // Makes the swapchain match the window, recreating it if a resize made it stale. False while minimized.
    bool ensure_swapchain();
    void mark_swapchain_stale() { swapchain_stale_ = true; }
    // For a thread other than the one of the window, which holds it while it uses the swapchain
    std::mutex& swapchain_mutex() { return swapchain_mtx_; }
    bool can_show() const { return swapchain_ != VK_NULL_HANDLE && !swapchain_stale_; }
    u32 swapchain_serial() const { return swapchain_serial_; }  // Another number for each swapchain, from 1 on
    bool shows_every_picture() const { return cfg_.vsync && cfg_.every_picture; }
    float refresh_rate() const { return refresh_rate_; }  // Of the monitor with the window. 0 if it is not known.

    // One-shot command buffer helper for uploads/transitions
    VkCommandBuffer begin_immediate();
    void end_immediate(VkCommandBuffer cmd);

private:
    bool create_window(std::string& err);
    u32 wanted_display() const;  // That of the monitor in the configuration
    void window_size(u32 display, int& w, int& h) const;  // In the window mode, without the borders
    void place_window(u32 display, int w, int h);  // In the middle of it
    bool pick_gpu(std::string& err);
    void set_window_mode(b2::platform::WindowMode mode);
    void update_cursor();
    bool create_swapchain(u32 w, u32 h, std::string& err);
    void destroy_swapchain();
    ScreenLight read_screen_light() const;
    void tell_screen_light();  // In the log and to the screen

    VkContextConfig cfg_;
    b2::platform::WindowMode window_mode_ = b2::platform::WindowMode::Window;
    int windowed_x_ = 0, windowed_y_ = 0, windowed_w_ = 0, windowed_h_ = 0;  // Kept while in a full-screen mode
    bool cursor_always_ = false;
    std::function<bool(const SDL_Event&)> event_taker_;
    bool headless_ = false;
    bool validation_enabled_ = false;
    SDL_Window* window_ = nullptr;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT debug_messenger_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice phys_dev_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties mem_props_{};
    std::string device_name_;

    u32 gfx_queue_family_ = 0;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue gfx_queue_ = VK_NULL_HANDLE;
    VkCommandPool cmd_pool_ = VK_NULL_HANDLE;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapchain_format_ = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D swapchain_extent_{1280, 720};
    ScreenLight screen_light_;
    std::optional<ScreenLight> told_light_;
    bool confirm_close();
    void read_refresh_rate();

    std::atomic<bool> swapchain_stale_ = false;
    std::atomic<float> refresh_rate_ = 0.0f;
    u32 swapchain_serial_ = 0;
    std::mutex queue_mtx_, swapchain_mtx_;
    std::vector<VkImage> swapchain_images_;
    std::vector<VkImageView> swapchain_views_;

    VkPhysicalDeviceFeatures features_{};
    VkPhysicalDeviceLimits limits_{};
    bool has_pipeline_library_ = false;
    std::vector<Upscaler*> usable_upscalers_;
    bool has_full_screen_exclusive_ = false;
    bool has_hdr_formats_ = false, has_hdr_metadata_ = false;
    VkDeviceSize host_import_align_ = 0;  // 0 = VK_EXT_external_memory_host not available
};

}  // namespace b2::gfx
