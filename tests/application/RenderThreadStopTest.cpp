#include "application/TestCase.h"

#include "application/AppFramework.h"
#include "core/task/TaskManager.h"
#include "renderer/proxy/MaterialRenderProxy.h"
#include "renderer/proxy/SceneRenderProxy.h"
#include "scene/Scene.h"
#include "scene/SceneNode.h"
#include "scene/component/primitive/SpherePrimitive.h"
#include "scene/material/LambertianMaterial.h"
#include "scene/material/MaterialManager.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <thread>

namespace sparkle
{
// switches a sphere to another material in the last frame while the render thread is still busy with the frame before,
// so the task that removes the previous material from the render thread is still queued when the render thread stops.
// a check queued after it verifies, after the verdict, that the render thread ran it before it exited. the evaluator
// reads the check from the log.
class RenderThreadStopTest : public TestCase
{
    // long enough for the main thread to queue the last frame and stop the render thread while it stalls
    static constexpr auto RenderThreadStall = std::chrono::milliseconds(500);

public:
    Result OnTick(AppFramework &app) override
    {
        if (render_barrier_ && !render_barrier_->IsReady())
        {
            return Result::Pending;
        }

        switch (phase_)
        {
        case Phase::Attach:
            Attach(app.GetScene());
            render_barrier_ = TaskManager::RunInRenderThread([] {});
            phase_ = Phase::Stall;
            return Result::Pending;

        case Phase::Stall:
            TaskManager::RunInRenderThread([] { std::this_thread::sleep_for(RenderThreadStall); });
            phase_ = Phase::Remove;
            return Result::Pending;

        case Phase::Remove:
            Remove(app.GetScene());
            return HasFailed() ? Result::Fail : Result::Pass;

        default:
            return Result::Fail;
        }
    }

    [[nodiscard]] uint32_t GetDefaultTimeoutFrames() const override
    {
        return 600;
    }

private:
    enum class Phase : uint8_t
    {
        Attach,
        Stall,
        Remove,
    };

    void Attach(Scene *scene)
    {
        material_ = MaterialManager::Instance().CreateMaterial<LambertianMaterial>({.name = "RenderThreadStop"});

        auto sphere = std::make_shared<SpherePrimitive>();
        sphere->SetMaterial(material_);
        sphere_ = sphere.get();

        auto node = std::make_shared<SceneNode>(scene, "RenderThreadStopSphere");
        node->AddComponent(sphere);
        scene->GetRootNode()->AddChild(node);
    }

    void Remove(Scene *scene)
    {
        const auto *material_proxy = scene->GetMaterialRenderProxy(material_.get());
        Expect(material_proxy != nullptr, "the material has a render proxy while the sphere uses it");

        sphere_->SetMaterial(MaterialManager::Instance().GetDefaultMaterial());

        TaskManager::RunInRenderThread([this, scene_proxy = scene->GetRenderProxy(), material_proxy]() {
            Expect(std::ranges::none_of(scene_proxy->GetMaterialProxies(),
                                        [material_proxy](const auto &proxy) { return proxy.get() == material_proxy; }),
                   "the render thread removed the render proxy of the previous material before it exited");
        });
    }

    Phase phase_ = Phase::Attach;

    std::shared_ptr<TaskFuture<>> render_barrier_;

    std::shared_ptr<Material> material_;

    // owned by the scene
    SpherePrimitive *sphere_ = nullptr;
};

static TestCaseRegistrar<RenderThreadStopTest> render_thread_stop_test_registrar("render_thread_stop");
} // namespace sparkle
