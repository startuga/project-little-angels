#include "gfx/texture_decoder.hpp"

#include <algorithm>

namespace b2::gfx {

namespace {

constexpr u32 kShader[] = {
#include "gfx/shaders/astc_decoder.inc"
};

constexpr u32 kGroup = 8;  // Blocks on each side of a group of the shader
constexpr VkDeviceSize kBlockBytes = 16, kPixelBytes = 4;
constexpr VkDeviceSize kPixelsSize = 32ULL << 20, kAlignment = 256;

struct PartValues {
    u32 first_block, first_pixel, blocks_across, blocks_down, width, height, block_width, block_height;
};

void wait_for(VkCommandBuffer cmd, VkPipelineStageFlags2 from, VkAccessFlags2 written, VkPipelineStageFlags2 to, VkAccessFlags2 used) {
    auto b = vk_init<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
    b.srcStageMask = from;
    b.srcAccessMask = written;
    b.dstStageMask = to;
    b.dstAccessMask = used;
    auto dep = vk_init<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
}

}  // namespace

bool TextureDecoder::start(VkContext& vk, VkBuffer blocks, VkDeviceSize slice_size) {
    vk_ = &vk;
    blocks_ = blocks;
    slice_size_ = slice_size;
    if (create()) return true;
    stop();
    return false;
}

bool TextureDecoder::create() {
    const VkDevice dev = vk_->device();
    if (slice_size_ > vk_->limits().maxStorageBufferRange) return false;

    auto bci = vk_init<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    bci.size = kPixelsSize;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (vkCreateBuffer(dev, &bci, nullptr, &pixels_) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(dev, pixels_, &req);
    auto mai = vk_init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = vk_->find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(dev, &mai, nullptr, &memory_) != VK_SUCCESS) return false;
    if (vkBindBufferMemory(dev, pixels_, memory_, 0) != VK_SUCCESS) return false;

    constexpr VkDescriptorType kTypes[] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    const VkDescriptorSetLayoutBinding bindings[] = {{0, kTypes[0], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                     {1, kTypes[1], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    auto slci = vk_init<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    slci.bindingCount = 2;
    slci.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(dev, &slci, nullptr, &set_layout_) != VK_SUCCESS) return false;
    const VkDescriptorPoolSize sizes[] = {{kTypes[0], 1}, {kTypes[1], 1}};
    auto dpci = vk_init<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    dpci.maxSets = 1;
    dpci.poolSizeCount = 2;
    dpci.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(dev, &dpci, nullptr, &sets_) != VK_SUCCESS) return false;
    auto dsai = vk_init<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    dsai.descriptorPool = sets_;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &set_layout_;
    if (vkAllocateDescriptorSets(dev, &dsai, &set_) != VK_SUCCESS) return false;
    const VkDescriptorBufferInfo buffers[] = {{blocks_, 0, slice_size_}, {pixels_, 0, kPixelsSize}};
    VkWriteDescriptorSet writes[2];
    for (u32 i = 0; i < 2; ++i) {
        writes[i] = vk_init<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        writes[i].dstSet = set_;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = kTypes[i];
        writes[i].pBufferInfo = &buffers[i];
    }
    vkUpdateDescriptorSets(dev, 2, writes, 0, nullptr);

    const VkPushConstantRange values{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PartValues)};
    auto plci = vk_init<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &set_layout_;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &values;
    if (vkCreatePipelineLayout(dev, &plci, nullptr, &layout_) != VK_SUCCESS) return false;
    auto smci = vk_init<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    smci.codeSize = sizeof(kShader);
    smci.pCode = kShader;
    VkShaderModule shader = VK_NULL_HANDLE;
    if (vkCreateShaderModule(dev, &smci, nullptr, &shader) != VK_SUCCESS) return false;
    auto cpci = vk_init<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    cpci.stage = vk_init<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = shader;
    cpci.stage.pName = "main";
    cpci.layout = layout_;
    const VkResult made = vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, nullptr, &pipeline_);
    vkDestroyShaderModule(dev, shader, nullptr);
    return made == VK_SUCCESS;
}

void TextureDecoder::stop() {
    if (!vk_) return;
    const VkDevice dev = vk_->device();
    vkDestroyPipeline(dev, pipeline_, nullptr);
    vkDestroyPipelineLayout(dev, layout_, nullptr);
    vkDestroyDescriptorPool(dev, sets_, nullptr);
    vkDestroyDescriptorSetLayout(dev, set_layout_, nullptr);
    vkDestroyBuffer(dev, pixels_, nullptr);
    vkFreeMemory(dev, memory_, nullptr);
    *this = {};
}

u32 TextureDecoder::rows_at_once(u32 width, u32 block_h) {
    return static_cast<u32>(std::max<VkDeviceSize>(kPixelsSize / (VkDeviceSize{width} * block_h * kPixelBytes), 1));
}

std::optional<VkDeviceSize> TextureDecoder::decode(VkCommandBuffer cmd, const Part& part) {
    const VkDeviceSize at = (used_ + kAlignment - 1) & ~(kAlignment - 1), size = VkDeviceSize{part.width} * part.height * kPixelBytes;
    if (at + size > kPixelsSize) return std::nullopt;
    if (used_ == 0) {  // The copies of what was there before, also those of the submissions before this one
        wait_for(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_NONE, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    }
    used_ = at + size;

    const u32 slice = static_cast<u32>(part.blocks / slice_size_ * slice_size_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set_, 1, &slice);
    const PartValues values{static_cast<u32>((part.blocks - slice) / kBlockBytes), static_cast<u32>(at / kPixelBytes),
                            (part.width + part.block_w - 1) / part.block_w, (part.height + part.block_h - 1) / part.block_h,
                            part.width, part.height, part.block_w, part.block_h};
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(values), &values);
    vkCmdDispatch(cmd, (values.blocks_across + kGroup - 1) / kGroup, (values.blocks_down + kGroup - 1) / kGroup, 1);
    return at;
}

void TextureDecoder::ready_to_copy(VkCommandBuffer cmd) {
    if (used_ == 0) return;
    wait_for(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    used_ = 0;
}

}  // namespace b2::gfx
