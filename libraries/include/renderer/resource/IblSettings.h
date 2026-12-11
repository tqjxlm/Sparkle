#pragma once

#include <cstdint>

namespace sparkle
{
// Algorithm settings shared by the CPU and GPU IBL producers. They belong to the
// derived resource itself, not to either producer or to a scene/render proxy.
struct IblSettings
{
    static constexpr uint32_t BrdfMapSize = 512;
    static constexpr uint32_t DiffuseMapSize = 64;
    static constexpr uint32_t SpecularMapSize = 1024;
    static constexpr uint8_t SpecularMipLevelCount = 5;
    static constexpr uint32_t BrdfSampleCount = 2048;
    // the environment cooks filter their samples (IblCookSource), so they converge with far fewer than the BRDF LUT
    static constexpr uint32_t EnvironmentSampleCount = 512;
    // brighter sky texels are clamped before the environment cooks; SkyLight moves the excess into the directional
    // light
    static constexpr float MaxEnvironmentBrightness = 10.f;
};
} // namespace sparkle
