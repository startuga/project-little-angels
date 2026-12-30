#include "gfx/menu_output.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>

namespace b2::gfx {

namespace {

constexpr u32 kVertexShader[] = {
#include "gfx/shaders/window_output.vert.inc"
};
constexpr u32 kFragmentShader[] = {
#include "gfx/shaders/menu_output.frag.inc"
};
constexpr VkFormat kMenuFormat = VK_FORMAT_B8G8R8A8_UNORM;

}  // namespace

bool MenuOutput::start(VkContext& vk) {
    vk_ = &vk;
    if (create()) return true;
    stop();
    return false;
}

bool MenuOutput::create() {
    const VkDevice dev = vk_->device();
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    auto dslci = vk_init<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    dslci.bindingCount = 1;
    dslci.pBindings = &binding;
    if (vkCreateDescriptorSetLayout(dev, &dslci, nullptr, &set_layout_) != VK_SUCCESS) return false;
    const VkPushConstantRange values{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Values)};
    auto plci = vk_init<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &set_layout_;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &values;
    if (vkCreatePipelineLayout(dev, &plci, nullptr, &layout_) != VK_SUCCESS) return false;
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1};
    auto dpci = vk_init<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    dpci.maxSets = 1;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &size;
    if (vkCreateDescriptorPool(dev, &dpci, nullptr, &sets_) != VK_SUCCESS) return false;
    auto dsai = vk_init<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    dsai.descriptorPool = sets_;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &set_layout_;
    if (vkAllocateDescriptorSets(dev, &dsai, &set_) != VK_SUCCESS) return false;

    const auto make_shader = [&](const u32* code, usize bytes, VkShaderModule& shader) {
        auto smci = vk_init<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        smci.codeSize = bytes;
        smci.pCode = code;
        return vkCreateShaderModule(dev, &smci, nullptr, &shader) == VK_SUCCESS;
    };
    auto cbai = vk_init<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    cbai.commandPool = vk_->command_pool();
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    auto fci = vk_init<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    return make_shader(kVertexShader, sizeof(kVertexShader), vertex_) && make_shader(kFragmentShader, sizeof(kFragmentShader), fragment_) &&
           vkAllocateCommandBuffers(dev, &cbai, &cmd_) == VK_SUCCESS && vkCreateFence(dev, &fci, nullptr, &shown_) == VK_SUCCESS;
}

void MenuOutput::stop() {
    if (!vk_) return;
    const VkDevice dev = vk_->device();
    drop_picture();
    for (const VkSemaphore s : drawn_) vkDestroySemaphore(dev, s, nullptr);
    vkDestroyFence(dev, acquired_, nullptr);
    vkDestroyFence(dev, shown_, nullptr);
    if (cmd_) vkFreeCommandBuffers(dev, vk_->command_pool(), 1, &cmd_);
    for (const auto& [_, p] : pipelines_) vkDestroyPipeline(dev, p, nullptr);
    vkDestroyShaderModule(dev, vertex_, nullptr);
    vkDestroyShaderModule(dev, fragment_, nullptr);
    vkDestroyDescriptorPool(dev, sets_, nullptr);
    vkDestroyPipelineLayout(dev, layout_, nullptr);
    vkDestroyDescriptorSetLayout(dev, set_layout_, nullptr);
    *this = {};
}

void MenuOutput::drop_picture() {
    const VkDevice dev = vk_->device();
    vkDestroyImageView(dev, view_, nullptr);
    vkDestroyImage(dev, image_, nullptr);
    vkDestroyBuffer(dev, pixels_, nullptr);
    vkFreeMemory(dev, image_memory_, nullptr);
    vkFreeMemory(dev, pixels_memory_, nullptr);
    view_ = VK_NULL_HANDLE;
    image_ = VK_NULL_HANDLE;
    pixels_ = VK_NULL_HANDLE;
    image_memory_ = pixels_memory_ = VK_NULL_HANDLE;
    mapped_ = nullptr;
    size_ = {};
    serial_ = 0;
}

