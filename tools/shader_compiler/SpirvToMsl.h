#pragma once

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

// cross-compiles a SPIR-V module to MSL with SPIRV-Cross (built on Apple hosts only). prints errors to stderr, and
// returns nullopt on failure.
std::optional<std::string> CrossCompileSpirvToMsl(const std::filesystem::path &spirv, MetalPlatform platform);
} // namespace sparkle
