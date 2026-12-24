#pragma once

#include "gfx/picture_motion.hpp"
#include "gfx/vk_context.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace b2::gfx {

// A finished picture to show, already in the layout for copies
struct ShownPicture {
    VkImage image = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D size{};
    // Images for the picture made half as large again and again, ready to be written. A copy to the window reads only 4 pixels
    // for each one it writes, so in a window less than half as large it would leave most of them out.
    std::vector<VkImage> halves;
};

// The part of the window that the picture takes, in the middle and with its shape
VkRect2D place_in_window(VkExtent2D picture, VkExtent2D window);
// How many times the picture has to be halved for it
u32 halvings(VkExtent2D picture, VkExtent2D window);
// Leaves the window image ready to be presented
void copy_to_window(VkCommandBuffer cmd, const ShownPicture& picture, VkImage window_image, VkExtent2D window);

// A picture of the game, with what it takes to draw it more than once
struct GamePicture {
    // An image that the draws leave in another layout than the one they need it in
    struct Image {
        VkImage image;
        VkImageAspectFlags aspect;
        u32 levels, layers;
        VkImageLayout first, last;
    };
    VkCommandBuffer draws = VK_NULL_HANDLE;
    VkFence drawn_once = VK_NULL_HANDLE;
    VkFence done = VK_NULL_HANDLE;  // Signaled when they will not be used again
    std::shared_ptr<const PictureValues> values;  // Null if it can only be drawn as it is
    std::vector<Image> images;
    ShownPicture shown;
    VkImageLayout shown_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    u32 steps = 1;  // Sixtieths of a second until the next one
};

// Shows more pictures per second than the game makes. It gets each picture before it is drawn and draws it as many times as fit
// until the next one, with everything that moves on its way from the picture before. The screen is therefore up to a step of the
// game behind.
class PicturePresenter {
public:
    static constexpr double kNoLimit = 0.0;

    // `rate` in pictures per second. With `by_count` time does not matter: each picture is drawn the same number of times, as fast
    // as possible. `values` is the buffer the shaders read their values from.
    PicturePresenter(VkContext& vk, VkBuffer values, double rate, bool by_count);
    ~PicturePresenter();
    PicturePresenter(const PicturePresenter&) = delete;
    PicturePresenter& operator=(const PicturePresenter&) = delete;

    bool ready() const { return ready_; }
    // Only for the thread of the game. add() waits until the picture before is on the screen.
    void add(GamePicture picture);
    void finish();  // Draws what is left as the game made it, and nothing more until the next add()
    std::shared_ptr<PictureValues> spare_values();  // Empty ones to fill
    // A fence of a picture cannot be used before the graphics card has it
    bool holds(VkFence fence);
    void wait_until_given(VkFence fence);

    u64 shown() const { return shown_.load(std::memory_order_relaxed); }
    u64 finished_early() const { return finished_early_.load(std::memory_order_relaxed); }

private:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    using Seconds = std::chrono::duration<double>;

    struct Step {
        GamePicture picture;
        Time added{}, begin{};
        double length = 0;  // Seconds
        bool prepared = false, moves = false;
        u32 times_drawn = 0;
        double moment = -1;  // The last one drawn
    };
    // What one of the pictures that the graphics card still works on uses
    struct Shot {
        VkCommandBuffer before = VK_NULL_HANDLE, after = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        u8* mapped = nullptr;
    };

    bool create();
    void run();
    void prepare(Step& step);
    void begin(Step step);
    void end_current();
    void give(VkFence fence);
    bool get_window_image(Time end);
    void draw(double moment);  // Below 0 it is the one of the time at which the graphics card is free
    double moment_at(Time t) const;
    Time screen_time(Time now);

    VkContext& vk_;
    VkBuffer values_;
    double rate_;
    bool by_count_, ready_ = false;

    std::mutex mtx_;
    std::condition_variable changed_, free_;
    std::optional<Step> next_;  // Guarded by mtx_, like the four below
    bool busy_ = false, hurry_ = false, stop_ = false;
    std::vector<VkFence> fences_;  // Those that the graphics card does not have yet
    std::vector<std::shared_ptr<PictureValues>> values_pool_;

    // Only for the thread that draws
    std::optional<Step> current_;
    std::shared_ptr<const PictureValues> before_;
    PictureMotion motion_[2];  // Of the current step and of the next one
    u32 motion_now_ = 0;
    Time tick_{}, last_added_{}, last_screen_{};
    double pace_ = 1.0, last_between_ = 1.0;  // How long the steps of the game are taking, 1 being right
    std::vector<VkBufferCopy> copies_;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    std::array<Shot, 2> shots_{};
    u32 shot_ = 0;
    std::optional<u32> window_image_;  // The next one to draw on, free once acquired_ is signaled
    VkFence acquired_ = VK_NULL_HANDLE;
    u32 swapchain_serial_ = 0;
    std::vector<VkSemaphore> drawn_sems_;  // One for each image of the window

    std::atomic<u64> shown_{0}, finished_early_{0};
    std::thread thread_;
};

}  // namespace b2::gfx
