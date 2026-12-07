#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sparkle
{
// the kinds of docs/ShaderCompiler.md#binding-manifest
enum class ResourceKind : std::uint8_t
{
    ConstantBuffer,
    StorageBuffer,
    Texture,
    StorageTexture,
    Sampler,
    AccelerationStructure,
    InputAttachment
};

struct ManifestResource
{
    // as declared in the source
    std::string name;
    ResourceKind kind = ResourceKind::ConstantBuffer;
    std::uint32_t set = 0;
    std::uint32_t binding = 0;
    // 0 for an unsized array
    std::uint32_t count = 1;
};

// the resources a compiled entry point uses and where its target binds them
struct BindingManifest
{
    // as the compiled code names it
    std::string entry_point;
    std::vector<ManifestResource> resources;
};

// the manifest file written next to a compiled shader, with its resources sorted by set and binding
std::string ToJson(BindingManifest manifest);
} // namespace sparkle
