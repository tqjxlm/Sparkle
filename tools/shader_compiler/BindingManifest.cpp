#include "BindingManifest.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <tuple>

namespace sparkle
{
namespace
{
constexpr int ManifestVersion = 1;

std::string_view KindName(ResourceKind kind)
{
    switch (kind)
    {
    case ResourceKind::ConstantBuffer:
        return "constant_buffer";
    case ResourceKind::StorageBuffer:
        return "storage_buffer";
    case ResourceKind::Texture:
        return "texture";
    case ResourceKind::StorageTexture:
        return "storage_texture";
    case ResourceKind::Sampler:
        return "sampler";
    case ResourceKind::AccelerationStructure:
        return "acceleration_structure";
    case ResourceKind::InputAttachment:
        return "input_attachment";
    }
    return {};
}

// a JSON string literal
std::string Quoted(std::string_view text)
{
    constexpr std::string_view HexDigits = "0123456789abcdef";
    std::string quoted = "\"";
    for (const char character : text)
    {
        const auto code = static_cast<unsigned char>(character);
        if (character == '"' || character == '\\')
        {
            quoted += '\\';
            quoted += character;
        }
        else if (code < 0x20)
        {
            quoted += "\\u00";
            quoted += HexDigits[code >> 4];
            quoted += HexDigits[code & 0xf];
        }
        else
        {
            quoted += character;
        }
    }
    quoted += '"';
    return quoted;
}
} // namespace

std::string ToJson(BindingManifest manifest)
{
    // the Metal namespaces share set 0 and their binding numbers, so the kind and name break ties
    std::ranges::sort(manifest.resources, {}, [](const ManifestResource &resource) {
        return std::tie(resource.set, resource.binding, resource.kind, resource.name);
    });

    std::string json = "{\n";
    json += "  \"version\": " + std::to_string(ManifestVersion) + ",\n";
    json += "  \"entry_point\": " + Quoted(manifest.entry_point) + ",\n";
    json += "  \"resources\": [";
    for (std::size_t index = 0; index < manifest.resources.size(); ++index)
    {
        const ManifestResource &resource = manifest.resources[index];
        json += index == 0 ? "\n    {\"name\": " : ",\n    {\"name\": ";
        json += Quoted(resource.name);
        json += ", \"kind\": ";
        json += Quoted(KindName(resource.kind));
        json += ", \"set\": ";
        json += std::to_string(resource.set);
        json += ", \"binding\": ";
        json += std::to_string(resource.binding);
        json += ", \"count\": ";
        json += std::to_string(resource.count);
        json += "}";
    }
    json += manifest.resources.empty() ? "]\n" : "\n  ]\n";
    json += "}\n";
    return json;
}
} // namespace sparkle
