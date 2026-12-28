#include "gfx/texture_decoder.hpp"

#include <algorithm>

namespace b2::gfx {

namespace {

constexpr u32 kShader[] = {
#include "gfx/shaders/astc_decoder.inc"
};

constexpr u32 kGroup = 8;  // Blocks on each side of a group of the shader
constexpr u32 kSetsPerPool = 64;
constexpr VkDeviceSize kBlockBytes = 16;
constexpr VkFormat kWritten = VK_FORMAT_R8G8B8A8_UNORM;  // No card can write to sRGB, so its images get the same bytes through this one
constexpr VkFormat kFormats[] = {VK_FORMAT_R8G8B8A8_SRGB, kWritten};
constexpr VkDescriptorType kTypes[] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
constexpr u32 kCounts[] = {1, TextureDecoder::kMostLevels};

struct PartValues {
    u32 first_block, first_group, layer, width, height, block_width, block_height;
};

bool can_make_images(VkPhysicalDevice gpu) {
    auto image = vk_init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    image.format = VK_FORMAT_R8G8B8A8_SRGB;
    image.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    auto formats = vk_init<VkImageFormatListCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO);
    TextureDecoder::allow(image, formats);
    auto asked = vk_init<VkPhysicalDeviceImageFormatInfo2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2);
    asked.pNext = image.pNext;
    asked.format = image.format;
    asked.type = VK_IMAGE_TYPE_2D;
    asked.usage = image.usage;
    asked.flags = image.flags;
    auto answer = vk_init<VkImageFormatProperties2>(VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2);
    return vkGetPhysicalDeviceImageFormatProperties2(gpu, &asked, &answer) == VK_SUCCESS;
}

}  // namespace

void TextureDecoder::allow(VkImageCreateInfo& image, VkImageFormatListCreateInfo& formats) {
    image.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (image.format == kWritten) return;
    image.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    formats.viewFormatCount = static_cast<u32>(std::size(kFormats));  // With all of them named, the card can still pack the image
    formats.pViewFormats = kFormats;
    formats.pNext = image.pNext;
    image.pNext = &formats;
}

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
    if (slice_size_ > vk_->limits().maxStorageBufferRange || vk_->limits().maxPerStageDescriptorStorageImages < kMostLevels) return false;
    if (!vk_->features().shaderStorageImageArrayDynamicIndexing || !can_make_images(vk_->physical_device())) return false;

    VkDescriptorSetLayoutBinding bindings[2];
    for (u32 i = 0; i < 2; ++i) bindings[i] = {i, kTypes[i], kCounts[i], VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    auto slci = vk_init<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    slci.bindingCount = 2;
    slci.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(dev, &slci, nullptr, &set_layout_) != VK_SUCCESS) return false;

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

void TextureDecoder::release(InUse& used) {
    for (VkImageView v : used.views) vkDestroyImageView(vk_->device(), v, nullptr);
    used.views.clear();
    for (u32 i = 0; i * kSetsPerPool < used.sets; ++i) vkResetDescriptorPool(vk_->device(), used.pools[i], 0);
    used.sets = 0;
}

void TextureDecoder::stop() {
    if (!vk_) return;
    const VkDevice dev = vk_->device();
    for (InUse& used : in_use_) {
        release(used);
        for (VkDescriptorPool p : used.pools) vkDestroyDescriptorPool(dev, p, nullptr);
    }
    vkDestroyPipeline(dev, pipeline_, nullptr);
    vkDestroyPipelineLayout(dev, layout_, nullptr);
    vkDestroyDescriptorSetLayout(dev, set_layout_, nullptr);
    *this = {};
}

void TextureDecoder::begin(u32 command_buffer) {
    now_ = &in_use_[command_buffer];
    release(*now_);
}

void TextureDecoder::forget_images() {
    for (InUse& used : in_use_) release(used);
}

VkDescriptorSet TextureDecoder::new_set() {
    if (now_->sets == now_->pools.size() * kSetsPerPool) {
        VkDescriptorPoolSize sizes[2];
        for (u32 i = 0; i < 2; ++i) sizes[i] = {kTypes[i], kCounts[i] * kSetsPerPool};
        auto dpci = vk_init<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        dpci.maxSets = kSetsPerPool;
        dpci.poolSizeCount = 2;
        dpci.pPoolSizes = sizes;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        if (vkCreateDescriptorPool(vk_->device(), &dpci, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
        now_->pools.push_back(pool);
    }
    auto dsai = vk_init<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    dsai.descriptorPool = now_->pools[now_->sets / kSetsPerPool];
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &set_layout_;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(vk_->device(), &dsai, &set) != VK_SUCCESS) return VK_NULL_HANDLE;
    ++now_->sets;
    return set;
}

bool TextureDecoder::decode(VkCommandBuffer cmd, const Texture& t) {
    const VkDescriptorSet set = new_set();
    if (set == VK_NULL_HANDLE) return false;
    VkDescriptorImageInfo images[kMostLevels];
    for (u32 i = 0; i < kMostLevels; ++i) {
        if (i >= t.levels) {  // The shader does not use these places, but they cannot be empty
            images[i] = images[0];
            continue;
        }
        auto usage = vk_init<VkImageViewUsageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO);
        usage.usage = VK_IMAGE_USAGE_STORAGE_BIT;
        auto ivci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        ivci.pNext = &usage;
        ivci.image = t.image;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        ivci.format = kWritten;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, i, 1, 0, t.layers};
        VkImageView view = VK_NULL_HANDLE;
        if (vkCreateImageView(vk_->device(), &ivci, nullptr, &view) != VK_SUCCESS) return false;
        now_->views.push_back(view);
        images[i] = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    }
    const VkDescriptorBufferInfo blocks{blocks_, 0, slice_size_};
    VkWriteDescriptorSet writes[2];
    for (u32 i = 0; i < 2; ++i) {
        writes[i] = vk_init<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = kCounts[i];
        writes[i].descriptorType = kTypes[i];
    }
    writes[0].pBufferInfo = &blocks;
    writes[1].pImageInfo = images;
    vkUpdateDescriptorSets(vk_->device(), 2, writes, 0, nullptr);

    // One dispatch for all the levels of a layer, because most of them only have a few blocks
    u32 groups = 0, blocks_per_layer = 0;
    for (u32 i = 0; i < t.levels; ++i) {
        const u32 across = (std::max(t.width >> i, 1u) + t.block_w - 1) / t.block_w, down = (std::max(t.height >> i, 1u) + t.block_h - 1) / t.block_h;
        blocks_per_layer += across * down;
        groups += ((across + kGroup - 1) / kGroup) * ((down + kGroup - 1) / kGroup);
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    const u32 most = vk_->limits().maxComputeWorkGroupCount[0];
    for (u32 layer = 0; layer < t.layers; ++layer) {
        const VkDeviceSize at = t.blocks + VkDeviceSize{layer} * blocks_per_layer * kBlockBytes;
        const u32 slice = static_cast<u32>(at / slice_size_ * slice_size_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 1, &slice);
        for (u32 first = 0; first < groups; first += most) {
            const PartValues values{static_cast<u32>((at - slice) / kBlockBytes), first, layer, t.width, t.height, t.block_w, t.block_h};
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(values), &values);
            vkCmdDispatch(cmd, std::min(groups - first, most), 1, 1);
        }
    }
    return true;
}

}  // namespace b2::gfx
