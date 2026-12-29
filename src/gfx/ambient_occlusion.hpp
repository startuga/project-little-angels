#pragma once

#include "common/types.hpp"
#include "gfx/image_memory.hpp"
#include "gfx/vk_context.hpp"
#include "platform/settings.hpp"

#include <array>

namespace b2::gfx {

// The game only has the shade between things that was painted into its textures. This works out how much of the light from all around
// gets to each point of the 3D scene, out of the depth that the game draws before the colors. The shaders of its materials take that
// part of the light away before they add the fog: see compile_maxwell_to_spirv.
class AmbientOcclusion {
public:
    // Command buffers that can be in use at the same time, each one with a number of its own
    static constexpr u32 kCommandBuffers = 3;
    static constexpr u32 kCameraSize = 29 * 16;  // What it reads of the values that the game gives to its shaders for the camera

    // `scene` is the size of the picture of the depth. `values` is where the ones of the camera will be.
    bool start(VkContext& vk, ImageMemory& memory, platform::AmbientOcclusion method, VkExtent2D scene, VkBuffer values);
    void stop();  // The graphics card must be idle
    bool ready() const { return steps_[0] != VK_NULL_HANDLE; }

    // Pixels of the scene for each one of the result, on each side: more than 1 for a scene with many more than a screen can show
    static constexpr u32 pixels_for(u32 lines) { return (lines + kTallest - 1) / kTallest; }
    u32 pixels() const { return pixels_; }
    // The memory that it takes, counted in pictures of the whole scene with 4 bytes per pixel
    static constexpr u32 pictures_for(u32 lines) { return lines > kTallest ? 1 : 4; }
    // How much light in x, and in y the depth of the point that it is for. In VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL.
    VkImageView result() const { return result_.view; }
    VkImage result_image() const { return result_.image; }

    // The card must be done with what this command buffer had before
    void begin(u32 command_buffer);
    // Outside of a rendering. `depth` is in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL. False if there is nothing left for another one.
    bool make(VkCommandBuffer cmd, VkImageView depth, VkDeviceSize camera);

private:
    static constexpr u32 kTallest = 2160;  // Of the result, in pixels
    static constexpr u32 kSteps = 4, kLevels = 5, kMostInACommandBuffer = 8;
    struct Look {
        u32 slices, steps;                // In how many directions it looks around, and how many times on each side
        float radius, power, thickness;   // See the shader
    };
    struct WorkImage {
        VkImage image = VK_NULL_HANDLE;
        ImageMemory::Allocation memory;
        VkImageView view = VK_NULL_HANDLE;
    };
    static Look look_of(platform::AmbientOcclusion method);
    bool create(platform::AmbientOcclusion method, VkExtent2D scene);
    bool make_image(WorkImage& w, VkFormat format, u32 levels);

    VkContext* vk_ = nullptr;
    ImageMemory* memory_ = nullptr;
    VkBuffer values_ = VK_NULL_HANDLE;
    VkExtent2D size_{};
    u32 pixels_ = 1;
    WorkImage depths_, result_;
    std::array<WorkImage, 2> terms_;
    std::array<VkImageView, kLevels> levels_{};
    VkSampler sampler_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSetLayout, 2> set_layouts_{};
    std::array<VkDescriptorPool, kCommandBuffers> scene_pools_{};
    VkDescriptorPool work_pool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, 2> work_sets_{};  // Each one writes the picture of `terms_` with its number and reads the other
    u32 command_buffer_ = 0, made_ = 0;
    Look look_{};
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    std::array<VkPipeline, kSteps> steps_{};
};

}  // namespace b2::gfx
