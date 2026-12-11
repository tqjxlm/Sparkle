#include "scene/Scene.h"

#include "core/Profiler.h"
#include "core/ThreadManager.h"
#include "core/task/TaskManager.h"
#include "renderer/proxy/CameraRenderProxy.h"
#include "renderer/proxy/DirectionalLightRenderProxy.h"
#include "renderer/proxy/MaterialRenderProxy.h"
#include "renderer/proxy/SceneRenderProxy.h"
#include "renderer/proxy/SkyRenderProxy.h"
#include "scene/SceneManager.h"
#include "scene/SceneNode.h"
#include "scene/component/camera/CameraComponent.h"
#include "scene/component/light/DirectionalLight.h"
#include "scene/component/light/SkyLight.h"
#include "scene/component/primitive/PrimitiveComponent.h"
#include "scene/material/Material.h"

#include <functional>
#include <iterator>
#include <queue>
#include <ranges>
#include <utility>

namespace sparkle
{
struct SceneAsyncTask::State
{
    std::atomic<int32_t> pending_tasks{0};
    std::atomic<bool> succeeded{true};
    std::atomic<bool> active{true};
};

SceneAsyncTask::SceneAsyncTask(std::shared_ptr<State> state) : state_(std::move(state))
{
}

SceneAsyncTask::~SceneAsyncTask()
{
    Complete(false);
}

void SceneAsyncTask::Complete(bool succeeded)
{
    if (completed_.exchange(true))
    {
        return;
    }

    if (!succeeded)
    {
        state_->succeeded.store(false);
    }

    const auto previous = state_->pending_tasks.fetch_sub(1);
    ASSERT(previous > 0);
}

bool SceneAsyncTask::IsActive() const
{
    return state_->active.load();
}

Scene::Scene()
    : render_proxy_(CreateRenderProxy()), root_node_(std::make_unique<SceneNode>(this, "SceneRoot", true)),
      async_state_(std::make_shared<SceneAsyncTask::State>())
{
    input_subscriptions_ = CameraComponent::BindSceneInput(*this);

    auto debug_subscriptions = SceneManager::BindDebugInput(*this);
    std::ranges::move(debug_subscriptions, std::back_inserter(input_subscriptions_));
}

Scene::~Scene()
{
    Cleanup();

    // the removal commands of the detached components and materials capture the scene render proxy, which dies with
    // the scene
    TaskManager::FlushRenderThread();
}

void Scene::Tick()
{
    PROFILE_SCOPE("Scene::Tick");

    std::queue<SceneNode *> q;
    q.emplace(root_node_.get());

    while (!q.empty())
    {
        auto count = q.size();
        for (unsigned i = 0; i < count; i++)
        {
            SceneNode *node = q.front();
            q.pop();

            node->Tick();

            for (const auto &child : node->GetChildren())
            {
                q.emplace(child.get());
            }
        }
    }
}

void Scene::ProcessChange()
{
    PROFILE_SCOPE("Scene::ProcessChange");

    root_node_->PropagateTransformChange();

    std::vector<std::function<void()>> updates;
    for (auto *component : render_state_changes_)
    {
        component->CollectRenderUpdates(updates);
    }
    render_state_changes_.clear();

    for (auto *material : material_changes_)
    {
        auto &usage = material_usage_.at(material);
        usage.changed = false;
        updates.emplace_back(
            [scene_proxy = GetRenderProxy(), proxy = usage.render_proxy, parameters = material->GetRawMaterial()]() {
                scene_proxy->UpdateMaterial(proxy, parameters);
            });
    }
    material_changes_.clear();

    if (updates.empty())
    {
        return;
    }

    TaskManager::RunInRenderThread([batch = std::move(updates)]() {
        for (const auto &update : batch)
        {
            update();
        }
    });
}

void Scene::AddRenderStateChange(RenderableComponent *component)
{
    render_state_changes_.push_back(component);
}

void Scene::RemoveRenderStateChange(RenderableComponent *component)
{
    std::erase(render_state_changes_, component);
}

void Scene::AddMaterialChange(Material *material)
{
    auto &usage = material_usage_.at(material);
    if (!usage.changed)
    {
        usage.changed = true;
        material_changes_.push_back(material);
    }
}

MaterialRenderProxy *Scene::GetMaterialRenderProxy(Material *material) const
{
    const auto usage = material_usage_.find(material);
    return usage == material_usage_.end() ? nullptr : usage->second.render_proxy;
}

void Scene::RecreateRenderProxy()
{
    // the main thread waits, so this runs the main thread's scene management, and the render commands it queues run at
    // once
    ASSERT(ThreadManager::IsInRenderThread());

    Log(Debug, "Recreating render proxy for the whole scene");

    std::vector<RenderableComponent *> renderables;
    root_node_->Traverse([&renderables](SceneNode *node) {
        for (const auto &component : node->GetComponents())
        {
            if (component->IsRenderable())
            {
                auto *renderable = static_cast<RenderableComponent *>(component.get());
                if (renderable->GetRenderProxy())
                {
                    renderables.push_back(renderable);
                }
            }
        }
    });

    for (auto *renderable : renderables)
    {
        renderable->DestroyRenderProxy();
    }

    for (auto &[material, usage] : material_usage_)
    {
        RemoveMaterialRenderProxy(material, usage);
    }

    render_proxy_ = CreateRenderProxy();

    for (auto &[material, usage] : material_usage_)
    {
        AddMaterialRenderProxy(material, usage);
    }

    for (auto *renderable : renderables)
    {
        renderable->RecreateRenderProxy();
    }

    SendMainCamera();
    SendDirectionalLight();
    SendSkyLight();
}

std::unique_ptr<SceneRenderProxy> Scene::CreateRenderProxy()
{
    auto proxy = std::make_unique<SceneRenderProxy>();
    return proxy;
}

void Scene::RegisterPrimitive(PrimitiveComponent *primitive)
{
    ASSERT(!primitives_.contains(primitive));
    primitives_.insert(primitive);
}

void Scene::UnregisterPrimitive(PrimitiveComponent *primitive)
{
    ASSERT(primitives_.contains(primitive))

    primitives_.erase(primitive);
}

bool Scene::BoxCollides(const PrimitiveComponent *primitive) const
{
    return std::ranges::any_of(primitives_, [&primitive](const auto &existed) {
        return primitive != existed && primitive->GetWorldBoundingBox().Intersect(existed->GetWorldBoundingBox());
    });
}

std::shared_ptr<SceneAsyncTask> Scene::RegisterAsyncTask()
{
    if (async_state_->pending_tasks.fetch_add(1) == 0)
    {
        async_state_->succeeded.store(true);
    }
    return std::shared_ptr<SceneAsyncTask>(new SceneAsyncTask(async_state_));
}

bool Scene::HasPendingAsyncTasks() const
{
    return async_state_->pending_tasks.load() > 0;
}

bool Scene::DidAsyncTasksSucceed() const
{
    ASSERT(!HasPendingAsyncTasks());
    return async_state_->succeeded.load();
}

void Scene::Cleanup()
{
    async_state_->active.store(false);
    async_state_ = std::make_shared<SceneAsyncTask::State>();

    // the cameras and lights leave together, handing their roles to none of each other
    cameras_.clear();
    directional_lights_.clear();
    sky_lights_.clear();

    render_state_changes_.clear();

    root_node_->Traverse([](SceneNode *node) {
        for (const auto &component : node->GetComponents())
        {
            component->OnDetach();
        }
    });

    root_node_ = std::make_unique<SceneNode>(this, "SceneRoot", true);
}

void Scene::UnregisterMaterial(Material *material)
{
    const auto usage = material_usage_.find(material);
    if (usage == material_usage_.end())
    {
        return;
    }

    if (--usage->second.count == 0)
    {
        RemoveMaterialRenderProxy(material, usage->second);
        material->RemoveScene(this);

        material_usage_.erase(usage);
    }
}

void Scene::RegisterMaterial(Material *material)
{
    auto &usage = material_usage_[material];
    if (usage.count++ == 0)
    {
        material->AddScene(this);
        AddMaterialRenderProxy(material, usage);
    }
}

void Scene::AddMaterialRenderProxy(Material *material, MaterialUsage &usage)
{
    auto created = material->CreateRenderProxy();
    usage.render_proxy = created.get();

    // the render task takes ownership: every queued render task runs, also when the render thread stops
    TaskManager::RunInRenderThread([scene_proxy = GetRenderProxy(), proxy = created.release()]() {
        scene_proxy->AddMaterial(std::unique_ptr<MaterialRenderProxy>(proxy));
    });
}

void Scene::RemoveMaterialRenderProxy(Material *material, MaterialUsage &usage)
{
    if (usage.changed)
    {
        usage.changed = false;
        std::erase(material_changes_, material);
    }

    TaskManager::RunInRenderThread(
        [scene_proxy = GetRenderProxy(), proxy = std::exchange(usage.render_proxy, nullptr)]() {
            scene_proxy->RemoveMaterial(proxy);
            proxy->Destroy();
        });
}

void Scene::AddCamera(CameraComponent *camera)
{
    cameras_.push_back(camera);
    SendMainCamera();
}

void Scene::RemoveCamera(CameraComponent *camera)
{
    const bool was_main = camera == GetMainCamera();
    std::erase(cameras_, camera);
    if (was_main)
    {
        SendMainCamera();
    }
}

void Scene::AddDirectionalLight(DirectionalLight *light)
{
    directional_lights_.push_back(light);
    if (light == GetDirectionalLight())
    {
        SendDirectionalLight();
    }
    else
    {
        Log(Warn, "multiple directional lights detected, only the first one takes effect");
    }
}

void Scene::RemoveDirectionalLight(DirectionalLight *light)
{
    const bool was_active = light == GetDirectionalLight();
    std::erase(directional_lights_, light);
    if (was_active)
    {
        SendDirectionalLight();
    }
}

void Scene::AddSkyLight(SkyLight *light)
{
    sky_lights_.push_back(light);
    SendSkyLight();
}

void Scene::RemoveSkyLight(SkyLight *light)
{
    const bool was_active = light == GetSkyLight();
    std::erase(sky_lights_, light);
    if (was_active)
    {
        SendSkyLight();
    }
}

void Scene::SendMainCamera()
{
    const auto *camera = GetMainCamera();
    TaskManager::RunInRenderThread(
        [scene_proxy = GetRenderProxy(), proxy = camera ? static_cast<CameraRenderProxy *>(camera->GetRenderProxy())
                                                        : nullptr]() { scene_proxy->SetCamera(proxy); });
}

void Scene::SendDirectionalLight()
{
    const auto *light = GetDirectionalLight();
    TaskManager::RunInRenderThread([scene_proxy = GetRenderProxy(),
                                    proxy = light ? static_cast<DirectionalLightRenderProxy *>(light->GetRenderProxy())
                                                  : nullptr]() { scene_proxy->SetDirectionalLight(proxy); });
}

void Scene::SendSkyLight()
{
    const auto *light = GetSkyLight();
    TaskManager::RunInRenderThread(
        [scene_proxy = GetRenderProxy(), proxy = light ? static_cast<SkyRenderProxy *>(light->GetRenderProxy())
                                                       : nullptr]() { scene_proxy->SetSkyLight(proxy); });
}
} // namespace sparkle
