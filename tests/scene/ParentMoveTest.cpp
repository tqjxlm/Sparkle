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
#include <string>

namespace sparkle
{
// a sphere sits on a child node of a parent node, which attaches under an anchor node of the scene. the sphere's world
// bounds on the main thread and its render proxy's transform on the render thread must follow its ancestors: when the
// detached parent moves, when it attaches under the anchor, and when the anchor moves afterwards.
class ParentMoveTest : public TestCase
{
    static constexpr const char *ChildName = "ParentMoveChild";
    static constexpr float Tolerance = 1e-4f;

    inline static const Vector3 ChildOffset{0.f, 0.f, 1.f};
    inline static const Vector3 ParentPosition{-1.f, 1.f, 0.f};
    inline static const Vector3 AnchorPosition{-2.f, 2.f, 0.f};
    inline static const Vector3 MovedAnchorPosition{3.f, -3.f, 0.5f};

public:
    Result OnTick(AppFramework &app) override
    {
        if (render_check_ && !render_check_->IsReady())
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
            Attach(scene);
            ExpectSphereAt(AnchorPosition + ParentPosition + ChildOffset,
                           "the sphere follows the node it attaches under");
            stage_ = Stage::VerifyAttached;
            return Result::Pending;

        case Stage::VerifyAttached:
            // the render commands of the previous frame reach the render thread before this one
            CheckRenderProxy(scene, AnchorPosition + ParentPosition + ChildOffset,
                             "the sphere's render proxy starts where its ancestors put it");
            stage_ = Stage::Move;
            return Result::Pending;

        case Stage::Move:
            anchor_->SetTransform(MovedAnchorPosition);
            ExpectSphereAt(MovedAnchorPosition + ParentPosition + ChildOffset,
                           "the sphere follows its ancestor at once");
            stage_ = Stage::VerifyMoved;
            return Result::Pending;

        case Stage::VerifyMoved:
            ExpectSphereAt(MovedAnchorPosition + ParentPosition + ChildOffset,
                           "the sphere follows its ancestor after the frame");
            CheckRenderProxy(scene, MovedAnchorPosition + ParentPosition + ChildOffset,
                             "the sphere's render proxy follows its ancestor");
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
        Move,
        VerifyMoved,
        Done,
    };

    void Attach(Scene *scene)
    {
        auto anchor = std::make_shared<SceneNode>(scene, "ParentMoveAnchor");
        anchor->SetTransform(AnchorPosition);
        scene->GetRootNode()->AddChild(anchor);

        auto parent = std::make_shared<SceneNode>(scene, "ParentMoveParent");
        auto [child, sphere] = MakeNodeWithComponent<SpherePrimitive>(scene, parent.get(), ChildName);
        child->SetTransform(ChildOffset, Zeros, Ones * 0.5f);
        sphere->SetMaterial(MaterialManager::Instance().CreateMaterial<LambertianMaterial>({.name = ChildName}));
        sphere_ = sphere.get();

        ExpectSphereAt(ChildOffset, "a detached sphere follows its detached parent");

        parent->SetTransform(ParentPosition);
        ExpectSphereAt(ParentPosition + ChildOffset, "a detached sphere follows its detached parent as it moves");

        anchor->AddChild(parent);
        anchor_ = anchor.get();
    }

    void ExpectSphereAt(const Vector3 &position, const std::string &what)
    {
        Expect((sphere_->GetWorldBoundingBox().Center() - position).norm() < Tolerance, what);
    }

    void CheckRenderProxy(Scene *scene, const Vector3 &position, const std::string &what)
    {
        render_check_ = TaskManager::RunInRenderThread([this, scene_proxy = scene->GetRenderProxy(), position, what]() {
            const auto *proxy = FindPrimitiveProxy(*scene_proxy, ChildName);
            Expect(proxy != nullptr && (proxy->GetTransform().GetTranslation() - position).norm() < Tolerance, what);
        });
    }

    Stage stage_ = Stage::WaitLoaded;

    std::shared_ptr<TaskFuture<>> render_check_;

    // owned by the scene, which dies before the test case
    SceneNode *anchor_ = nullptr;
    SpherePrimitive *sphere_ = nullptr;
};

static TestCaseRegistrar<ParentMoveTest> parent_move_test_registrar("parent_move");
} // namespace sparkle
