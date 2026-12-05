#include "application/AppFramework.h"
#include "application/RenderFramework.h"
#include "application/TestCase.h"
#include "core/ThreadManager.h"
#include "core/task/TaskManager.h"
#include "renderer/proxy/SceneRenderProxy.h"
#include "scene/FindPrimitiveProxy.h"
#include "scene/Scene.h"
#include "scene/SceneNode.h"
#include "scene/component/Component.h"
#include "scene/component/primitive/SpherePrimitive.h"
#include "scene/material/LambertianMaterial.h"
#include "scene/material/MaterialManager.h"

#include <format>
#include <memory>
#include <string>
#include <vector>

namespace sparkle
{
// removes many spheres from the scene one by one, and cleans up a second scene, all in one frame. the main thread must
// not wait for the render thread: a render task queued before the removals has not run once they are done. the render
// thread then holds none of the removed spheres.
class SceneRemovalNoFlushTest : public TestCase
{
    static constexpr uint32_t SphereCount = 64;
    static constexpr const char *SphereName = "NoFlushSphere";

public:
    Result OnTick(AppFramework &app) override
    {
        if (pending_ && !pending_->IsReady())
        {
            return Result::Pending;
        }

        auto *scene = app.GetScene();

        switch (stage_)
        {
        case Stage::WaitLoaded:
            if (!app.GetRenderFramework()->IsReadyForAutoScreenshot())
            {
                return Result::Pending;
            }
            primitive_count_ = scene->GetPrimitives().size();
            pending_ = TaskManager::RunInRenderThread([this, scene_proxy = scene->GetRenderProxy()]() {
                render_primitive_count_ = scene_proxy->GetPrimitives().size();
            });
            stage_ = Stage::Add;
            return Result::Pending;

        case Stage::Add:
            Add(scene);
            pending_ = TaskManager::RunInRenderThread([] {});
            stage_ = Stage::VerifyAdded;
            return Result::Pending;

        case Stage::VerifyAdded:
            CheckRenderThread(scene, SphereCount, "after the spheres attach");
            stage_ = Stage::Remove;
            return Result::Pending;

        case Stage::Remove:
            Remove(scene);
            pending_ = TaskManager::RunInRenderThread([] {});
            stage_ = Stage::VerifyRemoved;
            return Result::Pending;

        case Stage::VerifyRemoved:
            Expect(scene->GetPrimitives().size() == primitive_count_, "the scene holds none of the removed spheres");
            CheckRenderThread(scene, 0, "after the spheres are removed");
            stage_ = Stage::Done;
            return Result::Pending;

        case Stage::Done:
            // the scene's destruction waits for the render thread, which ran its removal commands already
            own_scene_.reset();
            return HasFailed() ? Result::Fail : Result::Pass;

        default:
            return Result::Fail;
        }
    }

private:
    enum class Stage : uint8_t
    {
        WaitLoaded,
        Add,
        VerifyAdded,
        Remove,
        VerifyRemoved,
        Done,
    };

    void Add(Scene *scene)
    {
        // a material has one render proxy, so it belongs to one scene
        auto &material_manager = MaterialManager::Instance();
        auto material = material_manager.CreateMaterial<LambertianMaterial>({.name = SphereName});
        auto own_material = material_manager.CreateMaterial<LambertianMaterial>({.name = "NoFlushOwnSphere"});

        own_scene_ = std::make_unique<Scene>();

        for (uint32_t i = 0; i < SphereCount; i++)
        {
            const auto name = std::format("{}{}", SphereName, i);
            const uint32_t column = i % 8;
            const uint32_t row = i / 8;
            const Vector3 position(static_cast<float>(column) - 3.5f, static_cast<float>(row) - 3.5f, -20.f);

            auto [node, sphere] = MakeNodeWithComponent<SpherePrimitive>(scene, scene->GetRootNode(), name);
            node->SetTransform(position, Zeros, Ones * 0.2f);
            sphere->SetMaterial(material);
            nodes_.push_back(node.get());

            auto [own_node, own_sphere] =
                MakeNodeWithComponent<SpherePrimitive>(own_scene_.get(), own_scene_->GetRootNode(), name);
            own_node->SetTransform(position, Zeros, Ones * 0.2f);
            own_sphere->SetMaterial(own_material);
        }
    }

    void Remove(Scene *scene)
    {
        auto sentinel = TaskManager::RunInRenderThread([] {});

        for (auto *node : nodes_)
        {
            scene->GetRootNode()->RemoveChild(node);
        }
        nodes_.clear();

        own_scene_->Cleanup();

        // a render task queued in this frame runs once the frame's tasks are handed over, unless the main thread
        // waits for the render thread before
        if (ThreadManager::IsRenderThreadRunning())
        {
            Expect(!sentinel->IsReady(), "removing nodes and cleaning up a scene do not wait for the render thread");
        }
    }

    // call once the render thread ran the render commands queued so far
    void CheckRenderThread(Scene *scene, uint32_t sphere_count, const std::string &when)
    {
        pending_ = TaskManager::RunInRenderThread([this, scene_proxy = scene->GetRenderProxy(),
                                                   own_scene_proxy = own_scene_->GetRenderProxy(), sphere_count,
                                                   when]() {
            Expect(scene_proxy->GetPrimitives().size() == render_primitive_count_ + sphere_count,
                   "the render thread holds the attached spheres, " + when);
            Expect(own_scene_proxy->GetPrimitives().size() == sphere_count,
                   "the render thread holds the attached spheres of the second scene, " + when);
            Expect((FindPrimitiveProxy(*scene_proxy, std::format("{}0", SphereName)) != nullptr) == (sphere_count > 0),
                   "the render thread holds a sphere only while it is attached, " + when);
        });
    }

    Stage stage_ = Stage::WaitLoaded;

    std::shared_ptr<TaskFuture<>> pending_;

    size_t primitive_count_ = 0;

    // written and read on the render thread only
    size_t render_primitive_count_ = 0;

    std::unique_ptr<Scene> own_scene_;

    // owned by the scene, which dies before the test case
    std::vector<SceneNode *> nodes_;
};

static TestCaseRegistrar<SceneRemovalNoFlushTest> scene_removal_no_flush_test_registrar("scene_removal_no_flush");
} // namespace sparkle
