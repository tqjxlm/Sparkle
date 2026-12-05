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
    // it is a sphere and we do not allow non-uniform scaling
    // may support non-uniform scaling in the future
    [[nodiscard]] float GetRadius() const
    {
        return GetLocalTransform().GetScale().maxCoeff();
    }
};
} // namespace sparkle
