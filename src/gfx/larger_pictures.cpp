#include "gfx/larger_pictures.hpp"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>

namespace b2::gfx {

namespace {

constexpr u32 kShader[] = {
#include "gfx/shaders/larger_picture.inc"
};
// The steps of the shader
enum Step : u32 { kStart, kHard, kGreyAcross, kGreyDown, kSlopes, kLinesAcross, kLinesDown, kAlong, kSharpen, kFinish };

constexpr u32 kPart = 128;     // Pixels of the small picture on each side of a part
constexpr u32 kMargin = 16;    // More of them around it, which change what is in it
constexpr u32 kPartWithMargin = kPart + 2 * kMargin;
constexpr u32 kSharpenings = 2;       // For each time that the picture gets larger
constexpr u32 kLargestSide = 8192, kMostPixels = 1u << 25;
constexpr double kMillisecondsPerFrame = 1.5;
constexpr u32 kMostPartsPerFrame = 16;
constexpr u64 kUnusedFor = 120;  // Submissions, from which on a picture can give its memory to another
constexpr u64 kTryAgain = 30;
constexpr u64 kWaitPerChange = 8, kLongestWait = 120;  // Submissions, so that a picture that changes all the time is left alone

struct PartValues {
    i32 origin[2], size[2], first[2], last[2], source_size[2], times;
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

void change_level(VkCommandBuffer cmd, VkImage image, u32 level, VkImageLayout from, VkImageLayout to) {
    auto b = vk_init<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, 1, 0, 1};
    auto dep = vk_init<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
}

u64 number_of(std::span<const u8> bytes) {
    constexpr u64 kMix = 0x9E3779B97F4A7C15ULL;
    std::array<u64, 4> sums = {bytes.size(), 1, 2, 3};
    std::size_t at = 0;
    for (; at + sizeof(sums) <= bytes.size(); at += sizeof(sums)) {
        std::array<u64, 4> next;
        std::memcpy(next.data(), bytes.data() + at, sizeof(next));
        for (u32 i = 0; i < 4; ++i) sums[i] = std::rotl((sums[i] ^ next[i]) * kMix, 29);
    }
    std::array<u64, 4> rest{};
    std::memcpy(rest.data(), bytes.data() + at, bytes.size() - at);
    u64 all = 0;
    for (u32 i = 0; i < 4; ++i) all = std::rotl((all ^ sums[i] ^ rest[i]) * kMix, 31);
    return all;
}

}  // namespace

u32 LargerPictures::times_for(u32 width, u32 height, u32 wanted) {
    constexpr u32 kOnlyAColor = 16;
    if (width <= kOnlyAColor && height <= kOnlyAColor) return 0;
    u32 times = std::min(wanted, kLargestSide / std::max(width, height));
    while (times >= 2 && u64{width} * height * times * times > kMostPixels) --times;
    return times >= 2 ? times : 0;
}

u32 LargerPictures::parts_of(const Source& source) {
    return ((source.width + kPart - 1) / kPart) * ((source.height + kPart - 1) / kPart);
}

bool LargerPictures::make_image(VkFormat format, u32 width, u32 height, u32 levels, VkImageUsageFlags usage, VkImage& image, ImageMemory::Allocation& memory) {
    auto ici = vk_init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {width, height, 1};
    ici.mipLevels = levels;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = usage;
    if (vkCreateImage(vk_->device(), &ici, nullptr, &image) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(vk_->device(), image, &req);
    memory = memory_->allocate(*vk_, req, true);
    if (memory.memory != VK_NULL_HANDLE && vkBindImageMemory(vk_->device(), image, memory.memory, memory.offset) == VK_SUCCESS) return true;
    if (memory.memory != VK_NULL_HANDLE) memory_->release(vk_->device(), memory);
    vkDestroyImage(vk_->device(), image, nullptr);
    image = VK_NULL_HANDLE;
    return false;
}

bool LargerPictures::start(VkContext& vk, ImageMemory& memory, u32 times, VkDeviceSize most_memory, u32 places, Show show) {
    vk_ = &vk;
    memory_ = &memory;
    times_ = times;
    most_ = most_memory;
    for (u32 i = places; i > 0; --i) free_places_.push_back(i - 1);
    show_ = std::move(show);
    if (create(times)) return true;
    stop();
    return false;
}

bool LargerPictures::create(u32 times) {
    const VkDevice dev = vk_->device();
    const auto view_of = [&](VkImage image, VkFormat format, u32 levels, VkImageView& view) {
        auto ci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        ci.image = image;
        ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ci.format = format;
        ci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
        return vkCreateImageView(dev, &ci, nullptr, &view) == VK_SUCCESS;
    };
    const u32 side = kPartWithMargin * times;
    const auto make_work = [&](WorkImage& w, VkFormat format, u32 size) {
        return make_image(format, size, size, 1, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, w.image, w.memory) && view_of(w.image, format, 1, w.view);
    };
    for (u32 i = 0; i < 2; ++i) {
        if (!make_work(colors_[i], VK_FORMAT_R16G16B16A16_SFLOAT, side) || !make_work(lines_[i], VK_FORMAT_R32G32B32A32_SFLOAT, side)) return false;
    }
    if (!make_work(hard_, VK_FORMAT_R32_SFLOAT, kPartWithMargin)) return false;

    auto sci = vk_init<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(dev, &sci, nullptr, &sampler_) != VK_SUCCESS) return false;

    constexpr VkDescriptorType kRead = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kWork = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    const std::array<std::vector<VkDescriptorType>, 2> bindings = {{{kRead, kWork, kWork, kWork, kWork}, {kRead, kWork}}};
    for (u32 set = 0; set < 2; ++set) {
        std::vector<VkDescriptorSetLayoutBinding> list;
        for (const VkDescriptorType type : bindings[set]) list.push_back({static_cast<u32>(list.size()), type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
        auto ci = vk_init<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        ci.bindingCount = static_cast<u32>(list.size());
        ci.pBindings = list.data();
        if (vkCreateDescriptorSetLayout(dev, &ci, nullptr, &set_layouts_[set]) != VK_SUCCESS) return false;
    }
    const u32 work_sets = 4, picture_sets = static_cast<u32>(batches_.size());
    const VkDescriptorPoolSize sizes[] = {{kRead, work_sets + picture_sets}, {kWork, 4 * work_sets + picture_sets}};
    auto dpci = vk_init<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    dpci.maxSets = work_sets + picture_sets;
    dpci.poolSizeCount = 2;
    dpci.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(dev, &dpci, nullptr, &sets_) != VK_SUCCESS) return false;
    const auto new_set = [&](u32 kind, VkDescriptorSet& set) {
        auto ai = vk_init<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        ai.descriptorPool = sets_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &set_layouts_[kind];
        return vkAllocateDescriptorSets(dev, &ai, &set) == VK_SUCCESS;
    };
    for (u32 c = 0; c < 2; ++c) {
        for (u32 l = 0; l < 2; ++l) {
            if (!new_set(0, work_sets_[c][l])) return false;
            const VkDescriptorImageInfo images[] = {{sampler_, colors_[c].view, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, colors_[1 - c].view, VK_IMAGE_LAYOUT_GENERAL},
                                                    {VK_NULL_HANDLE, lines_[l].view, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, lines_[1 - l].view, VK_IMAGE_LAYOUT_GENERAL},
                                                    {VK_NULL_HANDLE, hard_.view, VK_IMAGE_LAYOUT_GENERAL}};
            std::array<VkWriteDescriptorSet, 5> writes{};
            for (u32 b = 0; b < writes.size(); ++b) {
                writes[b] = vk_init<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
                writes[b].dstSet = work_sets_[c][l];
                writes[b].dstBinding = b;
                writes[b].descriptorCount = 1;
                writes[b].descriptorType = b == 0 ? kRead : kWork;
                writes[b].pImageInfo = &images[b];
            }
            vkUpdateDescriptorSets(dev, static_cast<u32>(writes.size()), writes.data(), 0, nullptr);
        }
    }

    const VkPushConstantRange values{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PartValues)};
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
    std::array<VkComputePipelineCreateInfo, kSteps> pcis{};
    std::array<VkSpecializationInfo, kSteps> infos{};
    std::array<u32, kSteps> numbers{};
    const VkSpecializationMapEntry entry{0, 0, sizeof(u32)};
    for (u32 i = 0; i < kSteps; ++i) {
        numbers[i] = i;
        infos[i] = {1, &entry, sizeof(u32), &numbers[i]};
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

    for (Batch& b : batches_) {
        auto ai = vk_init<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        ai.commandPool = vk_->command_pool();
        ai.commandBufferCount = 1;
        auto fci = vk_init<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (vkAllocateCommandBuffers(dev, &ai, &b.cmd) != VK_SUCCESS || vkCreateFence(dev, &fci, nullptr, &b.fence) != VK_SUCCESS || !new_set(1, b.picture_set)) return false;
        if (vk_->limits().timestampComputeAndGraphics) {
            auto qci = vk_init<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
            qci.queryType = VK_QUERY_TYPE_TIMESTAMP;
            qci.queryCount = 2;
            if (vkCreateQueryPool(dev, &qci, nullptr, &b.times) != VK_SUCCESS) b.times = VK_NULL_HANDLE;
        }
    }
    VkCommandBuffer cmd = vk_->begin_immediate();
    for (const WorkImage* w : {&colors_[0], &colors_[1], &lines_[0], &lines_[1], &hard_}) change_level(cmd, w->image, 0, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    vk_->end_immediate(cmd);
    return true;
}

void LargerPictures::stop() {
    if (!vk_) return;
    const VkDevice dev = vk_->device();
    for (auto& [_, p] : pictures_) destroy(p.made, p.place);
    for (const Retired& r : retired_) destroy(r.made, r.place);
    for (WorkImage* w : {&colors_[0], &colors_[1], &lines_[0], &lines_[1], &hard_}) {
        if (w->view) vkDestroyImageView(dev, w->view, nullptr);
        if (!w->image) continue;
        vkDestroyImage(dev, w->image, nullptr);
        memory_->release(dev, w->memory);
    }
    for (const Batch& b : batches_) {
        if (b.cmd) vkFreeCommandBuffers(dev, vk_->command_pool(), 1, &b.cmd);
        if (b.fence) vkDestroyFence(dev, b.fence, nullptr);
        if (b.times) vkDestroyQueryPool(dev, b.times, nullptr);
    }
    for (VkPipeline p : steps_) vkDestroyPipeline(dev, p, nullptr);
    vkDestroyPipelineLayout(dev, layout_, nullptr);
    vkDestroyDescriptorPool(dev, sets_, nullptr);
    for (VkDescriptorSetLayout l : set_layouts_) vkDestroyDescriptorSetLayout(dev, l, nullptr);
    vkDestroySampler(dev, sampler_, nullptr);
    *this = {};
}

void LargerPictures::destroy(const Made& made, u32 place) {
    if (!made.image) return;
    free_places_.push_back(place);
    vkDestroyImageView(vk_->device(), made.view, nullptr);
    vkDestroyImageView(vk_->device(), made.first_level, nullptr);
    vkDestroyImage(vk_->device(), made.image, nullptr);
    memory_->release(vk_->device(), made.memory);
}

// What is drawn up to now can still use it
void LargerPictures::drop(Picture& picture, u64 submission) {
    if (picture.made.image) {
        used_ -= picture.made.memory.size;
        retired_.push_back({picture.made, picture.place, submission});
    }
    picture.made = {};
    picture.place = kNone;
    picture.state = State::Waiting;
}

u32 LargerPictures::find_version(u64 id, u32 version, const Source& source, const Overlay* overlay, u64 submission) {
    if (!vk_) return kNone;
    Picture& p = pictures_[version_id(id, version)];
    if (!p.source.view) {
        p.source = source;
        p.overlay = overlay;
        if (version != 0) p.pixels = pictures_[id].pixels;
        p.wait_for = std::max(p.wait_for, submission);
        if (times_for(source.width, source.height, times_) == 0) p.state = State::NotWorthIt;
    }
    if (p.source.view != source.view) return kNone;
    p.last_use = submission;
    return p.state == State::Ready ? p.place : kNone;
}

void LargerPictures::changed(u64 id, std::span<const u8> pixels, u64 submission) {
    if (!vk_) return;
    const u64 number = number_of(pixels);
    pictures_.try_emplace(id);
    for (u32 version = 0; version < kVersions; ++version) {
        const auto it = pictures_.find(version_id(id, version));
        if (it == pictures_.end() || it->second.pixels == number) continue;
        Picture& p = it->second;
        if (p.state != State::NotWorthIt) drop(p, submission);
        p.pixels = number;
        p.wait_for = submission + std::min(kWaitPerChange * p.changes++, kLongestWait);
    }
}

void LargerPictures::forget(u64 id) {
    for (u32 version = 0; version < kVersions; ++version) {
        const auto it = pictures_.find(version_id(id, version));
        if (it == pictures_.end()) continue;
        if (it->second.made.image) {
            used_ -= it->second.made.memory.size;
            destroy(it->second.made, it->second.place);
        }
        pictures_.erase(it);
    }
}

// Gives up the ones that were not drawn for longest
bool LargerPictures::make_room(VkDeviceSize size, u64 submission) {
    while (used_ + size > most_) {
        Picture* oldest = nullptr;
        for (auto& [_, p] : pictures_) {
            if (p.made.image && !p.overlay && p.last_use + kUnusedFor < submission && (!oldest || p.last_use < oldest->last_use)) oldest = &p;
        }
        if (!oldest) return false;
        drop(*oldest, submission);
    }
    return true;
}

bool LargerPictures::begin_picture(Picture& p, u64 submission) {
    const VkDevice dev = vk_->device();
    for (p.times = times_for(p.source.width, p.source.height, times_); p.times >= 2; --p.times) {
        if (p.overlay && p.times != p.overlay->times) break;
        const u32 w = p.source.width * p.times, h = p.source.height * p.times;
        if (!make_room(VkDeviceSize{w} * h * 4 * 4 / 3, submission)) continue;
        Made m;
        // The smallest one is not smaller than the picture of the game, which has no others
        m.levels = std::min(static_cast<u32>(std::bit_width(p.times)), static_cast<u32>(std::bit_width(std::min(w, h))));
        if (!make_image(VK_FORMAT_R8G8B8A8_UNORM, w, h, m.levels, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        m.image, m.memory)) continue;
        auto ci = vk_init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        ci.image = m.image;
        ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ci.format = VK_FORMAT_R8G8B8A8_UNORM;
        ci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, m.levels, 0, 1};
        vkCreateImageView(dev, &ci, nullptr, &m.view);
        ci.subresourceRange.levelCount = 1;
        vkCreateImageView(dev, &ci, nullptr, &m.first_level);
        used_ += m.memory.size;
        p.made = m;
        p.place = free_places_.back();
        free_places_.pop_back();
        p.next_part = 0;
        p.state = State::Making;
        return true;
    }
    p.wait_for = submission + kTryAgain;  // There may be room by then
    return false;
}

void LargerPictures::make_part(VkCommandBuffer cmd, const Batch& batch, const Picture& p, u32 part) {
    const auto put = [&](u32 axis, u32 number, u32 size, PartValues& v) {
        const i32 times = static_cast<i32>(p.times);
        const i32 first = static_cast<i32>(number * kPart), last = std::min(first + static_cast<i32>(kPart), static_cast<i32>(size));
        const i32 from = std::max(first - static_cast<i32>(kMargin), 0), to = std::min(last + static_cast<i32>(kMargin), static_cast<i32>(size));
        v.origin[axis] = from * times;
        v.size[axis] = (to - from) * times;
        v.first[axis] = (first - from) * times;
        v.last[axis] = (last - from) * times;
        v.source_size[axis] = static_cast<i32>(size);
    };
    PartValues v{};
    const u32 across = (p.source.width + kPart - 1) / kPart;
    put(0, part % across, p.source.width, v);
    put(1, part / across, p.source.height, v);
    v.times = static_cast<i32>(p.times);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(v), &v);

    u32 colors = 0, lines = 0;  // Which of the two is read
    const auto run = [&](Step step) {
        const VkDescriptorSet sets[] = {work_sets_[colors][lines], batch.picture_set};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, steps_[step]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 2, sets, 0, nullptr);
        const u32 smaller = step == kHard ? p.times : 1;
        vkCmdDispatch(cmd, (static_cast<u32>(v.size[0]) / smaller + 7) / 8, (static_cast<u32>(v.size[1]) / smaller + 7) / 8, 1);
        wait_for_step(cmd);
        if (step == kStart || step == kAlong || step == kSharpen) colors ^= 1;
        else if (step != kHard && step != kFinish) lines ^= 1;
    };
    const auto find_lines = [&] {
        for (const Step s : {kGreyAcross, kGreyDown, kSlopes, kLinesAcross, kLinesDown}) run(s);
    };
    run(kStart);
    run(kHard);
    find_lines();
    run(kAlong);
    for (u32 i = 0; i < kSharpenings * p.times; ++i) {
        constexpr u32 kSameLines = 4;
        if (i % kSameLines == 0) find_lines();
        run(kSharpen);
    }
    run(kFinish);
}

