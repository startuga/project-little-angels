#pragma once

#include "gfx/vk_context.hpp"

#include <array>
#include <vector>

namespace b2::gfx {

// A finished picture to show, already in the layout for copies
struct ShownPicture {
    VkImage image = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D size{};
    // Images for the picture made half as large again and again, ready to be written. A copy to the window reads only 4 pixels
    // for each one it writes, so in a window less than half as large it would leave most of them out.
    std::vector<VkImage> halves;
};

// The part of the window that the picture takes, in the middle and with its shape
VkRect2D place_in_window(VkExtent2D picture, VkExtent2D window);
// How many times the picture has to be halved for it
u32 halvings(VkExtent2D picture, VkExtent2D window);
// Leaves the window image ready to be presented
void copy_to_window(VkCommandBuffer cmd, const ShownPicture& picture, VkImage window_image, VkExtent2D window);

// The brightness of a value of HDR10 in nits, and the other way round
double nits_of_pq(double value);
double pq_of_nits(double nits);
// The game mixes its colors as they are written in the picture and not as light. This is the number to multiply them by for
// `times` as much light.
float value_for_light(float times, bool srgb_gamma);

// Shows pictures that can have more light than white, in a window with HDR or without
class LightOutput {
public:
    static constexpr VkFormat kPicture = VK_FORMAT_R16G16B16A16_SFLOAT;
    static constexpr u32 kSlots = 3;  // Pictures that the graphics card can be working on at the same time

    bool start(VkContext& vk);
    bool ready() const { return vk_ != nullptr; }
    void stop();  // The graphics card must be idle

    // `slot` is one that the graphics card is done with. Leaves the image of the window ready to be presented.
    void show(VkCommandBuffer cmd, u32 slot, const ShownPicture& picture, u32 window_image);
    // The same for any image with this format, without the last change of layout: it stays the one of an attachment
    bool draw(VkCommandBuffer cmd, u32 slot, const ShownPicture& picture, VkImage to, VkImageView to_view, VkFormat format, VkExtent2D size, const ScreenLight& light);

private:
    struct Slot {
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };
    struct Pipeline {
        VkFormat format;
        platform::Hdr signal;
        VkPipeline pipeline;
    };
    bool create();
    VkPipeline pipeline_for(VkFormat format, platform::Hdr signal);

    VkContext* vk_ = nullptr;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool sets_ = VK_NULL_HANDLE;
    std::array<VkShaderModule, 2> shaders_{};
    std::array<Slot, kSlots> slots_{};
    std::vector<Pipeline> pipelines_;
};

}  // namespace b2::gfx
