#pragma once

#include "common/types.hpp"
#include "gfx/image_memory.hpp"
#include "gfx/upscaler.hpp"
#include "gfx/vk_context.hpp"

#include <array>
#include <string>

namespace b2::gfx {

// Puts an Upscaler between the 3D scene of the game and the finished picture. The game has nothing of what that needs, so while the
// scene is drawn
// - its vertex shaders move everything by a part of a pixel, see kPushShifted,
// - what the game draws first to have the depth also writes from where each point is to where it was, see kValuesBeforeSet.
// The points of all the rest did not move, and only the camera did.
class SceneUpscaler {
public:
    // Command buffers that can be in use at the same time, each one with a number of its own
    static constexpr u32 kCommandBuffers = 5;
    static constexpr u32 kCameraSize = 29 * 16;  // What it reads of the values that the game gives to its shaders for the camera
    static constexpr u64 kCameraRows = 0x10000FFF;  // The ones that it reads, one bit for each
    static constexpr VkFormat kMotionFormat = VK_FORMAT_R16G16_SFLOAT;  // Of what the draws write, as a part of the picture
    static constexpr float kNoMotion = 16.0f;                           // What is there where none of them did

    // What one picture of the game has. The images are in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL.
    struct Scene {
        Upscaler::Image color, depth;
        bool has_motion = false;                     // Whether something wrote to motion_target()
        VkDeviceSize camera = 0, camera_before = 0;  // Where the values are
        float near_plane = 0, far_plane = 0, field_of_view = 0;
    };

    // `values` is the buffer with what the shaders read. `library` has to stay.
    bool start(VkContext& vk, ImageMemory& memory, Upscaler& library, const Upscaler::Setup& setup, VkBuffer values, std::string& why);
    void stop();  // The graphics card must be idle
    bool ready() const { return library_ != nullptr; }

    VkImage motion_target() const { return target_.image; }
    VkImageView motion_target_view() const { return target_.view; }
    VkImageView result() const { return result_.view; }  // In VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL after draw()
    VkBuffer shift() const { return shift_buffer_; }     // For kShiftBinding
    static constexpr VkDeviceSize kShiftSize = 16;

    // Before the draws of a picture: chooses the next shift, or none if there is no scene in it
    void begin(VkCommandBuffer cmd, bool has_scene);
    // After those of the scene. The card must be done with what this command buffer had before. `first` if the picture before has
    // nothing to do with this one, and `milliseconds` are since then.
    void draw(VkCommandBuffer cmd, u32 command_buffer, const Scene& scene, bool first, float milliseconds);

private:
    static constexpr u32 kSteps = 2;
    struct WorkImage {
        VkImage image = VK_NULL_HANDLE;
        ImageMemory::Allocation memory;
        VkImageView view = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkExtent2D size{};
    };
    bool create();
    bool make_image(WorkImage& w, VkFormat format, VkExtent2D size, VkImageUsageFlags usage);
    static Upscaler::Image image_of(const WorkImage& w) { return {w.image, w.view, w.format, w.size}; }

    VkContext* vk_ = nullptr;
    ImageMemory* memory_ = nullptr;
    Upscaler* library_ = nullptr;
    Upscaler::Setup setup_;
    VkBuffer values_ = VK_NULL_HANDLE;
    WorkImage target_, depth_, motion_, result_;
    WorkImage light_;  // The colors of the scene as light. A single pixel if they have no more than white.
    VkBuffer shift_buffer_ = VK_NULL_HANDLE;
    VkDeviceMemory shift_memory_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, kCommandBuffers> sets_{};
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    std::array<VkPipeline, kSteps> steps_{};
    u64 picture_ = 0;
    Upscaler::Jitter jitter_{};
    bool starts_again_ = true;  // The last picture had no scene
    bool failed_ = false;
};

}  // namespace b2::gfx