// The first level is in VK_IMAGE_LAYOUT_GENERAL, and so it stays
void LargerPictures::lay_over(VkCommandBuffer cmd, const Picture& p) {
    auto b = vk_init<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
    b.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    b.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    b.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
    auto dep = vk_init<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
    const Overlay& o = *p.overlay;
    if (!o.copies.empty()) vkCmdCopyImage(cmd, p.made.image, VK_IMAGE_LAYOUT_GENERAL, p.made.image, VK_IMAGE_LAYOUT_GENERAL, static_cast<u32>(o.copies.size()), o.copies.data());
    if (!o.places.empty()) vkCmdCopyBufferToImage(cmd, o.drawings, p.made.image, VK_IMAGE_LAYOUT_GENERAL, static_cast<u32>(o.places.size()), o.places.data());
}

void LargerPictures::make_levels(VkCommandBuffer cmd, const Picture& p) {
    const auto side = [](u32 size, u32 level) { return static_cast<i32>(std::max(1u, size >> level)); };
    const u32 w = p.source.width * p.times, h = p.source.height * p.times;
    for (u32 level = 0; level < p.made.levels; ++level) {
        change_level(cmd, p.made.image, level, level == 0 ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        if (level + 1 < p.made.levels) {
            change_level(cmd, p.made.image, level + 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
            blit.srcOffsets[1] = {side(w, level), side(h, level), 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level + 1, 0, 1};
            blit.dstOffsets[1] = {side(w, level + 1), side(h, level + 1), 1};
            vkCmdBlitImage(cmd, p.made.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p.made.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
        }
        change_level(cmd, p.made.image, level, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
}

bool LargerPictures::has_work() const {
    return std::ranges::any_of(pictures_, [](const auto& p) { return p.second.state == State::Making || (p.second.state == State::Waiting && p.second.last_use != 0); });
}

void LargerPictures::work(const Progress& progress) {
    if (!vk_) return;
    const VkDevice dev = vk_->device();
    std::erase_if(retired_, [&](const Retired& r) {
        if (r.submission > progress.finished) return false;
        destroy(r.made, r.place);
        return true;
    });

    Batch& b = batches_[batch_];
    if (vkGetFenceStatus(dev, b.fence) != VK_SUCCESS) return;  // The graphics card has enough to do
    if (b.parts != 0 && b.times) {
        u64 at[2]{};
        if (vkGetQueryPoolResults(dev, b.times, 0, 2, sizeof(at), at, sizeof(u64), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && at[1] > at[0]) {
            part_ms_ = static_cast<double>(at[1] - at[0]) * vk_->limits().timestampPeriod / 1e6 / b.parts;
        }
    }
    b.parts = 0;

    auto it = pictures_.find(making_);
    if (it == pictures_.end() || it->second.state != State::Making) {
        it = pictures_.end();
        for (auto p = pictures_.begin(); p != pictures_.end(); ++p) {  // The one that was drawn last
            if (p->second.state != State::Waiting || p->second.last_use == 0 || p->second.wait_for > progress.finished) continue;
            if (it == pictures_.end() || p->second.last_use > it->second.last_use) it = p;
        }
        if (it == pictures_.end() || free_places_.empty() || !begin_picture(it->second, progress.next)) return;
        making_ = it->first;
    }
    Picture& p = it->second;

    const VkDescriptorImageInfo images[] = {{sampler_, p.source.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}, {VK_NULL_HANDLE, p.made.first_level, VK_IMAGE_LAYOUT_GENERAL}};
    std::array<VkWriteDescriptorSet, 2> writes{};
    for (u32 i = 0; i < 2; ++i) {
        writes[i] = vk_init<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        writes[i].dstSet = b.picture_set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[i].pImageInfo = &images[i];
    }
    vkUpdateDescriptorSets(dev, 2, writes.data(), 0, nullptr);

    auto bi = vk_init<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkResetFences(dev, 1, &b.fence);
    vkResetCommandBuffer(b.cmd, 0);
    vkBeginCommandBuffer(b.cmd, &bi);
    if (b.times) {
        vkCmdResetQueryPool(b.cmd, b.times, 0, 2);
        vkCmdWriteTimestamp2(b.cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, b.times, 0);
    }
    if (p.next_part == 0) change_level(b.cmd, p.made.image, 0, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    wait_for_step(b.cmd);  // The part before used the same images
    const u32 parts = parts_of(p.source);
    const u32 fit = part_ms_ > 0 ? static_cast<u32>(std::clamp(kMillisecondsPerFrame / part_ms_, 1.0, double{kMostPartsPerFrame})) : 1;
    for (; b.parts < fit && p.next_part < parts; ++b.parts) make_part(b.cmd, b, p, p.next_part++);
    if (b.times) vkCmdWriteTimestamp2(b.cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, b.times, 1);
    if (p.next_part == parts) {
        if (p.overlay) lay_over(b.cmd, p);
        make_levels(b.cmd, p);
        p.state = State::Ready;
        show_(p.place, p.made.image, p.made.view);
    }
    vkEndCommandBuffer(b.cmd);
    auto si = vk_init<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    si.commandBufferCount = 1;
    si.pCommandBuffers = &b.cmd;
    if (const VkResult r = vk_->submit(1, &si, b.fence); r != VK_SUCCESS) std::fprintf(stderr, "[b2_gfx] ERROR: vkQueueSubmit (larger pictures) failed: %d\n", static_cast<int>(r));
    batch_ = (batch_ + 1) % static_cast<u32>(batches_.size());
}

}  // namespace b2::gfx
