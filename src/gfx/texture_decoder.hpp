#pragma once

#include "common/types.hpp"
#include "gfx/vk_context.hpp"

#include <array>
#include <vector>

namespace b2::gfx {

// Decodes ASTC blocks on the graphics card, with the same result as astc_decoder.hpp, straight into the images of the textures.
// The images have to be made with allow().
class TextureDecoder {
public:
    // Command buffers that can be in use at the same time, each one with a number of its own
    static constexpr u32 kCommandBuffers = 3;
    static constexpr u32 kMostLevels = 15;  // The largest texture of the console has 16384 pixels on a side

    // `blocks` is where the blocks will be. It is read in slices of `slice_size` bytes, and no layer of a texture may cross two.
    bool start(VkContext& vk, VkBuffer blocks, VkDeviceSize slice_size);
    void stop();  // The graphics card must be idle
    bool ready() const { return pipeline_ != VK_NULL_HANDLE; }

    // Changes how a 2D image in VK_FORMAT_R8G8B8A8_UNORM or _SRGB is made, so that it can be written. `formats` has to stay until
    // the image is made. Any other view of an sRGB image must say with VkImageViewUsageCreateInfo that it is not to write.
    static void allow(VkImageCreateInfo& image, VkImageFormatListCreateInfo& formats);

    struct Texture {
        VkImage image = VK_NULL_HANDLE;  // In VK_IMAGE_LAYOUT_GENERAL
        VkDeviceSize blocks = 0;         // Where they are, a multiple of 16: every level of a layer, the largest first, then the next layer
        u32 width = 0, height = 0;       // In pixels
        u32 levels = 1, layers = 1;
        u32 block_w = 0, block_h = 0;
    };
    // The card must be done with what this command buffer had before
    void begin(u32 command_buffer);
    // Any number of them. False if there is no memory left.
    bool decode(VkCommandBuffer cmd, const Texture& texture);
    // Before an image that was decoded is destroyed. The card must be idle.
    void forget_images();

private:
    struct InUse {  // By one command buffer
        std::vector<VkDescriptorPool> pools;
        u32 sets = 0;
        std::vector<VkImageView> views;
    };
    bool create();
    VkDescriptorSet new_set();
    void release(InUse& used);

    VkContext* vk_ = nullptr;
    VkBuffer blocks_ = VK_NULL_HANDLE;
    VkDeviceSize slice_size_ = 0;
    std::array<InUse, kCommandBuffers> in_use_;
    InUse* now_ = nullptr;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

}  // namespace b2::gfx
