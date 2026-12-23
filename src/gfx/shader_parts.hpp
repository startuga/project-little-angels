#pragma once

#include "common/types.hpp"
#include "gfx/vk_context.hpp"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace b2::gfx {

// State set on the command buffer. Every pipeline uses this list, and so do the parts a pipeline is linked from.
inline constexpr VkDynamicState kPipelineDynamicStates[] = {
    VK_DYNAMIC_STATE_VIEWPORT,
    VK_DYNAMIC_STATE_SCISSOR,
    VK_DYNAMIC_STATE_LINE_WIDTH,
    VK_DYNAMIC_STATE_BLEND_CONSTANTS,
    VK_DYNAMIC_STATE_DEPTH_BOUNDS,
    VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
    VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
    VK_DYNAMIC_STATE_STENCIL_REFERENCE,
    VK_DYNAMIC_STATE_CULL_MODE,
    VK_DYNAMIC_STATE_FRONT_FACE,
    VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
    VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
    VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
    VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
    VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE,
    VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,
    VK_DYNAMIC_STATE_STENCIL_OP,
    VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE,
    VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
    VK_DYNAMIC_STATE_DEPTH_BIAS,
};

VkPipelineRasterizationStateCreateInfo rasterization_state(u32 nvn_poly_mode, bool depth_clamp);
u64 hash_spirv(const std::vector<u32>& spirv);

// Compiled shaders, one per pipeline part (VK_EXT_graphics_pipeline_library). With a cold driver cache a shader takes
// 10-50 ms to compile, while linking compiled parts into a pipeline takes about 0.01 ms. The game loads all its shaders
// at boot, so background threads compile them before the first draw that needs them.
class ShaderParts {
public:
    struct Key {
        u64 spirv_hash = 0;
        VkShaderStageFlagBits stage = VK_SHADER_STAGE_VERTEX_BIT;
        u32 poly_mode = 2;    // Vertex only (NVN value, 2 = fill)
        u32 depth_clamp = 0;  // Vertex only
        bool operator==(const Key&) const = default;
    };

    ShaderParts() = default;
    ~ShaderParts() { stop(); }
    ShaderParts(const ShaderParts&) = delete;
    ShaderParts& operator=(const ShaderParts&) = delete;

    void start(VkDevice device, VkPipelineLayout layout, u32 num_threads);
    // Waits for the shaders being compiled, drops the queued ones and destroys all parts.
    void stop();

    // Compiles a shader in the background. Likely ones go before the rest.
    void enqueue(const Key& key, std::vector<u32> spirv, bool likely);
    // Returns the part for a draw: waits if it is being compiled, and compiles it here if no thread has started it.
    // VK_NULL_HANDLE if the driver rejected it.
    VkPipeline get(const Key& key, VkShaderModule module);

private:
    enum class State : u8 { Queued, Compiling, Done };
    struct Part {
        State state = State::Queued;
        VkPipeline pipeline = VK_NULL_HANDLE;
    };
    struct KeyHash {
        std::size_t operator()(const Key& k) const {
            return static_cast<std::size_t>(k.spirv_hash ^ (static_cast<u64>(k.stage) << 8) ^ (k.poly_mode << 1) ^ k.depth_clamp);
        }
    };
    struct Job {
        Key key;
        std::vector<u32> spirv;
    };

    VkPipeline compile(const Key& key, VkShaderModule module, const std::vector<u32>& spirv) const;
    void worker();

    VkDevice device_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    std::mutex mtx_;
    std::condition_variable work_cv_;
    std::condition_variable done_cv_;
    std::unordered_map<Key, Part, KeyHash> parts_;
    std::deque<Job> likely_jobs_;
    std::deque<Job> other_jobs_;
    std::vector<std::thread> threads_;
    bool stopping_ = false;
    u32 num_background_ = 0;  // Compiled by the background threads
    u32 num_waited_ = 0;      // A draw waited for a background thread
    u32 num_on_draw_ = 0;     // Compiled by the draw itself
};

}  // namespace b2::gfx
