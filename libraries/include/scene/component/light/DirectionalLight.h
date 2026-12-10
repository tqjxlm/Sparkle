#pragma once

#include "scene/component/light/LightSource.h"

namespace sparkle
{
class DirectionalLight : public LightSourceComponent
{
public:
    DirectionalLight();

    std::unique_ptr<RenderProxy> CreateRenderProxy() override;

    void SetColor(const Vector3 &color);

    [[nodiscard]] const Vector3 &GetColor() const
    {
        return color_;
    }

    void OnAttach() override;

    void OnDetach() override;

protected:
    void CollectAttributeUpdates(RenderProxy *proxy, bool transform_changed,
                                 std::vector<std::function<void()>> &updates) override;

private:
    [[nodiscard]] Vector3 GetDirection() const;

    Vector3 color_ = Ones;

    // the render proxy has not got color_ yet
    uint32_t color_dirty_ : 1 = 0;
};
} // namespace sparkle
