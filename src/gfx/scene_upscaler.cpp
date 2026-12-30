#include "gfx/scene_upscaler.hpp"

#include <cstdio>

namespace b2::gfx {

namespace {

constexpr u32 kShader[] = {
#include "gfx/shaders/scene_upscaler.inc"
};
enum Step : u32 { kPlaces, kPlacesAndLight, kColors };
constexpr u32 kGroup = 8;

struct Values {
    i32 size[2], has_motion;
};

constexpr VkDescriptorType kRead = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kWrite = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                           kCamera = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
constexpr VkDescriptorType kBindings[] = {kRead, kRead, kRead, kCamera, kCamera, kWrite, kWrite, kWrite, kWrite};

void wait(VkCommandBuffer cmd, VkPipelineStageFlags2 from, VkAccessFlags2 written, VkPipelineStageFlags2 to, VkAccessFlags2 used) {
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

void change_layout(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to) {
    transition_raw(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, from, to);
}

}  // namespace

bool SceneUpscaler::start(VkContext& vk, ImageMemory& memory, Upscaler& library, const Upscaler::Setup& setup, VkBuffer values, std::string& why) {
    vk_ = &vk;
    memory_ = &memory;
    setup_ = setup;
    values_ = values;
    if (!create()) {
        why = "the graphics card has no memory for it";
    } else if (library.start(vk, setup, why)) {
        library_ = &library;
        return true;
    }
    stop();
    return false;
}

bool SceneUpscaler::make_image(WorkImage& w, VkFormat format, VkExtent2D size, VkImageUsageFlags usage) {
    w.format = format;
    w.size = size;
    auto ici = vk_init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {size.width, size.height, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = usage | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (vkCreateImage(vk_->device(), &ici, nullptr, &w.image) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(vk_->device(), w.image, &req);
    w.memory = memory_->allocate(*vk_, req, true);
    if (w.memory.memory == VK_NULL_HANDLE || vkBindImageMemory(vk_->device(), w.image, w.memory.memory, w.memory.offset) != VK_SUCCESS) return false;
    auto ci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    ci.image = w.image;
    ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ci.format = format;
    ci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return vkCreateImageView(vk_->device(), &ci, nullptr, &w.view) == VK_SUCCESS;
}

bool SceneUpscaler::create() {
    const VkDevice dev = vk_->device();
    const bool light = setup_.more_light;
    if (!vk_->features().shaderStorageImageExtendedFormats) return false;
    if (!make_image(target_, kMotionFormat, setup_.scene, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        !make_image(depth_, VK_FORMAT_R32_SFLOAT, setup_.scene, VK_IMAGE_USAGE_STORAGE_BIT) ||
        !make_image(motion_, kMotionFormat, setup_.scene, VK_IMAGE_USAGE_STORAGE_BIT) ||
        !make_image(light_, VK_FORMAT_R16G16B16A16_SFLOAT, light ? setup_.scene : VkExtent2D{1, 1}, VK_IMAGE_USAGE_STORAGE_BIT) ||
        !make_image(result_, light ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM, setup_.result,
                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
        return false;
    }

    auto bci = vk_init<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    bci.size = kShiftSize;
    bci.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(dev, &bci, nullptr, &shift_buffer_) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(dev, shift_buffer_, &req);
    auto mai = vk_init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = vk_->find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(dev, &mai, nullptr, &shift_memory_) != VK_SUCCESS || vkBindBufferMemory(dev, shift_buffer_, shift_memory_, 0) != VK_SUCCESS) return false;

    auto sci = vk_init<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(dev, &sci, nullptr, &sampler_) != VK_SUCCESS) return false;

    std::array<VkDescriptorSetLayoutBinding, std::size(kBindings)> bindings;
    for (u32 b = 0; b < bindings.size(); ++b) bindings[b] = {b, kBindings[b], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    auto slci = vk_init<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    slci.bindingCount = static_cast<u32>(bindings.size());
    slci.pBindings = bindings.data();
    if (vkCreateDescriptorSetLayout(dev, &slci, nullptr, &set_layout_) != VK_SUCCESS) return false;
    const VkDescriptorPoolSize sizes[] = {{kRead, 3 * kCommandBuffers}, {kCamera, 2 * kCommandBuffers}, {kWrite, 4 * kCommandBuffers}};
    auto dpci = vk_init<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    dpci.maxSets = kCommandBuffers;
    dpci.poolSizeCount = static_cast<u32>(std::size(sizes));
    dpci.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(dev, &dpci, nullptr, &pool_) != VK_SUCCESS) return false;
    std::array<VkDescriptorSetLayout, kCommandBuffers> layouts;
    layouts.fill(set_layout_);
    auto ai = vk_init<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = kCommandBuffers;
    ai.pSetLayouts = layouts.data();
    if (vkAllocateDescriptorSets(dev, &ai, sets_.data()) != VK_SUCCESS) return false;

    const VkPushConstantRange values{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Values)};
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
    const u32 kinds[kSteps] = {light ? kPlacesAndLight : kPlaces, kColors};
    const VkSpecializationMapEntry entry{0, 0, sizeof(u32)};
    VkResult made = VK_SUCCESS;
    for (u32 s = 0; s < (light ? kSteps : 1u) && made == VK_SUCCESS; ++s) {
        const VkSpecializationInfo info{1, &entry, sizeof(u32), &kinds[s]};
        auto pci = vk_init<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
        pci.stage = vk_init<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
        pci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        pci.stage.module = shader;
        pci.stage.pName = "main";
        pci.stage.pSpecializationInfo = &info;
        pci.layout = layout_;
        made = vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &pci, nullptr, &steps_[s]);
    }
    vkDestroyShaderModule(dev, shader, nullptr);
    if (made != VK_SUCCESS) return false;

    VkCommandBuffer cmd = vk_->begin_immediate();
    vkCmdFillBuffer(cmd, shift_buffer_, 0, VK_WHOLE_SIZE, 0);
    for (const WorkImage* w : {&target_, &result_}) change_layout(cmd, w->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vk_->end_immediate(cmd);
    return true;
}

void SceneUpscaler::stop() {
    if (!vk_) return;
    if (library_) library_->stop();
    const VkDevice dev = vk_->device();
    for (VkPipeline p : steps_) vkDestroyPipeline(dev, p, nullptr);
    vkDestroyPipelineLayout(dev, layout_, nullptr);
    vkDestroyDescriptorPool(dev, pool_, nullptr);
    vkDestroyDescriptorSetLayout(dev, set_layout_, nullptr);
    vkDestroySampler(dev, sampler_, nullptr);
    vkDestroyBuffer(dev, shift_buffer_, nullptr);
    vkFreeMemory(dev, shift_memory_, nullptr);
    for (const WorkImage* w : {&target_, &depth_, &motion_, &light_, &result_}) {
        vkDestroyImageView(dev, w->view, nullptr);
        vkDestroyImage(dev, w->image, nullptr);
        if (w->memory.memory != VK_NULL_HANDLE) memory_->release(dev, w->memory);
    }
    *this = {};
}

void SceneUpscaler::begin(VkCommandBuffer cmd, bool has_scene) {
    jitter_ = has_scene ? Upscaler::jitter(picture_++, Upscaler::ratio(setup_.quality)) : Upscaler::Jitter{};
    if (!has_scene) starts_again_ = true;
    const float shift[4] = {2.0f * jitter_.x / static_cast<float>(setup_.scene.width), -2.0f * jitter_.y / static_cast<float>(setup_.scene.height)};
    static_assert(sizeof(shift) == kShiftSize);
    vkCmdUpdateBuffer(cmd, shift_buffer_, 0, sizeof(shift), shift);
    wait(cmd, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT, VK_ACCESS_2_UNIFORM_READ_BIT);
}

void SceneUpscaler::draw(VkCommandBuffer cmd, u32 command_buffer, const Scene& scene, bool first, float milliseconds) {
    const VkDevice dev = vk_->device();
    const VkDescriptorSet set = sets_[command_buffer];
    const VkDescriptorImageInfo images[] = {{sampler_, scene.color.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                            {sampler_, scene.depth.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                            {sampler_, target_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                            {}, {},
                                            {VK_NULL_HANDLE, depth_.view, VK_IMAGE_LAYOUT_GENERAL},
                                            {VK_NULL_HANDLE, motion_.view, VK_IMAGE_LAYOUT_GENERAL},
                                            {VK_NULL_HANDLE, light_.view, VK_IMAGE_LAYOUT_GENERAL},
                                            {VK_NULL_HANDLE, setup_.more_light ? result_.view : light_.view, VK_IMAGE_LAYOUT_GENERAL}};
    const VkDescriptorBufferInfo cameras[] = {{values_, scene.camera, kCameraSize}, {values_, scene.camera_before, kCameraSize}};
    std::array<VkWriteDescriptorSet, std::size(kBindings)> writes;
    for (u32 b = 0; b < writes.size(); ++b) {
        writes[b] = vk_init<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        writes[b].dstSet = set;
        writes[b].dstBinding = b;
        writes[b].descriptorCount = 1;
        writes[b].descriptorType = kBindings[b];
        if (kBindings[b] == kCamera) writes[b].pBufferInfo = &cameras[b - 3];
        else writes[b].pImageInfo = &images[b];
    }
    vkUpdateDescriptorSets(dev, static_cast<u32>(writes.size()), writes.data(), 0, nullptr);

    const auto dispatch = [&](u32 step, VkExtent2D size) {
        const Values values{{static_cast<i32>(size.width), static_cast<i32>(size.height)}, scene.has_motion};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, steps_[step]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(values), &values);
        vkCmdDispatch(cmd, (size.width + kGroup - 1) / kGroup, (size.height + kGroup - 1) / kGroup, 1);
    };
    const auto work = {&depth_, &motion_, &light_};
    for (const WorkImage* w : work) change_layout(cmd, w->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    change_layout(cmd, result_.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);  // Both steps have all of them, also what they do not use
    dispatch(0, setup_.scene);
    for (const WorkImage* w : work) change_layout(cmd, w->image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    Upscaler::Picture p;
    p.color = setup_.more_light ? image_of(light_) : scene.color;
    p.result = image_of(result_);
    p.depth = image_of(depth_);
    p.motion = image_of(motion_);
    p.jitter_x = jitter_.x;
    p.jitter_y = jitter_.y;
    p.near_plane = scene.near_plane;
    p.far_plane = scene.far_plane;
    p.field_of_view = scene.field_of_view;
    p.milliseconds = milliseconds;
    p.first = first || starts_again_;
    starts_again_ = false;
    wait(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    const bool drawn = library_->draw(cmd, p);
    wait(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    if (drawn && setup_.more_light) {
        for (const WorkImage* w : work) change_layout(cmd, w->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        dispatch(1, setup_.result);
    }
    if (drawn) {
        change_layout(cmd, result_.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        return;
    }
    if (!failed_) std::fprintf(stderr, "[b2_gfx] WARNING: %s could not make a picture\n", library_->name().c_str());
    failed_ = starts_again_ = true;
    change_layout(cmd, scene.color.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    change_layout(cmd, result_.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit whole{};
    whole.srcSubresource = whole.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    whole.srcOffsets[1] = {static_cast<i32>(setup_.scene.width), static_cast<i32>(setup_.scene.height), 1};
    whole.dstOffsets[1] = {static_cast<i32>(setup_.result.width), static_cast<i32>(setup_.result.height), 1};
    vkCmdBlitImage(cmd, scene.color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, result_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &whole, VK_FILTER_LINEAR);
    change_layout(cmd, scene.color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    change_layout(cmd, result_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

}  // namespace b2::gfx
