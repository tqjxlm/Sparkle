#include "scene/component/light/DirectionalLight.h"

#include "core/math/Transform.h"
#include "renderer/proxy/DirectionalLightRenderProxy.h"
#include "scene/Scene.h"

namespace sparkle
{
DirectionalLight::DirectionalLight() = default;

Vector3 DirectionalLight::GetDirection() const
{
    return GetTransform().TransformDirection(Front);
}

void DirectionalLight::SetColor(const Vector3 &color)
{
    if (color == color_)
    {
        return;
    }

    color_ = color;
    color_dirty_ = true;

    MarkRenderStateDirty();
}

void DirectionalLight::CollectAttributeUpdates(RenderProxy *proxy, bool transform_changed,
                                               std::vector<std::function<void()>> &updates)
{
    LightSourceComponent::CollectAttributeUpdates(proxy, transform_changed, updates);

    auto *light_proxy = static_cast<DirectionalLightRenderProxy *>(proxy);

    // the direction follows the transform
    if (transform_changed)
    {
        updates.emplace_back([light_proxy, direction = GetDirection()]() { light_proxy->UpdateMatrices(direction); });
    }

    if (color_dirty_)
    {
        color_dirty_ = false;
        updates.emplace_back([light_proxy, color = color_]() { light_proxy->SetColor(color); });
    }
}

std::unique_ptr<RenderProxy> DirectionalLight::CreateRenderProxy()
{
    auto proxy = std::make_unique<DirectionalLightRenderProxy>();

    proxy->SetColor(color_);
    color_dirty_ = false;

    proxy->UpdateMatrices(GetDirection());

    return proxy;
}

void DirectionalLight::OnAttach()
{
    LightSourceComponent::OnAttach();

    node_->GetScene()->AddDirectionalLight(this);
}

void DirectionalLight::OnDetach()
{
    node_->GetScene()->RemoveDirectionalLight(this);

    LightSourceComponent::OnDetach();
}
} // namespace sparkle
