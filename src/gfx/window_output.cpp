#include "gfx/window_output.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace b2::gfx {

namespace {

constexpr u32 kVertexShader[] = {
#include "gfx/shaders/window_output.vert.inc"
};
constexpr u32 kFragmentShader[] = {
#include "gfx/shaders/window_output.frag.inc"
};

// SMPTE ST 2084, as in the shader
constexpr double kM1 = 0.1593017578125, kM2 = 78.84375, kC1 = 0.8359375, kC2 = 18.8515625, kC3 = 18.6875;
constexpr double kGamma = 2.2;  // Of the TVs and monitors that the game was made for
// The brightest that the game was seen to add up to is 2.7, which is 9 times the light of white. What is brighter still looks
// the same as this.
constexpr double kMostTimesWhite = 10;

struct DrawValues {
    float white, bend, bend_end, brightest;
    u32 srgb_gamma;
};

void blit(VkCommandBuffer cmd, VkImage from, VkExtent2D from_size, VkImage to, VkRect2D to_place) {
    VkImageBlit bl{};
    bl.srcSubresource = bl.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    bl.srcOffsets[1] = {static_cast<i32>(from_size.width), static_cast<i32>(from_size.height), 1};
    bl.dstOffsets[0] = {to_place.offset.x, to_place.offset.y, 0};
    bl.dstOffsets[1] = {to_place.offset.x + static_cast<i32>(to_place.extent.width), to_place.offset.y + static_cast<i32>(to_place.extent.height), 1};
    vkCmdBlitImage(cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_LINEAR);
}

// Halves the picture until the window needs at least half of its pixels on each side. Returns the size of what is left.
VkExtent2D shrink(VkCommandBuffer cmd, const ShownPicture& picture, VkExtent2D window, VkImage& source) {
    source = picture.image;
    VkExtent2D size = picture.size;
    const u32 steps = std::min(halvings(picture.size, window), static_cast<u32>(picture.halves.size()));
    for (u32 i = 0; i < steps; ++i) {
        const VkImage half = picture.halves[i];
        const VkExtent2D half_size{size.width / 2, size.height / 2};
        transition_raw(cmd, half, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        blit(cmd, source, size, half, {{0, 0}, half_size});
        transition_raw(cmd, half, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        source = half;
        size = half_size;
    }
    return size;
}

}  // namespace

VkRect2D place_in_window(VkExtent2D picture, VkExtent2D window) {
    const double scale = std::min(static_cast<double>(window.width) / picture.width, static_cast<double>(window.height) / picture.height);
    const i32 width = std::clamp(static_cast<i32>(std::lround(picture.width * scale)), 1, static_cast<i32>(window.width));
    const i32 height = std::clamp(static_cast<i32>(std::lround(picture.height * scale)), 1, static_cast<i32>(window.height));
    return {{(static_cast<i32>(window.width) - width) / 2, (static_cast<i32>(window.height) - height) / 2},
            {static_cast<u32>(width), static_cast<u32>(height)}};
}

u32 halvings(VkExtent2D picture, VkExtent2D window) {
    const u32 width = place_in_window(picture, window).extent.width;
    u32 n = 0;
    while ((picture.width >> n) > 2 * width) ++n;
    return n;
}

void copy_to_window(VkCommandBuffer cmd, const ShownPicture& picture, VkImage window_image, VkExtent2D window) {
    const VkRect2D place = place_in_window(picture.size, window);
    VkImage source = VK_NULL_HANDLE;
    const VkExtent2D size = shrink(cmd, picture, window, source);

    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (place.extent.width < window.width || place.extent.height < window.height) {  // Black bars, even if only 1 pixel wide
        transition_raw(cmd, window_image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, layout, VK_IMAGE_LAYOUT_GENERAL);
        layout = VK_IMAGE_LAYOUT_GENERAL;
        const VkClearColorValue black{};
        const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, window_image, layout, &black, 1, &whole);
    }
    transition_raw(cmd, window_image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    blit(cmd, source, size, window_image, place);
    transition_raw(cmd, window_image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
}

double pq_of_nits(double nits) {
    const double p = std::pow(std::max(nits, 0.0) / 10000, kM1);
    return std::pow((kC1 + kC2 * p) / (1 + kC3 * p), kM2);
}

double nits_of_pq(double value) {
    const double p = std::pow(std::max(value, 0.0), 1 / kM2);
    return 10000 * std::pow(std::max(p - kC1, 0.0) / (kC2 - kC3 * p), 1 / kM1);
}

float value_for_light(float times, bool srgb_gamma) {
    if (srgb_gamma && times < 1) return times <= 0.0031308f ? 12.92f * times : 1.055f * std::pow(times, 1 / 2.4f) - 0.055f;
    return std::pow(times, static_cast<float>(1 / kGamma));
}

bool LightOutput::start(VkContext& vk) {
    vk_ = &vk;
    if (create()) return true;
    stop();
    return false;
}

bool LightOutput::create() {
    const VkDevice dev = vk_->device();
    auto sci = vk_init<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(dev, &sci, nullptr, &sampler_) != VK_SUCCESS) return false;

    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, &sampler_};
    auto dslci = vk_init<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    dslci.bindingCount = 1;
    dslci.pBindings = &binding;
    if (vkCreateDescriptorSetLayout(dev, &dslci, nullptr, &set_layout_) != VK_SUCCESS) return false;
    const VkPushConstantRange values{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(DrawValues)};
    auto plci = vk_init<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &set_layout_;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &values;
    if (vkCreatePipelineLayout(dev, &plci, nullptr, &layout_) != VK_SUCCESS) return false;

    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSlots};
    auto dpci = vk_init<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    dpci.maxSets = kSlots;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &size;
    if (vkCreateDescriptorPool(dev, &dpci, nullptr, &sets_) != VK_SUCCESS) return false;
    for (Slot& s : slots_) {
        auto ai = vk_init<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        ai.descriptorPool = sets_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &set_layout_;
        if (vkAllocateDescriptorSets(dev, &ai, &s.set) != VK_SUCCESS) return false;
    }

