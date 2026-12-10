#pragma once

#include "scene/component/Component.h"

#include <functional>
#include <vector>

namespace sparkle
{
class RenderProxy;

// the main thread creates the render proxy of a renderable component from a snapshot of its state and hands it to the
// render thread. the render commands it queues afterwards carry the proxy and values, never the component.
class RenderableComponent : public Component
{
public:
    RenderableComponent();

    ~RenderableComponent() override;

    // the render proxy the render thread holds, or will once the render commands queued so far ran. null while the
    // component has none. the main thread passes it to render commands and never dereferences it
    [[nodiscard]] RenderProxy *GetRenderProxy() const
    {
        return render_proxy_;
    }

    void OnTransformChange() override;

    void OnDetach() override;

    // main thread. the render thread drops the render proxy
    void DestroyRenderProxy();

    // main thread. a render proxy from the component's current state replaces the current one on the render thread
    void RecreateRenderProxy();

    // main thread, for Scene::ProcessChange: appends the render commands that bring the render proxy up to the state
    // changed since it last got it
    void CollectRenderUpdates(std::vector<std::function<void()>> &updates);

protected:
    // the state change reaches the render thread with the scene's next batch of render updates
    void MarkRenderStateDirty();

    // appends the render commands for the state other than the transform. transform_changed tells whether the render
    // proxy gets a new world transform in this batch
    virtual void CollectAttributeUpdates([[maybe_unused]] RenderProxy *proxy, [[maybe_unused]] bool transform_changed,
                                         [[maybe_unused]] std::vector<std::function<void()>> &updates)
    {
    }

private:
    // a new render proxy from the component's current state, without the transform
    [[nodiscard]] virtual std::unique_ptr<RenderProxy> CreateRenderProxy() = 0;

    // the transform the render proxy gets: the world transform, unless the component places its proxy otherwise
    [[nodiscard]] virtual Transform GetRenderTransform() const
    {
        return GetTransform();
    }

    RenderProxy *render_proxy_ = nullptr;

    // the render transform the render proxy got last
    Mat4 sent_transform_ = Mat4::Identity();

    // in the scene's list of render state changes
    uint32_t render_state_dirty_ : 1 = 0;
};
} // namespace sparkle