bool MenuOutput::fit(const menu::GameMenu::Picture& menu) {
    if (size_ == menu.size) return true;
    drop_picture();
    const VkDevice dev = vk_->device();
    const auto reserve = [&](const VkMemoryRequirements& req, VkMemoryPropertyFlags props, VkDeviceMemory& memory) {
        auto mai = vk_init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = vk_->find_memory_type(req.memoryTypeBits, props);
        return mai.memoryTypeIndex != UINT32_MAX && vkAllocateMemory(dev, &mai, nullptr, &memory) == VK_SUCCESS;
    };
    auto ici = vk_init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = kMenuFormat;
    ici.extent = {menu.size.width, menu.size.height, 1};
    ici.mipLevels = ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (vkCreateImage(dev, &ici, nullptr, &image_) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(dev, image_, &req);
    if (!reserve(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, image_memory_) || vkBindImageMemory(dev, image_, image_memory_, 0) != VK_SUCCESS) return false;
    auto ivci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    ivci.image = image_;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = kMenuFormat;
    ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(dev, &ivci, nullptr, &view_) != VK_SUCCESS) return false;
    auto bci = vk_init<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    bci.size = VkDeviceSize{menu.size.width} * menu.size.height * 4;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (vkCreateBuffer(dev, &bci, nullptr, &pixels_) != VK_SUCCESS) return false;
    vkGetBufferMemoryRequirements(dev, pixels_, &req);
    if (!reserve(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, pixels_memory_) ||
        vkBindBufferMemory(dev, pixels_, pixels_memory_, 0) != VK_SUCCESS ||
        vkMapMemory(dev, pixels_memory_, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&mapped_)) != VK_SUCCESS) return false;
    const VkDescriptorImageInfo info{VK_NULL_HANDLE, view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    auto write = vk_init<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    write.dstSet = set_;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(dev, 1, &write, 0, nullptr);
    size_ = menu.size;
    return true;
}

VkPipeline MenuOutput::pipeline_for(VkFormat format) {
    for (const auto& [its, pipeline] : pipelines_) {
        if (its == format) return pipeline;
    }
    std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
    for (u32 i = 0; i < 2; ++i) {
        stages[i] = vk_init<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
        stages[i].stage = i == 0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[i].module = i == 0 ? vertex_ : fragment_;
        stages[i].pName = "main";
    }
    const auto vertices = vk_init<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    auto assembly = vk_init<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    auto viewport = vk_init<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    viewport.viewportCount = viewport.scissorCount = 1;
    auto raster = vk_init<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    raster.lineWidth = 1.0f;
    auto samples = vk_init<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState over{};
    over.blendEnable = VK_TRUE;
    over.srcColorBlendFactor = over.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    over.dstColorBlendFactor = over.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    over.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    auto blend = vk_init<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    blend.attachmentCount = 1;
    blend.pAttachments = &over;
    constexpr VkDynamicState kDynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    auto dynamic = vk_init<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    dynamic.dynamicStateCount = static_cast<u32>(std::size(kDynamic));
    dynamic.pDynamicStates = kDynamic;
    auto rendering = vk_init<VkPipelineRenderingCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &format;
    auto ci = vk_init<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    ci.pNext = &rendering;
    ci.stageCount = static_cast<u32>(stages.size());
    ci.pStages = stages.data();
    ci.pVertexInputState = &vertices;
    ci.pInputAssemblyState = &assembly;
    ci.pViewportState = &viewport;
    ci.pRasterizationState = &raster;
    ci.pMultisampleState = &samples;
    ci.pColorBlendState = &blend;
    ci.pDynamicState = &dynamic;
    ci.layout = layout_;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(vk_->device(), VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline) != VK_SUCCESS) pipeline = VK_NULL_HANDLE;
    pipelines_.push_back({format, pipeline});
    return pipeline;
}

// Waits a moment for an image of the window. There may be none for long when it cannot be seen.
bool MenuOutput::get_window_image() {
    const VkDevice dev = vk_->device();
    if (swapchain_serial_ != vk_->swapchain_serial()) {
        swapchain_serial_ = vk_->swapchain_serial();
        window_image_.reset();
        vkDestroyFence(dev, acquired_, nullptr);
        const auto fci = vk_init<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
        vkCreateFence(dev, &fci, nullptr, &acquired_);
    }
    constexpr u64 kMoment = 50'000'000;  // Nanoseconds
    if (!window_image_) {
        u32 index = 0;
        const VkResult r = vkAcquireNextImageKHR(dev, vk_->swapchain(), kMoment, VK_NULL_HANDLE, acquired_, &index);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) vk_->mark_swapchain_stale();
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return false;
        window_image_ = index;
    }
    if (vkWaitForFences(dev, 1, &acquired_, VK_TRUE, kMoment) != VK_SUCCESS) return false;
    vkResetFences(dev, 1, &acquired_);
    return true;
}

