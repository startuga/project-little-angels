#pragma once

#include "gfx/larger_pictures.hpp"
#include "gfx/vk_context.hpp"
#include "platform/host_input.hpp"
#include "runtime/button_signs.hpp"

#include <array>
#include <future>
#include <vector>

namespace b2::gfx {

// The picture of the game with all its buttons, once for each kind of controller that can be shown. They are larger than the one of
// the game, and what is in it that is not a button stays.
class ButtonPictures {
public:
    // `larger` makes them, `times` larger. Both must have started, and `larger` has to stop first.
    void start(VkContext& vk, LargerPictures& larger, u32 times, std::vector<platform::ButtonSet> sets);
    void stop();  // The graphics card must be idle
    bool started() const { return vk_ != nullptr; }
    bool has_work() const { return drawing_.valid() || (drawn_ && !ready_); }  // It needs more submissions

    // The graphics card must be idle for the next `prepare`
    bool is_new(const rt::ButtonPicture& picture) const { return picture.texture != picture_.texture || picture.places != picture_.places; }
    // Once in each submission, before the work of `larger`. `source` is the picture of the game.
    void prepare(const rt::ButtonPicture& picture, const LargerPictures::Source& source, u64 submission);
    void forget(u64 texture);  // The game has no longer that one
    // Of the picture for these buttons, or kNone while it is not ready. `texture` is the one of the game.
    u32 place(u64 texture, platform::ButtonSet set) const { return texture == picture_.texture ? places_[static_cast<u32>(set)] : LargerPictures::kNone; }

private:
    struct Drawings {
        std::vector<u8> pixels;  // Of all the icons, one after another
        std::array<std::vector<VkBufferImageCopy>, platform::kButtonSets> places;
    };
    static Drawings draw(const rt::SignPlaces& places, const std::vector<platform::ButtonSet>& sets, u32 times);
    bool keep(const Drawings& drawings);
    void drop_drawings();

    VkContext* vk_ = nullptr;
    LargerPictures* larger_ = nullptr;
    u32 times_ = 0;
    std::vector<platform::ButtonSet> sets_;
    rt::ButtonPicture picture_;
    std::future<Drawings> drawing_;  // It takes longer than a picture of the game lasts
    bool drawn_ = false, ready_ = false;  // The icons, and all the pictures with them
    VkBuffer buffer_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
    std::array<LargerPictures::Overlay, platform::kButtonSets> overlays_;
    std::array<u32, platform::kButtonSets> places_{};
};

}  // namespace b2::gfx
