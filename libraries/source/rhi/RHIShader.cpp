#include "rhi/RHIShader.h"

#include "core/FileManager.h"
#include "core/Hash.h"
#include "rhi/RHI.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <stdexcept>
#include <unordered_map>

namespace sparkle
{
using ResourceType = RHIShaderResourceReflection::ResourceType;

static constexpr int ManifestVersion = 1;

using KindName = std::pair<std::string_view, RHIShaderManifest::Kind>;

static constexpr std::array<KindName, 7> ManifestKinds{{
    {"constant_buffer", RHIShaderManifest::Kind::ConstantBuffer},
    {"storage_buffer", RHIShaderManifest::Kind::StorageBuffer},
    {"texture", RHIShaderManifest::Kind::Texture},
    {"storage_texture", RHIShaderManifest::Kind::StorageTexture},
    {"sampler", RHIShaderManifest::Kind::Sampler},
    {"acceleration_structure", RHIShaderManifest::Kind::AccelerationStructure},
    {"input_attachment", RHIShaderManifest::Kind::InputAttachment},
}};

static RHIShaderManifest::Kind ParseKind(const std::string &name)
{
    for (const auto &[kind_name, kind] : ManifestKinds)
    {
        if (kind_name == name)
        {
            return kind;
        }
    }
    throw std::runtime_error("unknown resource kind " + name);
}

// the type a binding declared as `type` takes for a manifest resource of `kind`, none where they are incompatible
static std::optional<ResourceType> GetResolvedType(ResourceType type, RHIShaderManifest::Kind kind)
{
    switch (kind)
    {
    case RHIShaderManifest::Kind::ConstantBuffer:
        if (type == ResourceType::UniformBuffer || type == ResourceType::DynamicUniformBuffer)
        {
            return type;
        }
        break;
    case RHIShaderManifest::Kind::StorageBuffer:
        if (type == ResourceType::StorageBuffer)
        {
            return type;
        }
        break;
    case RHIShaderManifest::Kind::Texture:
        if (type == ResourceType::Texture2D)
        {
            return type;
        }
        break;
    case RHIShaderManifest::Kind::StorageTexture:
        if (type == ResourceType::StorageImage2D)
        {
            return type;
        }
        break;
    case RHIShaderManifest::Kind::Sampler:
        if (type == ResourceType::Sampler)
        {
            return type;
        }
        break;
    case RHIShaderManifest::Kind::AccelerationStructure:
        if (type == ResourceType::AccelerationStructure)
        {
            return type;
        }
        break;
    case RHIShaderManifest::Kind::InputAttachment:
        if (type == ResourceType::Texture2D)
        {
            return ResourceType::InputAttachment;
        }
        break;
    default:
        UnImplemented(kind);
    }
    return std::nullopt;
}

static RHIShaderManifest ParseManifest(const nlohmann::json &json)
{
    RHIShaderManifest manifest{.entry_point = json.at("entry_point").get<std::string>(), .resources = {}};
    for (const auto &resource : json.at("resources"))
    {
        const auto kind_name = resource.at("kind").get<std::string>();
        const auto kind = ParseKind(kind_name);

        const auto count = resource.at("count").get<uint32_t>();
        if (count > 1)
        {
            throw std::runtime_error("sized resource array " + resource.at("name").get<std::string>());
        }

        manifest.resources.push_back({.name = resource.at("name").get<std::string>(),
                                      .kind = kind,
                                      .set = resource.at("set").get<uint32_t>(),
                                      .binding = resource.at("binding").get<uint32_t>(),
                                      .is_bindless = count == 0});
    }
    return manifest;
}

void RHIShader::LoadManifest(std::string_view extension)
{
    const auto path = GetCompiledPath() + std::string(extension) + ".json";
    try
    {
        const auto json = nlohmann::json::parse(
            FileManager::GetNativeFileManager()->ReadAsType<std::string>(Path::Resource(path)), nullptr, false);
        if (json.is_discarded() || json.value("version", 0) != ManifestVersion)
        {
            throw std::runtime_error(std::format("missing, unreadable or not of version {}", ManifestVersion));
        }
        manifest_ = ParseManifest(json);
    }
    catch (const std::exception &e)
    {
        Log(Error, "invalid binding manifest {} of shader {}: {}", path, GetName(), e.what());
        DumpAndAbort();
    }
}

void RHIShaderResourceTable::Initialize(const RHIShader &shader)
{
    ASSERT(!initialized_);

    std::unordered_map<std::string_view, RHIShaderResourceBinding *> declared;
    for (auto *binding : bindings_)
    {
        binding->state_ = RHIShaderResourceBinding::State::Inactive;
        declared.emplace(binding->decl_.name, binding);
    }

    for (const auto &resource : shader.GetManifest().resources)
    {
        const auto found = declared.find(resource.name);
        if (found == declared.end())
        {
            Log(Error, "shader {} uses {} at set {} binding {}, which its resource table does not declare",
                shader.GetName(), resource.name, resource.set, resource.binding);
            DumpAndAbort();
            continue;
        }
        found->second->Activate(shader, resource);
    }

    initialized_ = true;
}

void RHIShaderResourceSet::AddBinding(RHIShaderResourceBinding *binding)
{
    const auto &decl = binding->decl_;
    auto entry = std::ranges::lower_bound(entries_, decl.binding, {}, &Entry::binding);
    if (entry == entries_.end() || entry->binding != decl.binding)
    {
        entry = entries_.insert(entry, Entry{.binding = decl.binding, .stage_bindings = {}});
    }
    else
    {
        const auto &other = entry->GetBinding()->decl_;
        if (other.name != decl.name || other.type != decl.type || other.is_bindless != decl.is_bindless)
        {
            Log(Error, "shader stages declare set {} binding {} as {} ({}) and {} ({})", decl.set, decl.binding,
                other.name, Enum2Str(other.type), decl.name, Enum2Str(decl.type));
            DumpAndAbort();
        }
    }

    entry->stage_bindings.push_back(binding);
    binding->parent_set_ = this;
    resource_dirty_ = true;
}

void RHIShaderResourceSet::UpdateResourceHash() const
{
    resource_hash_ = 0;

    for (const auto &entry : entries_)
    {
        const auto *binding = entry.GetBinding();
        const auto *resource = binding->GetResource();
        if (!resource)
        {
            Log(Error, "no resource bound to shader resource {}. did you forget to call BindResource?",
                binding->decl_.name);
            DumpAndAbort();
            return;
        }
        for (const auto *stage_binding : entry.stage_bindings)
        {
            if (stage_binding->GetResource() != resource)
            {
                Log(Error, "shader stages bind different resources to {} at set {} binding {}: {} and {}",
                    binding->decl_.name, binding->decl_.set, entry.binding, resource->GetName(),
                    stage_binding->GetResource() ? stage_binding->GetResource()->GetName() : "none");
                DumpAndAbort();
            }
        }
        HashCombine(resource_hash_, resource->GetId());
    }

    resource_dirty_ = false;
}

void RHIShaderResourceSet::UpdateLayoutHash()
{
    CRC32 hasher;

    // the entry count keeps an empty set's hash nonzero, which marks a hash as computed
    HashCombine(hasher, entries_.size());
    for (const auto &entry : entries_)
    {
        const auto &decl = entry.GetBinding()->decl_;
        HashCombine(hasher, entry.binding);
        HashCombine(hasher, decl.type);
        HashCombine(hasher, decl.is_bindless);
    }

    hasher.getHash(reinterpret_cast<unsigned char *>(&layout_hash_));
}

RHIShaderResourceBinding::RHIShaderResourceBinding(RHIShaderResourceTable *resource_table, std::string_view name,
                                                   ResourceType type, bool is_bindless)
    : decl_{.name = name, .type = type, .is_bindless = is_bindless}
{
    resource_table->RegisterBinding(this);
}

void RHIShaderResourceBinding::Activate(const RHIShader &shader, const RHIShaderManifest::Resource &resource)
{
    const auto type = GetResolvedType(decl_.type, resource.kind);
    if (!type || resource.is_bindless != decl_.is_bindless)
    {
        Log(Error, "shader {} uses {} at set {} binding {} as {}{}, but its resource table declares it {}{}",
            shader.GetName(), decl_.name, resource.set, resource.binding, Enum2Str(resource.kind),
            resource.is_bindless ? " array" : "", Enum2Str(decl_.type), decl_.is_bindless ? " array" : "");
        DumpAndAbort();
        return;
    }

    decl_.type = *type;
    decl_.set = resource.set;
    decl_.binding = resource.binding;
    state_ = State::Active;
}

void RHIShaderResourceBinding::BindResource(RHIResource *resource, bool rebind)
{
#ifndef NDEBUG
    ASSERT_F(!RHIContext::deleted_resources_.contains(resource->GetId()), "resource already deleted {}. name {}.",
             resource->GetId(), resource->GetName());
#endif

    if (state_ == State::Unresolved)
    {
        Log(Error, "cannot bind resource {} to shader resource {} before its pipeline compiles",
            resource ? resource->GetName() : "<null>", decl_.name);
        DumpAndAbort();
    }

    if (state_ == State::Inactive)
    {
        return;
    }

    // ids, unlike addresses, are never reused, so a new resource at a freed one's address still dirties the set
    const auto resource_id = resource ? std::optional(resource->GetId()) : std::nullopt;
    if ((resource_id_ != resource_id || rebind) && parent_set_)
    {
        parent_set_->MarkResourceDirty();
    }

    resource_ = resource;
    resource_id_ = resource_id;
}
} // namespace sparkle
