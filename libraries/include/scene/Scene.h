#pragma once

#include "core/Event.h"
#include "core/Exception.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sparkle
{
class SceneNode;
class PrimitiveComponent;
class RenderableComponent;
class CameraComponent;
class SceneRenderProxy;
class Material;
class MaterialRenderProxy;
class DirectionalLight;
class SkyLight;

// A generation-safe scene task. Cleanup retires the current generation, so a late
// completion cannot decrement or fail the next scene loaded into the same Scene.
class SceneAsyncTask
{
public:
    ~SceneAsyncTask();

    SceneAsyncTask(const SceneAsyncTask &) = delete;
    SceneAsyncTask &operator=(const SceneAsyncTask &) = delete;

    void Complete(bool succeeded);

    [[nodiscard]] bool IsActive() const;

private:
    struct State;

    explicit SceneAsyncTask(std::shared_ptr<State> state);

    std::shared_ptr<State> state_;
    std::atomic<bool> completed_{false};

    friend class Scene;
};

class Scene
{
public:
    explicit Scene();

    ~Scene();

    [[nodiscard]] const std::unordered_set<PrimitiveComponent *> &GetPrimitives() const
    {
        return primitives_;
    }

    [[nodiscard]] SceneNode *GetRootNode() const
    {
        return root_node_.get();
    }

    void Cleanup();

    void Tick();

    // sends the render state changed since the last call to the render thread, as one render task of values
    void ProcessChange();

    // main thread. the render state of an attached component changed
    void AddRenderStateChange(RenderableComponent *component);

    // main thread. the component leaves the scene before its render state change is sent
    void RemoveRenderStateChange(RenderableComponent *component);

    // main thread. the parameters of a material the scene uses changed
    void AddMaterialChange(Material *material);

    // the scene's render proxy of a material it uses, or null. the render thread holds it, or will once the render
    // commands queued so far ran: the main thread passes it to render commands and never dereferences it
    [[nodiscard]] MaterialRenderProxy *GetMaterialRenderProxy(Material *material) const;

    // main thread. the material's render proxy reaches the render thread with its first registration
    void RegisterMaterial(Material *material);

    // main thread. the render thread drops the material's render proxy with its last registration
    void UnregisterMaterial(Material *material);

    void RegisterPrimitive(PrimitiveComponent *primitive);

    void UnregisterPrimitive(PrimitiveComponent *primitive);

    [[nodiscard]] bool BoxCollides(const PrimitiveComponent *primitive) const;

    // recreates every render proxy under a new scene render proxy. runs on the render thread while the main thread
    // waits for it
    void RecreateRenderProxy();

    SceneRenderProxy *GetRenderProxy()
    {
        ASSERT(render_proxy_);
        return render_proxy_.get();
    }

#pragma region Unique Components

    // every attached camera, light and sky registers here. the scene render proxy holds the ones that take effect.

    // the last camera to attach is the main camera
    [[nodiscard]] CameraComponent *GetMainCamera() const
    {
        return cameras_.empty() ? nullptr : cameras_.back();
    }

    void AddCamera(CameraComponent *camera);

    void RemoveCamera(CameraComponent *camera);

    // the first directional light to attach takes effect
    [[nodiscard]] DirectionalLight *GetDirectionalLight() const
    {
        return directional_lights_.empty() ? nullptr : directional_lights_.front();
    }

    void AddDirectionalLight(DirectionalLight *light);

    void RemoveDirectionalLight(DirectionalLight *light);

    // the last sky light to attach takes effect
    [[nodiscard]] SkyLight *GetSkyLight() const
    {
        return sky_lights_.empty() ? nullptr : sky_lights_.back();
    }

    void AddSkyLight(SkyLight *light);

    void RemoveSkyLight(SkyLight *light);

#pragma endregion

#pragma region Async Task Tracking

    [[nodiscard]] std::shared_ptr<SceneAsyncTask> RegisterAsyncTask();

    [[nodiscard]] bool HasPendingAsyncTasks() const;

    [[nodiscard]] bool DidAsyncTasksSucceed() const;

#pragma endregion

private:
    static std::unique_ptr<SceneRenderProxy> CreateRenderProxy();

    struct MaterialUsage
    {
        uint32_t count = 0;

        MaterialRenderProxy *render_proxy = nullptr;

        // in material_changes_
        bool changed = false;
    };

    void AddMaterialRenderProxy(Material *material, MaterialUsage &usage);

    void RemoveMaterialRenderProxy(Material *material, MaterialUsage &usage);

    void SendMainCamera();

    void SendDirectionalLight();

    void SendSkyLight();

    std::unique_ptr<SceneRenderProxy> render_proxy_;
    std::unique_ptr<SceneNode> root_node_;

    std::unordered_set<PrimitiveComponent *> primitives_;
    std::unordered_map<Material *, MaterialUsage> material_usage_;

    std::vector<RenderableComponent *> render_state_changes_;
    std::vector<Material *> material_changes_;

    // in attach order
    std::vector<CameraComponent *> cameras_;
    std::vector<DirectionalLight *> directional_lights_;
    std::vector<SkyLight *> sky_lights_;

    std::shared_ptr<SceneAsyncTask::State> async_state_;

    // scene input is claimed once for the scene's lifetime. the handlers resolve the scene state
    // they act on at dispatch time, so loading another scene never rebinds them.
    std::vector<std::unique_ptr<EventSubscription>> input_subscriptions_;
};
} // namespace sparkle
