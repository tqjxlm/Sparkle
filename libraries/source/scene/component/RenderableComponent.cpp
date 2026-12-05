#include "scene/component/RenderableComponent.h"

#include "core/RenderProxy.h"
#include "core/task/TaskManager.h"
#include "renderer/proxy/SceneRenderProxy.h"
#include "scene/Scene.h"

#include <utility>

namespace sparkle
{
RenderableComponent::RenderableComponent()
{
    is_renderable_ = true;
}

RenderableComponent::~RenderableComponent() = default;

void RenderableComponent::OnDetach()
{
    DestroyRenderProxy();

    if (render_state_dirty_)
    {
        render_state_dirty_ = false;
        node_->GetScene()->RemoveRenderStateChange(this);
    }

    Component::OnDetach();
}

void RenderableComponent::DestroyRenderProxy()
{
    if (!render_proxy_)
    {
        return;
    }

    TaskManager::RunInRenderThread([scene_proxy = node_->GetScene()->GetRenderProxy(), proxy = render_proxy_]() {
        scene_proxy->RemoveRenderProxy(proxy);
    });

    render_proxy_ = nullptr;
}

void RenderableComponent::RecreateRenderProxy()
{
    auto proxy = CreateRenderProxy();

    const auto transform = GetRenderTransform();
    proxy->UpdateTransform(transform);
    sent_transform_ = transform.GetMatrix();

    auto *old_proxy = std::exchange(render_proxy_, proxy.get());

    // the render task takes ownership: every queued render task runs, also when the render thread stops
    TaskManager::RunInRenderThread(
        [scene_proxy = node_->GetScene()->GetRenderProxy(), old_proxy, new_proxy = proxy.release()]() {
            std::unique_ptr<RenderProxy> owned_proxy(new_proxy);
            if (old_proxy)
            {
                scene_proxy->ReplaceRenderProxy(old_proxy, std::move(owned_proxy));
            }
            else
            {
                scene_proxy->AddRenderProxy(std::move(owned_proxy));
            }
        });
}

void RenderableComponent::OnTransformChange()
{
    Component::OnTransformChange();

    MarkRenderStateDirty();
}

void RenderableComponent::MarkRenderStateDirty()
{
    if (!is_attached_ || render_state_dirty_)
    {
        return;
    }

    render_state_dirty_ = true;
    node_->GetScene()->AddRenderStateChange(this);
}

void RenderableComponent::CollectRenderUpdates(std::vector<std::function<void()>> &updates)
{
    render_state_dirty_ = false;

    if (!render_proxy_)
    {
        return;
    }

    const auto transform = GetRenderTransform();
    const bool transform_changed = transform.GetMatrix() != sent_transform_;
    if (transform_changed)
    {
        sent_transform_ = transform.GetMatrix();
        updates.emplace_back([proxy = render_proxy_, transform]() { proxy->UpdateTransform(transform); });
    }

    CollectAttributeUpdates(render_proxy_, transform_changed, updates);
}
} // namespace sparkle
