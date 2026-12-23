#include "gfx/image_memory.hpp"

#include <algorithm>
#include <iterator>

namespace b2::gfx {

struct ImageMemory::Block {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    u32 memory_type = 0;
    std::map<VkDeviceSize, VkDeviceSize> free_ranges;  // offset -> size

    bool empty() const { return free_ranges.size() == 1 && free_ranges.begin()->second == kBlockSize; }

    bool take(VkDeviceSize size, VkDeviceSize align, VkDeviceSize& offset) {
        for (auto it = free_ranges.begin(); it != free_ranges.end(); ++it) {
            const VkDeviceSize start = it->first, end = it->first + it->second;
            const VkDeviceSize aligned = (start + align - 1) & ~(align - 1);
            if (aligned + size > end) continue;
            free_ranges.erase(it);
            if (aligned > start) free_ranges[start] = aligned - start;
            if (aligned + size < end) free_ranges[aligned + size] = end - (aligned + size);
            offset = aligned;
            return true;
        }
        return false;
    }

    void give_back(VkDeviceSize offset, VkDeviceSize size) {
        const auto next = free_ranges.lower_bound(offset);
        if (next != free_ranges.end() && offset + size == next->first) {
            size += next->second;
            free_ranges.erase(next);
        }
        const auto after = free_ranges.lower_bound(offset);
        if (after != free_ranges.begin()) {
            const auto prev = std::prev(after);
            if (prev->first + prev->second == offset) {
                prev->second += size;
                return;
            }
        }
        free_ranges[offset] = size;
    }
};

ImageMemory::ImageMemory() = default;
ImageMemory::~ImageMemory() = default;

ImageMemory::Allocation ImageMemory::allocate(const VkContext& vk, const VkMemoryRequirements& req, bool can_share) {
    const bool share = can_share && req.size <= kMaxSharedSize;
    // When the memory of the graphics card is full, the PC's own memory also works, only slower
    for (const u32 type : {vk.find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
                           vk.find_memory_type(req.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)}) {
        if (type == UINT32_MAX) continue;
        const Allocation a = allocate_from(vk.device(), type, req, share);
        if (a.memory != VK_NULL_HANDLE) return a;
    }
    return {};
}

ImageMemory::Allocation ImageMemory::allocate_from(VkDevice device, u32 type, const VkMemoryRequirements& req, bool share) {
    Allocation a{};
    a.size = req.size;
    if (share) {
        for (auto& b : blocks_) {
            if (b->memory_type != type || !b->take(req.size, req.alignment, a.offset)) continue;
            a.memory = b->memory;
            a.block = b.get();
            return a;
        }
    }
    auto mai = vk_init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    mai.memoryTypeIndex = type;
    if (share) {
        mai.allocationSize = kBlockSize;
        auto block = std::make_unique<Block>();
        if (vkAllocateMemory(device, &mai, nullptr, &block->memory) == VK_SUCCESS) {
            block->memory_type = type;
            block->free_ranges[0] = kBlockSize;
            block->take(req.size, req.alignment, a.offset);
            a.memory = block->memory;
            a.block = block.get();
            blocks_.push_back(std::move(block));
            return a;
        }
    }
    mai.allocationSize = req.size;
    if (vkAllocateMemory(device, &mai, nullptr, &a.memory) != VK_SUCCESS) a.memory = VK_NULL_HANDLE;
    return a;
}

void ImageMemory::release(VkDevice device, const Allocation& a) {
    if (a.block == nullptr) {
        vkFreeMemory(device, a.memory, nullptr);
        return;
    }
    a.block->give_back(a.offset, a.size);
    if (!a.block->empty()) return;
    if (std::count_if(blocks_.begin(), blocks_.end(), [](const auto& b) { return b->empty(); }) <= kMaxEmptyBlocks) return;
    vkFreeMemory(device, a.memory, nullptr);
    std::erase_if(blocks_, [&](const auto& b) { return b.get() == a.block; });
}

void ImageMemory::shutdown(VkDevice device) {
    for (auto& b : blocks_) vkFreeMemory(device, b->memory, nullptr);
    blocks_.clear();
}

}  // namespace b2::gfx