    const auto make_shader = [&](const u32* code, std::size_t bytes, VkShaderModule& shader) {
        auto smci = vk_init<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        smci.codeSize = bytes;
        smci.pCode = code;
        return vkCreateShaderModule(dev, &smci, nullptr, &shader) == VK_SUCCESS;
    };
    return make_shader(kVertexShader, sizeof(kVertexShader), shaders_[0]) && make_shader(kFragmentShader, sizeof(kFragmentShader), shaders_[1]);
}

void LightOutput::stop() {
    if (!vk_) return;
    const VkDevice dev = vk_->device();
    for (const Pipeline& p : pipelines_) vkDestroyPipeline(dev, p.pipeline, nullptr);
    for (const VkShaderModule s : shaders_) vkDestroyShaderModule(dev, s, nullptr);
    for (const Slot& s : slots_) vkDestroyImageView(dev, s.view, nullptr);
    vkDestroyDescriptorPool(dev, sets_, nullptr);
    vkDestroyPipelineLayout(dev, layout_, nullptr);
    vkDestroyDescriptorSetLayout(dev, set_layout_, nullptr);
    vkDestroySampler(dev, sampler_, nullptr);
    *this = {};
}

VkPipeline LightOutput::pipeline_for(VkFormat format, platform::Hdr signal) {
    for (const Pipeline& p : pipelines_) {
        if (p.format == format && p.signal == signal) return p.pipeline;
    }
    const VkSpecializationMapEntry entry{0, 0, sizeof(VkBool32)};
    const VkBool32 hdr10 = signal == platform::Hdr::Hdr10 ? VK_TRUE : VK_FALSE;
    const VkSpecializationInfo constants{1, &entry, sizeof(hdr10), &hdr10};
    std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
    for (u32 i = 0; i < 2; ++i) {
        stages[i] = vk_init<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
        stages[i].stage = i == 0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[i].module = shaders_[i];
        stages[i].pName = "main";
    }
    stages[1].pSpecializationInfo = &constants;
    const auto vertices = vk_init<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    auto assembly = vk_init<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    auto viewport = vk_init<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    viewport.viewportCount = viewport.scissorCount = 1;
    auto raster = vk_init<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    raster.lineWidth = 1.0f;
    auto samples = vk_init<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState written{};
    written.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    auto blend = vk_init<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    blend.attachmentCount = 1;
    blend.pAttachments = &written;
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
    pipelines_.push_back({format, signal, pipeline});
    return pipeline;
}

void LightOutput::show(VkCommandBuffer cmd, u32 slot, const ShownPicture& picture, u32 window_image) {
    const VkImage to = vk_->swapchain_images()[window_image];
    const ScreenLight& light = vk_->screen_light();
    if (light.signal != platform::Hdr::Off && draw(cmd, slot, picture, to, vk_->swapchain_views()[window_image], vk_->swapchain_format(), vk_->swapchain_extent(), light)) {
        transition_raw(cmd, to, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        return;
    }
    copy_to_window(cmd, picture, to, vk_->swapchain_extent());  // Cuts what is above white, like the console
}

bool LightOutput::draw(VkCommandBuffer cmd, u32 slot, const ShownPicture& picture, VkImage to, VkImageView to_view, VkFormat format, VkExtent2D size, const ScreenLight& light) {
    const VkPipeline pipeline = pipeline_for(format, light.signal);
    if (pipeline == VK_NULL_HANDLE) return false;
    Slot& s = slots_[slot];
    VkImage source = VK_NULL_HANDLE;
    shrink(cmd, picture, size, source);
    auto ivci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    ivci.image = source;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = picture.format;
    ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(vk_->device(), &ivci, nullptr, &view) != VK_SUCCESS) return false;
    vkDestroyImageView(vk_->device(), std::exchange(s.view, view), nullptr);
    const VkDescriptorImageInfo info{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    auto write = vk_init<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    write.dstSet = s.set;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(vk_->device(), 1, &write, 0, nullptr);

    transition_raw(cmd, source, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition_raw(cmd, to, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

    const VkRect2D place = place_in_window(picture.size, size);
    auto attachment = vk_init<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    attachment.imageView = to_view;
    attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;  // Black bars
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    auto ri = vk_init<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    ri.renderArea = {{0, 0}, size};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &attachment;
    vkCmdBeginRendering(cmd, &ri);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &s.set, 0, nullptr);
    const VkViewport viewport{static_cast<float>(place.offset.x), static_cast<float>(place.offset.y), static_cast<float>(place.extent.width), static_cast<float>(place.extent.height), 0, 1};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &place);
    // Where the curve of BT.2408 starts to bend, with the brightest of the game in place of the brightest of a movie. Below it
    // everything stays as it is. A screen that can show all of it needs no bend.
    const double brightest = pq_of_nits(kMostTimesWhite * std::max(light.picture, light.hud)), most = std::min(pq_of_nits(light.peak), brightest);
    const double bend = std::max(1.5 * most - 0.5 * brightest, 0.0);
    const DrawValues values{light.picture, static_cast<float>(nits_of_pq(bend)), static_cast<float>(most), static_cast<float>(brightest), light.srgb_gamma ? 1u : 0u};
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(values), &values);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    transition_raw(cmd, source, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    return true;
}

}  // namespace b2::gfx
