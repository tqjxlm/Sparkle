#include "scene/component/primitive/PrimitiveComponent.h"

#include "renderer/proxy/PrimitiveRenderProxy.h"
#include "scene/Scene.h"
#include "scene/material/Material.h"

namespace sparkle
{
PrimitiveComponent::PrimitiveComponent(const Vector3 &center, const Vector3 &size) : local_bound_(center, size)
{
}

PrimitiveComponent::~PrimitiveComponent() = default;

void PrimitiveComponent::Tick()
{
    Component::Tick();
}

void PrimitiveComponent::OnAttach()
{
    Component::OnAttach();

    auto *scene = node_->GetScene();

    scene->RegisterPrimitive(this);

    // it will need a material to be able to actually render
    if (material_)
    {
        scene->RegisterMaterial(material_.get());

        RecreateRenderProxy();
    }
}

void PrimitiveComponent::OnDetach()
{
    RenderableComponent::OnDetach();

    auto *scene = node_->GetScene();

    if (material_)
    {
        scene->UnregisterMaterial(material_.get());
    }

    scene->UnregisterPrimitive(this);
}

void PrimitiveComponent::SetMaterial(const std::shared_ptr<Material> &material)
{
    if (material == material_)
    {
        return;
    }

    // a component that is not attached to a scene has no rendering resources to refresh
    if (!is_attached_)
    {
        material_ = material;
        return;
    }

    auto *scene = node_->GetScene();

    if (material_)
    {
        scene->UnregisterMaterial(material_.get());
    }

    material_ = material;

    if (material_)
    {
        scene->RegisterMaterial(material_.get());
        RecreateRenderProxy();
    }
    else
    {
        DestroyRenderProxy();
    }
}

std::unique_ptr<RenderProxy> PrimitiveComponent::CreateRenderProxy()
{
    auto proxy = CreatePrimitiveRenderProxy();

    proxy->SetMaterialRenderProxy(node_->GetScene()->GetMaterialRenderProxy(material_.get()));

    return proxy;
}
} // namespace sparkle
