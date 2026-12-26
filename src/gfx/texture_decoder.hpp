#pragma once

#include "common/types.hpp"
#include "gfx/vk_context.hpp"

#include <optional>

namespace b2::gfx {

// Decodes ASTC blocks on the graphics card, with the same result as astc_decoder.hpp. The pixels go to a buffer of its own, and
// from there the caller copies them to its images:
//   decode() as many times as it takes them, ready_to_copy(), vkCmdCopyBufferToImage from pixels(), and so on.
class TextureDecoder {
public:
    // `blocks` is where the blocks will be. It is read in slices of `slice_size` bytes, and nothing decoded at once may cross two.
    bool start(VkContext& vk, VkBuffer blocks, VkDeviceSize slice_size);
    void stop();  // The graphics card must be idle
    bool ready() const { return pipeline_ != VK_NULL_HANDLE; }

    struct Part {
        VkDeviceSize blocks = 0;  // Where they are, a multiple of 16
        u32 width = 0, height = 0;  // In pixels
        u32 block_w = 0, block_h = 0;
    };
    // The most rows of blocks that a part can have
    static u32 rows_at_once(u32 width, u32 block_h);
    // Where the pixels of the part will be in pixels(), row after row. Nothing if there is no room before the next ready_to_copy().
    std::optional<VkDeviceSize> decode(VkCommandBuffer cmd, const Part& part);
    void ready_to_copy(VkCommandBuffer cmd);
    VkBuffer pixels() const { return pixels_; }

private:
    bool create();

    VkContext* vk_ = nullptr;
    VkBuffer blocks_ = VK_NULL_HANDLE, pixels_ = VK_NULL_HANDLE;
    VkDeviceSize slice_size_ = 0;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
    VkDeviceSize used_ = 0;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool sets_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

}  // namespace b2::gfx
