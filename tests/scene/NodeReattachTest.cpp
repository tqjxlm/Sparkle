#include "application/AppFramework.h"
#include "application/RenderFramework.h"
#include "application/TestCase.h"
#include "core/task/TaskManager.h"
#include "scene/FindPrimitiveProxy.h"
#include "scene/Scene.h"
#include "scene/SceneNode.h"
#include "scene/component/Component.h"
#include "scene/component/primitive/SpherePrimitive.h"
#include "scene/material/LambertianMaterial.h"
#include "scene/material/MaterialManager.h"

#include <memory>
#include <optional>
#include <string>
#include <tuple>

namespace sparkle
{
// attaches a sphere under one node, detaches it, attaches it again under another node, then detaches and destroys it.
// the scene registers the sphere and its material only while it is attached, and the render thread holds their render
// proxies only then, the second time at the new parent.
class NodeReattachTest : public TestCase
{
    static constexpr const char *SphereName = "ReattachSphere";
    static constexpr float Tolerance = 1e-4f;

    inline static const Vector3 FirstParentPosition{-3.f, 3.f, 0.f};
    inline static const Vector3 SecondParentPosition{3.f, -3.f, 0.f};
    inline static const Vector3 SphereOffset{0.f, 0.f, 1.f};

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
            Build(scene);
            first_parent_->AddChild(sphere_node_);
            ExpectAttached(scene, true, "after it attaches");
            pending_ = TaskManager::RunInRenderThread([] {});
            stage_ = Stage::VerifyAttached;
            return Result::Pending;

        case Stage::VerifyAttached:
            CheckRenderThread(scene, FirstParentPosition + SphereOffset, "after it attaches");
            stage_ = Stage::Detach;
            return Result::Pending;

        case Stage::Detach:
            first_parent_->RemoveChild(sphere_node_.get());
            ExpectAttached(scene, false, "after it detaches");
            pending_ = TaskManager::RunInRenderThread([] {});
            stage_ = Stage::VerifyDetached;
            return Result::Pending;

        case Stage::VerifyDetached:
            CheckRenderThread(scene, std::nullopt, "after it detaches");
            stage_ = Stage::Reattach;
            return Result::Pending;

        case Stage::Reattach:
            second_parent_->AddChild(sphere_node_);
            ExpectAttached(scene, true, "after it attaches again");
            Expect((sphere_->GetWorldBoundingBox().Center() - (SecondParentPosition + SphereOffset)).norm() < Tolerance,
                   "the sphere follows its new parent");
            pending_ = TaskManager::RunInRenderThread([] {});
            stage_ = Stage::VerifyReattached;
            return Result::Pending;

        case Stage::VerifyReattached:
            CheckRenderThread(scene, SecondParentPosition + SphereOffset, "after it attaches again");
            stage_ = Stage::Destroy;
            return Result::Pending;

        case Stage::Destroy:
            second_parent_->RemoveChild(sphere_node_.get());
            ExpectAttached(scene, false, "after it is destroyed");
            sphere_ = nullptr;
            sphere_node_.reset();
            pending_ = TaskManager::RunInRenderThread([] {});
            stage_ = Stage::VerifyDestroyed;
            return Result::Pending;

        case Stage::VerifyDestroyed:
            CheckRenderThread(scene, std::nullopt, "after it is destroyed");
            stage_ = Stage::Done;
            return Result::Pending;

        case Stage::Done:
            return HasFailed() ? Result::Fail : Result::Pass;

        default:
            return Result::Fail;
        }
    }

private:
    enum class Stage : uint8_t
    {
        WaitLoaded,
        VerifyAttached,
        Detach,
        VerifyDetached,
        Reattach,
        VerifyReattached,
        Destroy,
        VerifyDestroyed,
        Done,
    };

    void Build(Scene *scene)
    {
        primitive_count_ = scene->GetPrimitives().size();

        auto first_parent = std::make_shared<SceneNode>(scene, "ReattachFirstParent");
        first_parent->SetTransform(FirstParentPosition);
        scene->GetRootNode()->AddChild(first_parent);
        first_parent_ = first_parent.get();

        auto second_parent = std::make_shared<SceneNode>(scene, "ReattachSecondParent");
        second_parent->SetTransform(SecondParentPosition);
        scene->GetRootNode()->AddChild(second_parent);
        second_parent_ = second_parent.get();

        material_ = MaterialManager::Instance().CreateMaterial<LambertianMaterial>({.name = SphereName});

        std::shared_ptr<SpherePrimitive> sphere;
        std::tie(sphere_node_, sphere) = MakeNodeWithComponent<SpherePrimitive>(scene, nullptr, SphereName);
        sphere_node_->SetTransform(SphereOffset, Zeros, Ones * 0.5f);
        sphere->SetMaterial(material_);
        sphere_ = sphere.get();
    }

    void ExpectAttached(Scene *scene, bool attached, const std::string &when)
    {
        Expect(scene->GetPrimitives().size() == primitive_count_ + (attached ? 1u : 0u),
               "the scene registers the sphere only while it is attached, " + when);
        Expect(sphere_ == nullptr || scene->GetPrimitives().contains(sphere_) == attached,
               "the scene holds the sphere only while it is attached, " + when);
    }

    // call once the render thread ran the render commands queued so far
    void CheckRenderThread(Scene *scene, std::optional<Vector3> position, const std::string &when)
    {
        const auto *material_proxy = scene->GetMaterialRenderProxy(material_.get());
        Expect((material_proxy != nullptr) == position.has_value(),
               "the material has a render proxy only while the sphere is attached, " + when);

        pending_ = TaskManager::RunInRenderThread(
            [this, scene_proxy = scene->GetRenderProxy(), material_proxy, position, when]() {
                const auto *proxy = FindPrimitiveProxy(*scene_proxy, SphereName);
                Expect((proxy != nullptr) == position.has_value(),
                       "the render thread holds the sphere only while it is attached, " + when);
                if (proxy && position)
                {
                    Expect((proxy->GetTransform().GetTranslation() - *position).norm() < Tolerance,
                           "the sphere's render proxy is at its parent, " + when);
                    Expect(proxy->GetMaterialRenderProxy() == material_proxy,
                           "the sphere's render proxy has its material, " + when);
                }
            });
    }

    Stage stage_ = Stage::WaitLoaded;

    std::shared_ptr<TaskFuture<>> pending_;

    size_t primitive_count_ = 0;

    std::shared_ptr<Material> material_;

    // held by the test while detached; the parents are owned by the scene, which dies before the test case
    std::shared_ptr<SceneNode> sphere_node_;
    SpherePrimitive *sphere_ = nullptr;
    SceneNode *first_parent_ = nullptr;
    SceneNode *second_parent_ = nullptr;
};

static TestCaseRegistrar<NodeReattachTest> node_reattach_test_registrar("node_reattach");
} // namespace sparkle
