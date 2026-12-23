#pragma once

#include "common/types.hpp"
#include "gfx/maxwell_shader.hpp"

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <volk.h>

#include <functional>
#include <string>
#include <vector>

namespace b2::gfx {

// What the pipeline layout of nvn_vulkan.cpp uses in one shader stage. A GTX 9xx or 10xx takes 15 uniform buffers, no more.
inline constexpr u32 kUniformBuffersPerStage = 15;         // c[2] to c[16]
inline constexpr u32 kUniformBufferRange = 65536;          // The size of a constant buffer on the console
inline constexpr u32 kBindlessTextureBindings = 4;         // 2D, cube, 2D array and 3D

// A graphics card as its driver describes it.
struct GpuCaps {
    VkPhysicalDevice device = VK_NULL_HANDLE;
    u32 queue_family = 0;                          // The one that draws and shows the result
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceVulkan12Properties props12{};  // This one and the features stay zero below Vulkan 1.3
    VkPhysicalDeviceFeatures features{};
    VkPhysicalDeviceVulkan12Features features12{};
    VkPhysicalDeviceVulkan13Features features13{};
    bool shows_window = true;  // It can draw and also show the result in the game's window
};

// All the cards of the PC. `can_show` tells whether a queue family of a card can show its pictures in a window.
std::vector<GpuCaps> query_gpus(VkInstance instance, const std::function<bool(VkPhysicalDevice, u32 family)>& can_show);

// Why the game cannot run on this card, to show to the player. Empty when it can.
std::string gpu_problem(const GpuCaps& gpu);
// Which card to use when several can run the game: the highest.
int gpu_score(const GpuCaps& gpu);
// The message for a PC where no card can run the game.
std::string no_gpu_message(const std::vector<GpuCaps>& gpus);
// The message for when vkCreateInstance fails.
std::string no_vulkan_message(VkResult result);
// The message for calls that only fail when something is wrong with the driver.
std::string driver_error(const char* call, VkResult result);

// The same check that the game does when it starts, but without a window: for the installer.
// Returns the message for the player, empty when a card of this PC can run the game. Takes up to a second or so.
std::string check_this_pc();

// The features to turn on: the ones the game needs, plus the ones that nvn_vulkan.cpp does without when they are missing.
VkPhysicalDeviceFeatures enabled_features(const GpuCaps& gpu);
VkPhysicalDeviceVulkan12Features enabled_features12();
VkPhysicalDeviceVulkan13Features enabled_features13();

}  // namespace b2::gfx
