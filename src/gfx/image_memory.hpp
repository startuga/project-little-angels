#pragma once

#include "common/types.hpp"
#include "gfx/vk_context.hpp"

#include <map>
#include <memory>
#include <vector>

namespace b2::gfx {

// Memory for images, on the graphics card while it has room. Small images share 64 MiB blocks: one vkAllocateMemory per texture takes about 0.1 ms, a
// scene change creates hundreds of them, and many drivers allow only 4096 allocations in total.
class ImageMemory {
public:
    struct Block;
    struct Allocation {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        VkDeviceSize size = 0;
        Block* block = nullptr;  // nullptr = memory of its own
    };

    ImageMemory();
    ~ImageMemory();
    ImageMemory(const ImageMemory&) = delete;
    ImageMemory& operator=(const ImageMemory&) = delete;

    // Shared memory holds what the previous image left there, so only ask for it when the whole image will be written
    // before it is read. Returns a null `memory` when there is no memory left, not even outside the graphics card.
    Allocation allocate(const VkContext& vk, const VkMemoryRequirements& req, bool can_share);
    void release(VkDevice device, const Allocation& a);
    // Frees the blocks. Every allocation must have been released.
    void shutdown(VkDevice device);

private:
    Allocation allocate_from(VkDevice device, u32 type, const VkMemoryRequirements& req, bool share);

    static constexpr VkDeviceSize kBlockSize = 64ULL * 1024ULL * 1024ULL;
    static constexpr VkDeviceSize kMaxSharedSize = 16ULL * 1024ULL * 1024ULL;
    static constexpr u32 kMaxEmptyBlocks = 4;  // Kept for the next scene

    std::vector<std::unique_ptr<Block>> blocks_;
};

}  // namespace b2::gfx
