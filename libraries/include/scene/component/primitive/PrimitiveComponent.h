#pragma once

#include "scene/component/RenderableComponent.h"

#include "core/math/AABB.h"

namespace sparkle
{
class Material;
class PrimitiveRenderProxy;

class PrimitiveComponent : public RenderableComponent
{
public:
    PrimitiveComponent(const Vector3 &center, const Vector3 &size);

    ~PrimitiveComponent() override;

    void Tick() override;

    void OnAttach() override;

    void OnDetach() override;

    [[nodiscard]] AABB GetWorldBoundingBox() const override
    {
        return local_bound_.TransformTo(GetTransform());
    }

    void SetMaterial(const std::shared_ptr<Material> &material);

    [[nodiscard]] Material *GetMaterial() const
    {
        return material_.get();
    }

    [[nodiscard]] AABB GetLocalBoundingBox() const
    {
        return local_bound_;
    }

protected:
    // the primitive render proxy of the subclass, without the material
    [[nodiscard]] virtual std::unique_ptr<PrimitiveRenderProxy> CreatePrimitiveRenderProxy() = 0;

    std::shared_ptr<Material> material_;

    AABB local_bound_;

private:
    std::unique_ptr<RenderProxy> CreateRenderProxy() final;
};
} // namespace sparkle
