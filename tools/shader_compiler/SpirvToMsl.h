#pragma once

#include "BindingManifest.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace sparkle
{
enum class MetalPlatform : std::uint8_t
{
    MacOS,
    IOS
};

struct MslOutput
{
    std::string code;
    BindingManifest manifest;
};

// cross-compiles a SPIR-V module to MSL with SPIRV-Cross (built on Apple hosts only), and lists the resources the MSL
// uses. prints errors to stderr, and returns nullopt on failure.
std::optional<MslOutput> CrossCompileSpirvToMsl(const std::filesystem::path &spirv, MetalPlatform platform);
} // namespace sparkle
