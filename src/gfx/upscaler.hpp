#pragma once

#include "common/types.hpp"
#include "platform/settings.hpp"

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <volk.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace b2::gfx {

class VkContext;

// DLSS, FSR or XeSS. Each one makes a picture larger, and smooths its borders, out of the last ones: each picture is drawn with
// everything moved by a part of a pixel, always another one, so that together they have more points than one. For that they need to
// know where each point was in the picture before. The files of these libraries belong to NVIDIA, AMD and Intel, and do not come with
// the game: the launcher gets them when the player chooses one.
class Upscaler {
public:
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkExtent2D size{};
    };
    struct Setup {
        VkExtent2D scene{}, result{};
        platform::UpscalerQuality quality = platform::UpscalerQuality::Quality;
        platform::DlssModel model = platform::DlssModel::Automatic;  // Only for DLSS
        bool more_light = false;  // `color` and `result` can have more than white, and are linear. Otherwise they are as for a screen.
    };
    // One picture. `result` is in VK_IMAGE_LAYOUT_GENERAL and the others in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, and they stay so.
    struct Picture {
        Image color, result;
        Image depth;   // VK_FORMAT_R32_SFLOAT: 0 near, 1 far
        Image motion;  // VK_FORMAT_R16G16_SFLOAT: from where a point is to where it was in the picture before, in pixels of the scene
        float jitter_x = 0, jitter_y = 0;     // How far everything was moved in this one, in pixels of the scene, to the right and down
        float near_plane = 0, far_plane = 0;  // In meters
        float field_of_view = 0;              // From top to bottom, in radians
        float milliseconds = 0;               // Since the picture before
        bool first = false;                   // The pictures before are of something else
    };

    // Loads the files of a library from a folder. `why` says what is wrong when there is no result.
    static std::unique_ptr<Upscaler> load(platform::Upscaler which, const std::filesystem::path& folder, std::string& why);
    virtual ~Upscaler() = default;

    // What the library takes from the driver, for a card that has it. Called before the instance and before the device are made.
    // `features` is a chain of structures to add to those of the device.
    virtual std::vector<const char*> instance_extensions() { return {}; }
    virtual bool device_needs(VkInstance, VkPhysicalDevice, std::vector<const char*>& extensions, void*& features) = 0;

    // Before `stop` or another `start` the graphics card must be idle.
    virtual bool start(VkContext& vk, const Setup& setup, std::string& why) = 0;
    virtual void stop() = 0;
    // Leaves the command buffer with other pipelines, descriptor sets and push constants than it had
    virtual bool draw(VkCommandBuffer cmd, const Picture& picture) = 0;
    virtual std::string name() const = 0;  // With the version

    // How many times wider and higher the result is than the scene
    static float ratio(platform::UpscalerQuality quality);
    // The part of a pixel for each picture, from -0.5 to 0.5. They repeat after so many, more when the result is larger.
    struct Jitter { float x, y; };
    static Jitter jitter(u64 picture, float ratio);
};

}  // namespace b2::gfx
