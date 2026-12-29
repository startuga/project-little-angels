#include "gfx/ambient_occlusion.hpp"

#include <algorithm>

namespace b2::gfx {

namespace {

constexpr u32 kShader[] = {
#include "gfx/shaders/ambient_occlusion.inc"
};
// The steps of the shader. kSectors takes the place of kHorizons for the other method.
enum Step : u32 { kDepths, kHorizons, kSectors, kSmooth, kFinish };

constexpr u32 kGroup = 8;
constexpr u32 kSmoothings = 2;  // And one more with kFinish
constexpr VkFormat kDepthFormat = VK_FORMAT_R32_SFLOAT, kTermFormat = VK_FORMAT_R8G8_UNORM, kResultFormat = VK_FORMAT_R16G16_SFLOAT;
constexpr VkDescriptorType kRead = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kWork = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kValues = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;

struct Values {
    i32 size[2], pixels;
    float radius, power, thickness;
};
void wait_for_step(VkCommandBuffer cmd) {
    auto b = vk_init<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    b.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
    auto dep = vk_init<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
}

}  // namespace

AmbientOcclusion::Look AmbientOcclusion::look_of(platform::AmbientOcclusion method) {
    // A meter is 1 in the game
    if (method == platform::AmbientOcclusion::GtVbao) return {3, 8, 0.5f, 1.5f, 0.2f};
    return {3, 3, 0.5f, 2.2f, 0.0f};
}

bool AmbientOcclusion::start(VkContext& vk, ImageMemory& memory, platform::AmbientOcclusion method, VkExtent2D scene, VkBuffer values) {
    vk_ = &vk;
    memory_ = &memory;
    values_ = values;
    if (create(method, scene)) return true;
    stop();
    return false;
}

bool AmbientOcclusion::make_image(WorkImage& w, VkFormat format, u32 levels) {
    VkFormatProperties can{};
    vkGetPhysicalDeviceFormatProperties(vk_->physical_device(), format, &can);
    constexpr VkFormatFeatureFlags kNeeded = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if ((can.optimalTilingFeatures & kNeeded) != kNeeded) return false;
    auto ici = vk_init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {size_.width, size_.height, 1};
    ici.mipLevels = levels;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | (format == kResultFormat ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0u);
    if (vkCreateImage(vk_->device(), &ici, nullptr, &w.image) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(vk_->device(), w.image, &req);
    w.memory = memory_->allocate(*vk_, req, true);
    if (w.memory.memory == VK_NULL_HANDLE || vkBindImageMemory(vk_->device(), w.image, w.memory.memory, w.memory.offset) != VK_SUCCESS) return false;
    const auto view_of = [&](u32 first, u32 count, VkImageView& view) {
        auto ci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        ci.image = w.image;
        ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ci.format = format;
        ci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, first, count, 0, 1};
        return vkCreateImageView(vk_->device(), &ci, nullptr, &view) == VK_SUCCESS;
    };
    for (u32 l = 0; levels > 1 && l < levels; ++l) {
        if (!view_of(l, 1, levels_[l])) return false;
    }
    return view_of(0, levels, w.view);
}

bool AmbientOcclusion::create(platform::AmbientOcclusion method, VkExtent2D scene) {
    const VkDevice dev = vk_->device();
    if (!vk_->features().shaderStorageImageExtendedFormats) return false;
    pixels_ = pixels_for(scene.height);
    size_ = {(scene.width + pixels_ - 1) / pixels_, (scene.height + pixels_ - 1) / pixels_};
    if (!make_image(depths_, kDepthFormat, kLevels) || !make_image(terms_[0], kTermFormat, 1) || !make_image(terms_[1], kTermFormat, 1) ||
        !make_image(result_, kResultFormat, 1)) {
        return false;
    }

    auto sci = vk_init<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.maxLod = VK_LOD_CLAMP_NONE;
    if (vkCreateSampler(dev, &sci, nullptr, &sampler_) != VK_SUCCESS) return false;

    const VkDescriptorSetLayoutBinding of_scene[] = {{0, kRead, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}, {1, kValues, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    const VkDescriptorSetLayoutBinding of_work[] = {{0, kRead, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}, {1, kWork, kLevels, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                    {2, kRead, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}, {3, kWork, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                    {4, kWork, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    const auto new_layout = [&](std::span<const VkDescriptorSetLayoutBinding> bindings, VkDescriptorSetLayout& layout) {
        auto ci = vk_init<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        ci.bindingCount = static_cast<u32>(bindings.size());
        ci.pBindings = bindings.data();
        return vkCreateDescriptorSetLayout(dev, &ci, nullptr, &layout) == VK_SUCCESS;
    };
    if (!new_layout(of_scene, set_layouts_[0]) || !new_layout(of_work, set_layouts_[1])) return false;
    const auto new_pool = [&](u32 sets, std::initializer_list<VkDescriptorPoolSize> sizes, VkDescriptorPool& pool) {
        auto ci = vk_init<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        ci.maxSets = sets;
        ci.poolSizeCount = static_cast<u32>(sizes.size());
        ci.pPoolSizes = sizes.begin();
        return vkCreateDescriptorPool(dev, &ci, nullptr, &pool) == VK_SUCCESS;
    };
    for (VkDescriptorPool& pool : scene_pools_) {
        if (!new_pool(kMostInACommandBuffer, {{kRead, kMostInACommandBuffer}, {kValues, kMostInACommandBuffer}}, pool)) return false;
    }
    if (!new_pool(2, {{kRead, 2 * 2}, {kWork, 2 * (kLevels + 2)}}, work_pool_)) return false;
    const std::array<VkDescriptorSetLayout, 2> layouts = {set_layouts_[1], set_layouts_[1]};
    auto ai = vk_init<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    ai.descriptorPool = work_pool_;
    ai.descriptorSetCount = 2;
    ai.pSetLayouts = layouts.data();
    if (vkAllocateDescriptorSets(dev, &ai, work_sets_.data()) != VK_SUCCESS) return false;
    for (u32 s = 0; s < 2; ++s) {
        const VkDescriptorImageInfo depths{sampler_, depths_.view, VK_IMAGE_LAYOUT_GENERAL}, from{sampler_, terms_[1 - s].view, VK_IMAGE_LAYOUT_GENERAL},
            to{VK_NULL_HANDLE, terms_[s].view, VK_IMAGE_LAYOUT_GENERAL}, result{VK_NULL_HANDLE, result_.view, VK_IMAGE_LAYOUT_GENERAL};
        std::array<VkDescriptorImageInfo, kLevels> levels;
        for (u32 l = 0; l < kLevels; ++l) levels[l] = {VK_NULL_HANDLE, levels_[l], VK_IMAGE_LAYOUT_GENERAL};
        const VkDescriptorImageInfo* const images[] = {&depths, levels.data(), &from, &to, &result};
        std::array<VkWriteDescriptorSet, std::size(images)> writes;
        for (u32 b = 0; b < writes.size(); ++b) {
            writes[b] = vk_init<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
            writes[b].dstSet = work_sets_[s];
            writes[b].dstBinding = b;
            writes[b].descriptorCount = of_work[b].descriptorCount;
            writes[b].descriptorType = of_work[b].descriptorType;
            writes[b].pImageInfo = images[b];
        }
        vkUpdateDescriptorSets(dev, static_cast<u32>(writes.size()), writes.data(), 0, nullptr);
    }

    const VkPushConstantRange values{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Values)};
    auto plci = vk_init<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    plci.setLayoutCount = 2;
    plci.pSetLayouts = set_layouts_.data();
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &values;
    if (vkCreatePipelineLayout(dev, &plci, nullptr, &layout_) != VK_SUCCESS) return false;
    auto smci = vk_init<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    smci.codeSize = sizeof(kShader);
    smci.pCode = kShader;
    VkShaderModule shader = VK_NULL_HANDLE;
    if (vkCreateShaderModule(dev, &smci, nullptr, &shader) != VK_SUCCESS) return false;
    look_ = look_of(method);
    const u32 kinds[kSteps] = {kDepths, method == platform::AmbientOcclusion::GtVbao ? kSectors : kHorizons, kSmooth, kFinish};
    std::array<VkComputePipelineCreateInfo, kSteps> pcis;
    std::array<std::array<u32, 3>, kSteps> numbers;
    std::array<VkSpecializationInfo, kSteps> infos;
    const VkSpecializationMapEntry entries[] = {{0, 0, sizeof(u32)}, {1, 4, sizeof(u32)}, {2, 8, sizeof(u32)}};
    for (u32 i = 0; i < kSteps; ++i) {
        numbers[i] = {kinds[i], look_.slices, look_.steps};
        infos[i] = {static_cast<u32>(std::size(entries)), entries, sizeof(numbers[i]), numbers[i].data()};
        pcis[i] = vk_init<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
        pcis[i].stage = vk_init<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
        pcis[i].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        pcis[i].stage.module = shader;
        pcis[i].stage.pName = "main";
        pcis[i].stage.pSpecializationInfo = &infos[i];
        pcis[i].layout = layout_;
    }
    const VkResult made = vkCreateComputePipelines(dev, VK_NULL_HANDLE, kSteps, pcis.data(), nullptr, steps_.data());
    vkDestroyShaderModule(dev, shader, nullptr);
    if (made != VK_SUCCESS) return false;

    VkCommandBuffer cmd = vk_->begin_immediate();
    transition_raw(cmd, depths_.image, VK_IMAGE_ASPECT_COLOR_BIT, kLevels, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    for (const WorkImage& w : terms_) transition_raw(cmd, w.image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    transition_raw(cmd, result_.image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vk_->end_immediate(cmd);
    return true;
}

void AmbientOcclusion::stop() {
    if (!vk_) return;
    const VkDevice dev = vk_->device();
    for (VkPipeline p : steps_) vkDestroyPipeline(dev, p, nullptr);
    vkDestroyPipelineLayout(dev, layout_, nullptr);
    vkDestroyDescriptorPool(dev, work_pool_, nullptr);
    for (VkDescriptorPool p : scene_pools_) vkDestroyDescriptorPool(dev, p, nullptr);
    for (VkDescriptorSetLayout l : set_layouts_) vkDestroyDescriptorSetLayout(dev, l, nullptr);
    vkDestroySampler(dev, sampler_, nullptr);
    for (VkImageView v : levels_) vkDestroyImageView(dev, v, nullptr);
    for (const WorkImage* w : {&depths_, &terms_[0], &terms_[1], &result_}) {
        vkDestroyImageView(dev, w->view, nullptr);
        vkDestroyImage(dev, w->image, nullptr);
        if (w->memory.memory != VK_NULL_HANDLE) memory_->release(dev, w->memory);
    }
    *this = {};
}

void AmbientOcclusion::begin(u32 command_buffer) {
    command_buffer_ = command_buffer;
    made_ = 0;
    vkResetDescriptorPool(vk_->device(), scene_pools_[command_buffer], 0);
}

bool AmbientOcclusion::make(VkCommandBuffer cmd, VkImageView depth, VkDeviceSize camera) {
    if (made_ == kMostInACommandBuffer) return false;
    auto ai = vk_init<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    ai.descriptorPool = scene_pools_[command_buffer_];
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &set_layouts_[0];
    VkDescriptorSet scene = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(vk_->device(), &ai, &scene) != VK_SUCCESS) return false;
    ++made_;
    const VkDescriptorImageInfo image{sampler_, depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorBufferInfo buffer{values_, 0, kCameraSize};
    std::array<VkWriteDescriptorSet, 2> writes;
    for (u32 b = 0; b < 2; ++b) {
        writes[b] = vk_init<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        writes[b].dstSet = scene;
        writes[b].dstBinding = b;
        writes[b].descriptorCount = 1;
        writes[b].descriptorType = b == 0 ? kRead : kValues;
    }
    writes[0].pImageInfo = &image;
    writes[1].pBufferInfo = &buffer;
    vkUpdateDescriptorSets(vk_->device(), 2, writes.data(), 0, nullptr);

    const Values values{{static_cast<i32>(size_.width), static_cast<i32>(size_.height)}, static_cast<i32>(pixels_), look_.radius, look_.power, look_.thickness};
    const u32 at = static_cast<u32>(camera);
    u32 to = 0;
    const auto dispatch = [&](u32 step, u32 pixels_of_group) {
        const VkDescriptorSet sets[] = {scene, work_sets_[to]};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, steps_[step]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 2, sets, 1, &at);
        vkCmdDispatch(cmd, (size_.width + pixels_of_group - 1) / pixels_of_group, (size_.height + pixels_of_group - 1) / pixels_of_group, 1);
        wait_for_step(cmd);
    };
    wait_for_step(cmd);  // For the ones before
    transition_raw(cmd, result_.image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(values), &values);
    dispatch(0, 2 * kGroup);
    dispatch(1, kGroup);
    for (u32 i = 0; i < kSmoothings; ++i) {
        to = 1 - to;
        dispatch(2, kGroup);
    }
    to = 1 - to;
    dispatch(3, kGroup);
    transition_raw(cmd, result_.image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return true;
}

}  // namespace b2::gfx
