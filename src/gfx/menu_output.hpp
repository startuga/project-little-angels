#pragma once

#include "gfx/window_output.hpp"
#include "menu/game_menu.hpp"

#include <optional>
#include <vector>

namespace b2::gfx {

// Shows the picture in which the game is held, again and again, with the menu over it. Nothing else can use the window meanwhile.
class MenuOutput {
public:
    bool start(VkContext& vk);
    void stop();  // The graphics card must be idle

    // The picture stays in `layout`. `light` is null for pictures without more light than white. Not shown when the window has no
    // room for it now, as while it is minimized.
    void show(const ShownPicture& picture, VkImageLayout layout, LightOutput* light, const menu::GameMenu::Picture& menu);
    void finish();  // Leaves the window to the others

private:
    struct Values {
        i32 x, y, signal;
        float white;
    };
    bool create();
    bool fit(const menu::GameMenu::Picture& menu);
    void drop_picture();
    VkPipeline pipeline_for(VkFormat format);
    bool get_window_image();
    void draw(VkCommandBuffer cmd, u32 window_image, const menu::GameMenu::Picture& menu);

    VkContext* vk_ = nullptr;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool sets_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
    VkShaderModule vertex_ = VK_NULL_HANDLE, fragment_ = VK_NULL_HANDLE;
    std::vector<std::pair<VkFormat, VkPipeline>> pipelines_;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    VkFence shown_ = VK_NULL_HANDLE;

    // The menu, and the memory through which its pixels go
    menu::Canvas::Size size_;
    u32 serial_ = 0;
    VkImage image_ = VK_NULL_HANDLE;
    VkImageView view_ = VK_NULL_HANDLE;
    VkBuffer pixels_ = VK_NULL_HANDLE;
    VkDeviceMemory image_memory_ = VK_NULL_HANDLE, pixels_memory_ = VK_NULL_HANDLE;
    u8* mapped_ = nullptr;

    std::optional<u32> window_image_;  // Free once acquired_ is signaled
    VkFence acquired_ = VK_NULL_HANDLE;
    u32 swapchain_serial_ = 0;
    std::vector<VkSemaphore> drawn_;  // One for each image of the window
};

}  // namespace b2::gfx