void MenuOutput::show(const ShownPicture& picture, VkImageLayout layout, LightOutput* light, const menu::GameMenu::Picture& menu) {
    if (!vk_->ensure_swapchain()) return;
    const VkDevice dev = vk_->device();
    vkWaitForFences(dev, 1, &shown_, VK_TRUE, UINT64_MAX);
    if (!fit(menu)) {
        drop_picture();
        return;
    }
    if (!get_window_image()) return;
    const u32 index = *std::exchange(window_image_, std::nullopt);
    while (drawn_.size() < vk_->swapchain_images().size()) {
        const auto sci = vk_init<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
        vkCreateSemaphore(dev, &sci, nullptr, &drawn_.emplace_back());
    }

    vkResetCommandBuffer(cmd_, 0);
    auto bi = vk_init<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd_, &bi);
    transition_raw(cmd_, picture.image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    if (light) light->show(cmd_, 0, picture, index);
    else copy_to_window(cmd_, picture, vk_->swapchain_images()[index], vk_->swapchain_extent());
    transition_raw(cmd_, picture.image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, layout);
    draw(cmd_, index, menu);
    vkEndCommandBuffer(cmd_);

    auto si = vk_init<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd_;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &drawn_[index];
    vkResetFences(dev, 1, &shown_);
    vk_->submit(1, &si, shown_);
    const VkSwapchainKHR swapchain = vk_->swapchain();
    auto pi = vk_init<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &drawn_[index];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain;
    pi.pImageIndices = &index;
    const VkResult r = vk_->present(pi);
    if (r == VK_SUBOPTIMAL_KHR || r == VK_ERROR_OUT_OF_DATE_KHR) vk_->mark_swapchain_stale();
}

void MenuOutput::draw(VkCommandBuffer cmd, u32 window_image, const menu::GameMenu::Picture& menu) {
    const VkPipeline pipeline = pipeline_for(vk_->swapchain_format());
    const VkExtent2D window = vk_->swapchain_extent();
    if (pipeline == VK_NULL_HANDLE || menu.x >= window.width || menu.y >= window.height) return;
    if (serial_ != menu.serial) {
        std::memcpy(mapped_, menu.pixels.data(), menu.pixels.size());
        transition_raw(cmd, image_, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy all{};
        all.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        all.imageExtent = {size_.width, size_.height, 1};
        vkCmdCopyBufferToImage(cmd, pixels_, image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &all);
        transition_raw(cmd, image_, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        serial_ = menu.serial;
    }
    const VkImage to = vk_->swapchain_images()[window_image];
    transition_raw(cmd, to, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    auto attachment = vk_init<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    attachment.imageView = vk_->swapchain_views()[window_image];
    attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    const VkRect2D place{{static_cast<i32>(menu.x), static_cast<i32>(menu.y)}, {std::min(size_.width, window.width - menu.x), std::min(size_.height, window.height - menu.y)}};
    auto ri = vk_init<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    ri.renderArea = place;
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &attachment;
    vkCmdBeginRendering(cmd, &ri);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set_, 0, nullptr);
    const VkViewport viewport{0, 0, static_cast<float>(window.width), static_cast<float>(window.height), 0, 1};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &place);
    const ScreenLight& light = vk_->screen_light();
    const Values values{place.offset.x, place.offset.y, static_cast<i32>(light.signal), light.hud};
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(values), &values);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    transition_raw(cmd, to, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
}

void MenuOutput::finish() {
    if (!vk_) return;
    vkWaitForFences(vk_->device(), 1, &shown_, VK_TRUE, UINT64_MAX);
    if (window_image_ && swapchain_serial_ == vk_->swapchain_serial()) vk_->mark_swapchain_stale();  // Only a new one has it free again
}

}  // namespace b2::gfx
