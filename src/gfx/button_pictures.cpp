#include "gfx/button_pictures.hpp"

#include "gfx/button_icons.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace b2::gfx {

using platform::ButtonSet;
using rt::ButtonSign;

namespace {

constexpr VkImageSubresourceLayers kFirstLevel{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};

VkOffset3D corner(const rt::SignPlace& p, u32 times) { return {static_cast<i32>(p.x * times), static_cast<i32>(p.y * times), 0}; }
VkExtent3D size(const rt::SignPlace& p, u32 times) { return {p.w * times, p.h * times, 1}; }

}  // namespace

void ButtonPictures::start(VkContext& vk, LargerPictures& larger, u32 times, std::vector<ButtonSet> sets) {
    vk_ = &vk;
    larger_ = &larger;
    times_ = times;
    sets_ = std::move(sets);
    places_.fill(LargerPictures::kNone);
}

void ButtonPictures::stop() {
    if (!vk_) return;
    drop_drawings();
    *this = {};
}

void ButtonPictures::drop_drawings() {
    if (drawing_.valid()) drawing_.wait();
    drawing_ = {};
    vkDestroyBuffer(vk_->device(), buffer_, nullptr);
    vkFreeMemory(vk_->device(), memory_, nullptr);
    buffer_ = VK_NULL_HANDLE;
    memory_ = VK_NULL_HANDLE;
    drawn_ = ready_ = false;
    rt::set_new_signs_drawn(false);
    places_.fill(LargerPictures::kNone);
}

ButtonPictures::Drawings ButtonPictures::draw(const rt::SignPlaces& places, const std::vector<ButtonSet>& sets, u32 times) {
    Drawings all;
    for (const ButtonSet set : sets) {
        for (u32 i = 0; i < rt::kButtonSigns; ++i) {
            const std::vector<u8> icon = draw_button_icon(set, static_cast<ButtonSign>(i), places[i].w, places[i].h, times);
            if (icon.empty()) continue;
            all.places[static_cast<u32>(set)].push_back({all.pixels.size(), 0, 0, kFirstLevel, corner(places[i], times), size(places[i], times)});
            all.pixels.insert(all.pixels.end(), icon.begin(), icon.end());
        }
    }
    return all;
}

// Puts them where the graphics card can copy them from
bool ButtonPictures::keep(const Drawings& drawings) {
    const VkDevice dev = vk_->device();
    auto bci = vk_init<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    bci.size = std::max<VkDeviceSize>(drawings.pixels.size(), 4);
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (vkCreateBuffer(dev, &bci, nullptr, &buffer_) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(dev, buffer_, &req);
    auto mai = vk_init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = vk_->find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    void* mapped = nullptr;
    if (mai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(dev, &mai, nullptr, &memory_) != VK_SUCCESS || vkBindBufferMemory(dev, buffer_, memory_, 0) != VK_SUCCESS ||
        vkMapMemory(dev, memory_, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) return false;
    std::memcpy(mapped, drawings.pixels.data(), drawings.pixels.size());
    vkUnmapMemory(dev, memory_);

    for (const ButtonSet set : sets_) {
        const u32 number = static_cast<u32>(set);
        LargerPictures::Overlay& o = overlays_[number];
        o = {buffer_, drawings.places[number], {}, times_};
        if (set != ButtonSet::Switch) continue;
        // The buttons of the game are right, but it does not have them in the new places
        for (const auto& [from, to] : {std::pair{ButtonSign::B, ButtonSign::FightB}, {ButtonSign::A, ButtonSign::FightA}, {ButtonSign::X, ButtonSign::FightX}}) {
            const rt::SignPlace &a = picture_.places[static_cast<u32>(from)], &b = picture_.places[static_cast<u32>(to)];
            o.copies.push_back({kFirstLevel, corner(a, times_), kFirstLevel, corner(b, times_), size(a, times_)});
        }
    }
    return true;
}

void ButtonPictures::forget(u64 texture) {
    if (!vk_ || texture != picture_.texture) return;
    rt::set_new_signs_drawn(false);
    places_.fill(LargerPictures::kNone);
    drawn_ = ready_ = false;
    picture_ = {};
}

void ButtonPictures::prepare(const rt::ButtonPicture& picture, const LargerPictures::Source& source, u64 submission) {
    if (!vk_) return;
    if (is_new(picture)) {
        larger_->forget(picture_.texture);
        drop_drawings();
        picture_ = picture;
        drawing_ = std::async(std::launch::async, draw, picture.places, sets_, times_);
    }
    if (drawing_.valid() && drawing_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        drawn_ = keep(drawing_.get());
        if (!drawn_) std::fprintf(stderr, "[b2_gfx] ERROR: no memory for the pictures of the buttons\n");
    }
    if (!drawn_) return;
    ready_ = true;
    for (const ButtonSet set : sets_) {
        const u32 number = static_cast<u32>(set);
        places_[number] = larger_->find(picture.texture, number + 1, source, overlays_[number], submission);
        ready_ = ready_ && places_[number] != LargerPictures::kNone;
    }
    if (ready_) rt::set_new_signs_drawn(true);
}

}  // namespace b2::gfx
