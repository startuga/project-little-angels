#include "gfx/picture_presenter.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <utility>

namespace b2::gfx {

namespace {

constexpr double kStep = 1.0 / 60.0;
constexpr VkDeviceSize kValueBytes = 4ull << 20;  // The largest place seen needs 300 KB

void record(VkCommandBuffer cmd) {
    vkResetCommandBuffer(cmd, 0);
    auto bi = vk_init<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
}

void barrier(VkCommandBuffer cmd, VkPipelineStageFlags2 from, VkAccessFlags2 written, VkPipelineStageFlags2 to, VkAccessFlags2 used) {
    auto mb = vk_init<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
    mb.srcStageMask = from;
    mb.srcAccessMask = written;
    mb.dstStageMask = to;
    mb.dstAccessMask = used;
    auto dep = vk_init<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cmd, &dep);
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
    const auto copy = [&](VkImage from, VkExtent2D from_size, VkImage to, VkRect2D to_place) {
        VkImageBlit bl{};
        bl.srcSubresource = bl.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        bl.srcOffsets[1] = {static_cast<i32>(from_size.width), static_cast<i32>(from_size.height), 1};
        bl.dstOffsets[0] = {to_place.offset.x, to_place.offset.y, 0};
        bl.dstOffsets[1] = {to_place.offset.x + static_cast<i32>(to_place.extent.width), to_place.offset.y + static_cast<i32>(to_place.extent.height), 1};
        vkCmdBlitImage(cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_LINEAR);
    };

