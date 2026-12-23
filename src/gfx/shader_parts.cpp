#include "gfx/shader_parts.hpp"

#include <cstdio>
#include <iterator>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace b2::gfx {

VkPipelineRasterizationStateCreateInfo rasterization_state(u32 nvn_poly_mode, bool depth_clamp) {
    auto ras = vk_init<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    ras.polygonMode = (nvn_poly_mode == 0) ? VK_POLYGON_MODE_POINT
                    : (nvn_poly_mode == 1) ? VK_POLYGON_MODE_LINE
                                           : VK_POLYGON_MODE_FILL;
    ras.lineWidth = 1.0f;
    ras.depthClampEnable = depth_clamp ? VK_TRUE : VK_FALSE;
    return ras;
}

u64 hash_spirv(const std::vector<u32>& spirv) {
    u64 h = 14695981039346656037ULL;
    for (u32 w : spirv) {
        h ^= w;
        h *= 1099511628211ULL;
    }
    return h;
}

void ShaderParts::start(VkDevice device, VkPipelineLayout layout, u32 num_threads) {
    stop();
    device_ = device;
    layout_ = layout;
    for (u32 i = 0; i < num_threads; ++i) threads_.emplace_back([this] { worker(); });
}

void ShaderParts::stop() {
    if (device_ == VK_NULL_HANDLE) return;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        stopping_ = true;
    }
    work_cv_.notify_all();
    for (auto& t : threads_) t.join();
    threads_.clear();
    std::fprintf(stderr, "[b2_gfx] Shaders compiled ahead: %u (draws waited for %u and compiled %u more, %zu left)\n",
                 num_background_, num_waited_, num_on_draw_, likely_jobs_.size() + other_jobs_.size());
    for (auto& [_, p] : parts_) vkDestroyPipeline(device_, p.pipeline, nullptr);
    parts_.clear();
    likely_jobs_.clear();
    other_jobs_.clear();
    num_background_ = num_waited_ = num_on_draw_ = 0;
    stopping_ = false;
    device_ = VK_NULL_HANDLE;
}

void ShaderParts::enqueue(const Key& key, std::vector<u32> spirv, bool likely) {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!parts_.try_emplace(key).second) return;
        (likely ? likely_jobs_ : other_jobs_).push_back({key, std::move(spirv)});
    }
    work_cv_.notify_one();
}

VkPipeline ShaderParts::get(const Key& key, VkShaderModule module) {
    std::unique_lock<std::mutex> lk(mtx_);
    Part& part = parts_[key];  // References stay valid while other keys are added
    if (part.state == State::Queued) {
        part.state = State::Compiling;
        lk.unlock();
        const VkPipeline pipeline = compile(key, module, {});
        lk.lock();
        part.pipeline = pipeline;
        part.state = State::Done;
        ++num_on_draw_;
        done_cv_.notify_all();
    } else if (part.state == State::Compiling) {
        ++num_waited_;
        done_cv_.wait(lk, [&] { return part.state == State::Done; });
    }
    return part.pipeline;
}

void ShaderParts::worker() {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
    std::unique_lock<std::mutex> lk(mtx_);
    for (;;) {
        work_cv_.wait(lk, [&] { return stopping_ || !likely_jobs_.empty() || !other_jobs_.empty(); });
        if (stopping_) return;
        auto& jobs = likely_jobs_.empty() ? other_jobs_ : likely_jobs_;
        const Job job = std::move(jobs.front());
        jobs.pop_front();
        Part& part = parts_[job.key];
        if (part.state != State::Queued) continue;  // A draw needed it first
        part.state = State::Compiling;
        lk.unlock();
        const VkPipeline pipeline = compile(job.key, VK_NULL_HANDLE, job.spirv);
        lk.lock();
        part.pipeline = pipeline;
        part.state = State::Done;
        ++num_background_;
        done_cv_.notify_all();
    }
}

VkPipeline ShaderParts::compile(const Key& key, VkShaderModule module, const std::vector<u32>& spirv) const {
    // Without a module, the code goes in the stage's pNext (allowed by VK_EXT_graphics_pipeline_library).
    auto code = vk_init<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    code.codeSize = spirv.size() * sizeof(u32);
    code.pCode = spirv.data();
    auto stage = vk_init<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    if (module == VK_NULL_HANDLE) stage.pNext = &code;
    stage.stage = key.stage;
    stage.module = module;
    stage.pName = "main";

    auto vps = vk_init<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    vps.viewportCount = 1;
    vps.scissorCount = 1;
    const auto ras = rasterization_state(key.poly_mode, key.depth_clamp != 0);
    auto mss = vk_init<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    mss.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    const auto dss = vk_init<VkPipelineDepthStencilStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
    auto dyn = vk_init<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    dyn.dynamicStateCount = static_cast<u32>(std::size(kPipelineDynamicStates));
    dyn.pDynamicStates = kPipelineDynamicStates;

    const auto rendering = vk_init<VkPipelineRenderingCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
    auto lib = vk_init<VkGraphicsPipelineLibraryCreateInfoEXT>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT);
    lib.pNext = &rendering;
    auto gpci = vk_init<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    gpci.pNext = &lib;
    gpci.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
    gpci.stageCount = 1;
    gpci.pStages = &stage;
    gpci.pDynamicState = &dyn;
    gpci.layout = layout_;
    if (key.stage == VK_SHADER_STAGE_VERTEX_BIT) {
        lib.flags = VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT;
        gpci.pViewportState = &vps;
        gpci.pRasterizationState = &ras;
    } else {
        lib.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;
        gpci.pMultisampleState = &mss;
        gpci.pDepthStencilState = &dss;
    }
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gpci, nullptr, &pipeline) != VK_SUCCESS) return VK_NULL_HANDLE;
    return pipeline;
}

}  // namespace b2::gfx
