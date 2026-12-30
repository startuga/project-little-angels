#pragma once

#include "common/types.hpp"
#include "gfx/image_memory.hpp"
#include "gfx/vk_context.hpp"

#include <array>
#include <functional>
#include <span>
#include <unordered_map>
#include <vector>

namespace b2::gfx {

// The pictures of the interface were made for a 1280x720 screen. This makes them larger on the graphics card, with contours that are
// sharp again, a small part at a time while the game goes on. Until one is ready the game uses its own.
class LargerPictures {
public:
    struct Source {
        VkImageView view = VK_NULL_HANDLE;  // Read in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, with straight transparency
        u32 width = 0, height = 0;
    };
    // The work of the graphics card is counted in submissions
    struct Progress {
        u64 finished = 0;  // All up to this one are done
        u64 next = 0;      // The one that is about to be written down
    };

    // What goes over a picture once it is larger, all of it `times` larger than in the original
    struct Overlay {
        VkBuffer drawings = VK_NULL_HANDLE;  // In the format of the pictures, VK_FORMAT_R8G8B8A8_UNORM
        std::vector<VkBufferImageCopy> places;  // Where each one goes
        std::vector<VkImageCopy> copies;        // From one place of the picture to another one
        u32 times = 0;
    };

    // `times` is how much larger, from 2 on. `show` puts a picture in the list that the shaders read, at a place of its own.
    using Show = std::function<void(u32 place, VkImage image, VkImageView view)>;
    bool start(VkContext& vk, ImageMemory& memory, u32 times, VkDeviceSize most_memory, u32 places, Show show);
    void stop();  // The graphics card must be idle

    // The place of the larger version of a picture, or kNone while there is none. To ask for it is what gets it made. It is of the
    // view that asks first: another one of the same picture, with its colors in another order, gets none.
    static constexpr u32 kNone = ~0u;
    u32 find(u64 id, const Source& source, u64 submission) { return find_version(id, 0, source, nullptr, submission); }
    // A version of the picture with something over it, from 1 to kVersions - 1. `overlay` has to last as long as the picture. These
    // are few and never give their memory to another one.
    static constexpr u32 kVersions = 8;
    u32 find(u64 id, u32 version, const Source& source, const Overlay& overlay, u64 submission) { return find_version(id, version, source, &overlay, submission); }
    // The game wrote the pixels again, which the graphics card gets with this submission. Does nothing if they are the same.
    void changed(u64 id, std::span<const u8> pixels, u64 submission);
    // The picture is gone, with all its versions. The graphics card must be idle.
    void forget(u64 id);
    // Makes a part of what was asked for. Called before each submission, which can already use what this gives.
    void work(const Progress& progress);

    bool has_work() const;  // Something was asked for and is not there yet
    VkDeviceSize memory_used() const { return used_; }
    // How much larger a picture can be, or 0 if it is not worth it
    static u32 times_for(u32 width, u32 height, u32 wanted);

private:
    enum class State { Waiting, Making, Ready, NotWorthIt };
    struct Made {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE, first_level = VK_NULL_HANDLE;
        ImageMemory::Allocation memory;
        u32 levels = 1;
    };
    struct Picture {
        Source source;
        const Overlay* overlay = nullptr;
        u64 pixels = 0;          // A number for all of them
        u64 wait_for = 0;        // The submission that brings them, or a later one
        u32 changes = 0;
        u64 last_use = 0;
        State state = State::Waiting;
        u32 times = 0, next_part = 0, place = kNone;
        Made made;
    };
    // Room for the graphics card to work in one part, one more for each part that it can still be working on
    struct Batch {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkDescriptorSet picture_set = VK_NULL_HANDLE;
        VkQueryPool times = VK_NULL_HANDLE;
        u32 parts = 0;
    };
    struct WorkImage {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        ImageMemory::Allocation memory;
    };

    bool create(u32 times);
    static u64 version_id(u64 id, u32 version) { return id ^ (u64{version} << 56); }  // They are addresses of the game, which are smaller
    u32 find_version(u64 id, u32 version, const Source& source, const Overlay* overlay, u64 submission);
    bool make_image(VkFormat format, u32 width, u32 height, u32 levels, VkImageUsageFlags usage, VkImage& image, ImageMemory::Allocation& memory);
    bool begin_picture(Picture& picture, u64 submission);
    void make_part(VkCommandBuffer cmd, const Batch& batch, const Picture& picture, u32 part);
    static void lay_over(VkCommandBuffer cmd, const Picture& picture);
    void make_levels(VkCommandBuffer cmd, const Picture& picture);
    bool make_room(VkDeviceSize size, u64 submission);
    void drop(Picture& picture, u64 submission);
    void destroy(const Made& made, u32 place);
    static u32 parts_of(const Source& source);

    VkContext* vk_ = nullptr;
    ImageMemory* memory_ = nullptr;
    Show show_;
    u32 times_ = 0;
    std::vector<u32> free_places_;
    VkDeviceSize most_ = 0, used_ = 0;
    std::unordered_map<u64, Picture> pictures_;
    u64 making_ = 0;  // ID of the picture in State::Making
    struct Retired { Made made; u32 place; u64 submission; };
    std::vector<Retired> retired_;

    static constexpr u32 kSteps = 10;
    std::array<VkPipeline, kSteps> steps_{};
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSetLayout, 2> set_layouts_{};
    VkDescriptorPool sets_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    std::array<WorkImage, 2> colors_{}, lines_{};
    WorkImage hard_;
    std::array<std::array<VkDescriptorSet, 2>, 2> work_sets_{};  // By which of the two images of each kind is read
    std::array<Batch, 2> batches_{};
    u32 batch_ = 0;
    double part_ms_ = 0;  // How long a part takes, or 0 if that is not known
};

}  // namespace b2::gfx