    VkImage source = picture.image;
    VkExtent2D size = picture.size;
    const u32 steps = std::min(halvings(picture.size, window), static_cast<u32>(picture.halves.size()));
    for (u32 i = 0; i < steps; ++i) {
        const VkImage half = picture.halves[i];
        const VkExtent2D half_size{size.width / 2, size.height / 2};
        transition_raw(cmd, half, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        copy(source, size, half, {{0, 0}, half_size});
        transition_raw(cmd, half, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        source = half;
        size = half_size;
    }

    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (place.extent.width < window.width || place.extent.height < window.height) {  // Black bars, even if only 1 pixel wide
        transition_raw(cmd, window_image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, layout, VK_IMAGE_LAYOUT_GENERAL);
        layout = VK_IMAGE_LAYOUT_GENERAL;
        const VkClearColorValue black{};
        const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, window_image, layout, &black, 1, &whole);
    }
    transition_raw(cmd, window_image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    copy(source, size, window_image, place);
    transition_raw(cmd, window_image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
}

PicturePresenter::PicturePresenter(VkContext& vk, VkBuffer values, double rate, bool by_count)
    : vk_(vk), values_(values), rate_(rate), by_count_(by_count) {
    ready_ = create();
    if (ready_) thread_ = std::thread([this] { run(); });
}

PicturePresenter::~PicturePresenter() {
    if (thread_.joinable()) {
        {
            std::lock_guard lk(mtx_);
            stop_ = true;
        }
        changed_.notify_all();
        thread_.join();
    }
    const VkDevice dev = vk_.device();
    if (dev == VK_NULL_HANDLE) return;
    vk_.wait_idle();
    for (Shot& s : shots_) {
        if (s.fence) vkDestroyFence(dev, s.fence, nullptr);
        if (s.buffer) vkDestroyBuffer(dev, s.buffer, nullptr);
        if (s.memory) vkFreeMemory(dev, s.memory, nullptr);
    }
    for (const VkSemaphore s : drawn_sems_) vkDestroySemaphore(dev, s, nullptr);
    if (acquired_) vkDestroyFence(dev, acquired_, nullptr);
    if (pool_) vkDestroyCommandPool(dev, pool_, nullptr);
}

bool PicturePresenter::create() {
    const VkDevice dev = vk_.device();
    auto cpci = vk_init<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = vk_.graphics_queue_family();
    if (vkCreateCommandPool(dev, &cpci, nullptr, &pool_) != VK_SUCCESS) return false;
    for (Shot& s : shots_) {
        auto cbai = vk_init<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        cbai.commandPool = pool_;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;
        auto fci = vk_init<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        auto bci = vk_init<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        bci.size = kValueBytes;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (vkAllocateCommandBuffers(dev, &cbai, &s.before) != VK_SUCCESS || vkAllocateCommandBuffers(dev, &cbai, &s.after) != VK_SUCCESS ||
            vkCreateFence(dev, &fci, nullptr, &s.fence) != VK_SUCCESS ||
            vkCreateBuffer(dev, &bci, nullptr, &s.buffer) != VK_SUCCESS) return false;
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(dev, s.buffer, &req);
        auto mai = vk_init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = vk_.find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(dev, &mai, nullptr, &s.memory) != VK_SUCCESS || vkBindBufferMemory(dev, s.buffer, s.memory, 0) != VK_SUCCESS ||
            vkMapMemory(dev, s.memory, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&s.mapped)) != VK_SUCCESS) return false;
    }
    return true;
}

std::shared_ptr<PictureValues> PicturePresenter::spare_values() {
    for (auto& v : values_pool_) {
        if (v.use_count() != 1) continue;
        std::atomic_thread_fence(std::memory_order_acquire);  // After what the other thread did with them
        v->clear();
        return v;
    }
    return values_pool_.emplace_back(std::make_shared<PictureValues>());
}

void PicturePresenter::add(GamePicture picture) {
    {
        std::unique_lock lk(mtx_);
        free_.wait(lk, [&] { return !next_; });
        for (const VkFence f : {picture.drawn_once, picture.done}) {
            if (f != VK_NULL_HANDLE) fences_.push_back(f);
        }
        next_.emplace();
        next_->picture = std::move(picture);
        busy_ = true;
    }
    changed_.notify_all();
}

void PicturePresenter::finish() {
    std::unique_lock lk(mtx_);
    if (!busy_) return;
    hurry_ = true;
    finished_early_.fetch_add(1, std::memory_order_relaxed);
    changed_.notify_all();
    free_.wait(lk, [&] { return !hurry_; });
}

bool PicturePresenter::holds(VkFence fence) {
    std::lock_guard lk(mtx_);
    return std::ranges::find(fences_, fence) != fences_.end();
}

void PicturePresenter::wait_until_given(VkFence fence) {
    std::unique_lock lk(mtx_);
    free_.wait(lk, [&] { return std::ranges::find(fences_, fence) == fences_.end(); });
}

void PicturePresenter::give(VkFence fence) {
    if (fence == VK_NULL_HANDLE) return;
    vk_.submit(0, nullptr, fence);
    {
        std::lock_guard lk(mtx_);
        std::erase(fences_, fence);
    }
    free_.notify_all();
}

void PicturePresenter::run() {
    // A rate that is a multiple of 60 starts again with each picture of the game, so that the last one it shows is that one
    const bool in_step = rate_ != kNoLimit && std::fmod(rate_, 60.0) == 0.0;
    const Clock::duration period = std::chrono::duration_cast<Clock::duration>(Seconds(rate_ != kNoLimit ? 1.0 / rate_ : 0.0));
    const u32 count = rate_ != kNoLimit ? std::max(1u, static_cast<u32>(std::lround(rate_ * kStep))) : 4u;

    std::unique_lock lk(mtx_);
    const auto wait_until = [&](Time t) {
        constexpr auto kLate = std::chrono::microseconds(1500);  // Windows can take that much longer than asked for
        if (t - Clock::now() > kLate + std::chrono::microseconds(500)) {
            changed_.wait_until(lk, t - kLate);
            return;
        }
        lk.unlock();
        std::this_thread::yield();
        lk.lock();
    };
    const auto take_next = [&] {
        Step step = std::move(*next_);
        next_.reset();
        free_.notify_all();
        lk.unlock();
        end_current();
        begin(std::move(step));
        lk.lock();
    };

    for (;;) {
        if (hurry_ || stop_) {
            while (current_ || next_) {
                if (!current_) take_next();
                lk.unlock();
                if (current_->moment != 1.0) draw(1.0);
                end_current();
                lk.lock();
            }
            busy_ = hurry_ = false;
            free_.notify_all();
            if (stop_) return;
        }
        if (next_ && !next_->prepared) {
            lk.unlock();
            prepare(*next_);  // The other thread does not touch it once it is here
            lk.lock();
            continue;
        }
        const bool drawn = current_ && current_->times_drawn > 0;
        const bool finished = drawn && (!current_->moves || current_->moment == 1.0);
        if (next_ && (!current_ || (by_count_ ? finished : drawn && Clock::now() >= next_->begin))) {
            take_next();
            if (in_step) tick_ = current_->begin;
            else tick_ = std::max(tick_, Clock::now() - period);
            continue;
        }
        if (!current_ || finished) {
            if (next_) wait_until(next_->begin);
            else changed_.wait(lk);
            continue;
        }
        if (by_count_) {
            lk.unlock();
            draw(current_->moves ? static_cast<double>(current_->times_drawn + 1) / count : 1.0);
            lk.lock();
            continue;
        }
        // One picture at a time. More would keep the graphics card a little busier, but each would be shown later, and the game
        // would have to wait for all of them when it needs something from the card.
        if (const VkFence last = shots_[1 - shot_].fence; vkGetFenceStatus(vk_.device(), last) == VK_NOT_READY) {
            lk.unlock();
            vkWaitForFences(vk_.device(), 1, &last, VK_TRUE, UINT64_MAX);
            lk.lock();
            continue;
        }
        const bool by_screen = vk_.shows_every_picture() && (rate_ == kNoLimit || rate_ > 0.99 * vk_.refresh_rate());
        const bool by_clock = rate_ != kNoLimit && !by_screen;
        if (by_clock) {
            const Time t = drawn && next_ ? std::min(tick_, next_->begin) : tick_;
            if (Clock::now() < t) {
                wait_until(t);
                continue;
            }
        }
        lk.unlock();
        if (!current_->moves) {
            draw(1.0);
        } else if (by_clock) {
            draw(moment_at(tick_ + (in_step ? period : Clock::duration{})));
        } else {
            draw(-1.0);
        }
        tick_ = std::max(tick_ + period, Clock::now());
        lk.lock();
    }
}

// Looks for what moves in the next picture while the one before is on the screen
void PicturePresenter::prepare(Step& step) {
    const GamePicture& p = step.picture;
    const auto& before = current_ ? current_->picture.values : before_;
    PictureMotion& motion = motion_[1 - motion_now_];
    step.moves = p.draws != VK_NULL_HANDLE && p.steps == 1 && p.values && before && motion.match(*before, *p.values) && motion.bytes() <= kValueBytes;
    step.prepared = true;

    step.added = Clock::now();
    const double nominal = p.steps * kStep;
    step.length = nominal;
    step.begin = step.added;
    if (current_) {
        // The pictures of the game do not come at regular times. This follows the latest ones, and slowly comes closer when
        // they are all earlier: the less time between, the less delay.
        const Time end = current_->begin + std::chrono::duration_cast<Clock::duration>(Seconds(current_->length));
        const double early = Seconds(end - step.added).count();
        const auto sooner = std::chrono::duration_cast<Clock::duration>(Seconds(std::clamp(early * 0.05, 0.00005, 0.0005)));
        step.begin = std::max(step.added, end - sooner);
    }
    // When the computer cannot make 60 steps per second each one is longer, and has to take as long here. A single late one
    // does not count.
    const double between = Seconds(step.added - last_added_).count() / nominal;
    pace_ += (std::min({between, last_between_, 2.0}) - pace_) * 0.25;
    if (pace_ > 1.1) step.length = pace_ * nominal;
    last_added_ = step.added;
    last_between_ = between;
}

void PicturePresenter::begin(Step step) {
    motion_now_ = 1 - motion_now_;
    current_ = std::move(step);
}

void PicturePresenter::end_current() {
    if (!current_) return;
    give(current_->picture.done);
    before_ = std::move(current_->picture.values);
    current_.reset();
}

double PicturePresenter::moment_at(Time t) const {
    const double m = Seconds(t - current_->begin).count() / current_->length;
    return m > 0.98 ? 1.0 : std::max(m, 0.0);
}

// The screen takes the pictures at regular times, but this thread does not wake up at them
PicturePresenter::Time PicturePresenter::screen_time(Time now) {
    const double refresh = vk_.refresh_rate();
    if (!vk_.shows_every_picture() || refresh <= 0) return now;
    const Time expected = last_screen_ + std::chrono::duration_cast<Clock::duration>(Seconds(1.0 / refresh));
    const double late = Seconds(now - expected).count();
    last_screen_ = std::abs(late) * refresh > 0.75 ? now : expected + std::chrono::duration_cast<Clock::duration>(Seconds(late * 0.1));
    return last_screen_;
}

// Waits until `end` for an image of the window. With vsync there can be none for long, above all when the window cannot be seen.
// Neither the game nor the graphics card wait for it: work for the card that waits for the window would hold up all that follows.
bool PicturePresenter::get_window_image(Time end) {
    const VkDevice dev = vk_.device();
    if (swapchain_serial_ != vk_.swapchain_serial()) {
        swapchain_serial_ = vk_.swapchain_serial();
        window_image_.reset();
        if (acquired_) vkDestroyFence(dev, acquired_, nullptr);
        const auto fci = vk_init<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
        vkCreateFence(dev, &fci, nullptr, &acquired_);
    }
    constexpr u64 kNanoseconds = 1'000'000;
    do {
        if (!window_image_) {
            u32 index = 0;
            const VkResult r = vkAcquireNextImageKHR(dev, vk_.swapchain(), kNanoseconds, VK_NULL_HANDLE, acquired_, &index);
            if (r == VK_ERROR_OUT_OF_DATE_KHR) vk_.mark_swapchain_stale();  // The thread of the window makes another
            if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) window_image_ = index;
            else if (r != VK_TIMEOUT && r != VK_NOT_READY) return false;
        }
        if (window_image_ && vkWaitForFences(dev, 1, &acquired_, VK_TRUE, kNanoseconds) == VK_SUCCESS) {
            vkResetFences(dev, 1, &acquired_);
            return true;
        }
    } while (Clock::now() < end);
    return false;
}

void PicturePresenter::draw(double moment) {
    const VkDevice dev = vk_.device();
    const GamePicture& p = current_->picture;
    Shot& shot = shots_[shot_];
    vkWaitForFences(dev, 1, &shot.fence, VK_TRUE, UINT64_MAX);

    std::unique_lock window(vk_.swapchain_mutex());
    const bool visible = p.shown.image != VK_NULL_HANDLE && vk_.can_show();
    const bool show = visible && get_window_image(current_->begin + std::chrono::duration_cast<Clock::duration>(Seconds(current_->length)));
    if (!show) window.unlock();
    if (!show && !vk_.is_headless() && current_->times_drawn > 0) {
        if (!visible) current_->moment = 1.0;  // Minimized
        return;
    }
    if (moment < 0) moment = moment_at(screen_time(Clock::now()));
    else if (current_->prepared && !by_count_) moment = std::max(moment, moment_at(Clock::now()));  // The graphics card was not free in time
    moment = std::max(moment, current_->moment);

    record(shot.before);
    barrier(shot.before, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    if (current_->times_drawn > 0) {
        for (const GamePicture::Image& i : p.images) transition_raw(shot.before, i.image, i.aspect, i.levels, i.layers, i.last, i.first);
    }
    if (current_->moves && (moment != 1.0 || current_->times_drawn > 0)) {
        const PictureMotion& motion = motion_[motion_now_];
        motion.write(static_cast<float>(moment), shot.mapped);
        copies_.clear();
        for (const PictureMotion::Block& b : motion.blocks()) copies_.push_back({b.offset, b.place, b.size});
        vkCmdCopyBuffer(shot.before, shot.buffer, values_, static_cast<u32>(copies_.size()), copies_.data());
        barrier(shot.before, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_UNIFORM_READ_BIT);
    }
    vkEndCommandBuffer(shot.before);

    const u32 index = show ? *std::exchange(window_image_, std::nullopt) : 0;
    if (show) {
        record(shot.after);
        while (drawn_sems_.size() < vk_.swapchain_images().size()) {
            const auto sci = vk_init<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
            vkCreateSemaphore(dev, &sci, nullptr, &drawn_sems_.emplace_back());
        }
        transition_raw(shot.after, p.shown.image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, p.shown_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        copy_to_window(shot.after, p.shown, vk_.swapchain_images()[index], vk_.swapchain_extent());
        transition_raw(shot.after, p.shown.image, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p.shown_layout);
        vkEndCommandBuffer(shot.after);
    }

    std::array<VkCommandBuffer, 3> buffers{shot.before};
    auto si = vk_init<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    si.commandBufferCount = 1;
    si.pCommandBuffers = buffers.data();
    if (p.draws != VK_NULL_HANDLE) buffers[si.commandBufferCount++] = p.draws;
    if (show) {
        buffers[si.commandBufferCount++] = shot.after;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &drawn_sems_[index];
    }
    vkResetFences(dev, 1, &shot.fence);
    if (const VkResult r = vk_.submit(1, &si, shot.fence); r != VK_SUCCESS) {
        std::fprintf(stderr, "[b2_gfx] ERROR: vkQueueSubmit (picture) failed: %d\n", static_cast<int>(r));
    }
    if (current_->times_drawn == 0) give(p.drawn_once);
    if (show) {
        const VkSwapchainKHR swapchain = vk_.swapchain();
        auto pi = vk_init<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &drawn_sems_[index];
        pi.swapchainCount = 1;
        pi.pSwapchains = &swapchain;
        pi.pImageIndices = &index;
        const VkResult r = vk_.present(pi);
        if (r == VK_SUBOPTIMAL_KHR || r == VK_ERROR_OUT_OF_DATE_KHR) vk_.mark_swapchain_stale();
    }
    current_->moment = moment;
    ++current_->times_drawn;
    shot_ = (shot_ + 1) % static_cast<u32>(shots_.size());
    if (show || vk_.is_headless()) shown_.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace b2::gfx
