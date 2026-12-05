#include "scene/component/light/LightSource.h"

namespace sparkle
{
LightSourceComponent::LightSourceComponent() = default;

LightSourceComponent::~LightSourceComponent() = default;

void LightSourceComponent::OnAttach()
{
    RenderableComponent::OnAttach();

    RecreateRenderProxy();
}
} // namespace sparkle
