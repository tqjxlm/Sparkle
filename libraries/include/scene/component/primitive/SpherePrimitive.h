#pragma once

#include "scene/component/primitive/MeshPrimitive.h"

namespace sparkle
{
class SpherePrimitive : public MeshPrimitive
{
public:
    explicit SpherePrimitive();

protected:
    std::unique_ptr<PrimitiveRenderProxy> CreatePrimitiveRenderProxy() override;

    void CollectAttributeUpdates(RenderProxy *proxy, bool transform_changed,
                                 std::vector<std::function<void()>> &updates) override;

private:
    // the world radius of the unit sphere mesh under the world transform, which every pipeline renders. a non-uniform
    // scale is not supported: the cpu path tracer intersects a sphere of the largest scale
    [[nodiscard]] float GetRadius() const
    {
        return GetTransform().GetScale().maxCoeff();
    }
};
} // namespace sparkle
