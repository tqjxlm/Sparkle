#include "scene/component/primitive/SpherePrimitive.h"

#include "io/Mesh.h"
#include "renderer/proxy/SphereRenderProxy.h"

namespace sparkle
{
SpherePrimitive::SpherePrimitive() : MeshPrimitive(Mesh::GetUnitSphere())
{
}

std::unique_ptr<PrimitiveRenderProxy> SpherePrimitive::CreatePrimitiveRenderProxy()
{
    auto proxy = std::make_unique<SphereRenderProxy>(raw_mesh_, node_->GetName(), local_bound_);

    proxy->SetRadius(GetRadius());

    return proxy;
}

void SpherePrimitive::CollectAttributeUpdates(RenderProxy *proxy, bool transform_changed,
                                              std::vector<std::function<void()>> &updates)
{
    MeshPrimitive::CollectAttributeUpdates(proxy, transform_changed, updates);

    // the radius follows the scale, which changes only with the transform
    if (transform_changed)
    {
        updates.emplace_back([proxy, radius = GetRadius()]() { proxy->As<SphereRenderProxy>()->SetRadius(radius); });
    }
}
} // namespace sparkle
