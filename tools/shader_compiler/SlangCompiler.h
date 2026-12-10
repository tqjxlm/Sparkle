#pragma once

#include "BindingManifest.h"

#include <slang.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace sparkle
{
enum class ShaderFormat : std::uint8_t
{
    Spirv,
    Msl
};

struct SlangOutput
{
    std::string code;
    // the files the module read, as Slang reports them
    std::vector<std::filesystem::path> dependencies;
    BindingManifest manifest;
};

// compiles the shader_main entry point of a Slang source to one format, forwarding slangc options, and lists the
// resources the compiled code uses. prints every diagnostic to stderr, and returns nullopt on failure.
std::optional<SlangOutput> CompileSlang(const std::filesystem::path &source, SlangStage stage, ShaderFormat format,
                                        std::span<const char *const> slang_options);
} // namespace sparkle
