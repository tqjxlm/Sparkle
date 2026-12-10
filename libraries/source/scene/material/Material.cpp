#include "scene/material/Material.h"

#include "renderer/proxy/MaterialRenderProxy.h"
#include "scene/Scene.h"

#include <algorithm>
#include <utility>

namespace sparkle
{
Material::Material(MaterialResource raw_material) : raw_material_(std::move(raw_material))
{
    ASSERT(!raw_material_.name.empty());
}

Material::~Material()
{
    ASSERT(scenes_.empty());
}

std::unique_ptr<MaterialRenderProxy> Material::CreateRenderProxy()
{
    return CreateRenderProxyInternal();
}

void Material::AddScene(Scene *scene)
{
    ASSERT(std::ranges::find(scenes_, scene) == scenes_.end());
    scenes_.push_back(scene);
}

void Material::RemoveScene(Scene *scene)
{
    std::erase(scenes_, scene);
}

void Material::SetBaseColor(const Vector3 &base_color)
{
    raw_material_.base_color = base_color;
    MarkParametersDirty();
}

void Material::SetEmissiveColor(const Vector3 &emissive_color)
{
    raw_material_.emissive_color = emissive_color;
    MarkParametersDirty();
}

void Material::SetMetallic(float metallic)
{
    raw_material_.metallic = metallic;
    MarkParametersDirty();
}

void Material::SetRoughness(float roughness)
{
    raw_material_.roughness = roughness;
    MarkParametersDirty();
}

void Material::SetEta(float eta)
{
    raw_material_.eta = eta;
    MarkParametersDirty();
}

void Material::MarkParametersDirty()
{
    // a scene that uses the material later snapshots the change in its render proxy
    for (auto *scene : scenes_)
    {
        scene->AddMaterialChange(this);
    }
}
} // namespace sparkle
