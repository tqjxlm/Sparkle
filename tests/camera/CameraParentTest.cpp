#include "application/AppFramework.h"
#include "application/RenderFramework.h"
#include "application/TestCase.h"
#include "core/math/Utilities.h"
#include "core/task/TaskManager.h"
#include "renderer/proxy/CameraRenderProxy.h"
#include "scene/Scene.h"
#include "scene/SceneNode.h"
#include "scene/component/Component.h"
#include "scene/component/camera/OrbitCameraComponent.h"

#include <cmath>
#include <memory>
#include <string>

namespace sparkle
{
// an orbit camera sits on a child node of a translated, rotated and scaled parent, like a camera under the root of a
// y-up USD stage in centimeters, and a reference camera at the same world pose directly under the scene root. their
// render proxies must see the same view once they attach, and again after both orbit to the same posture, and the
// orbits they derive from their poses must agree.
class CameraParentTest : public TestCase
{
    static constexpr float DirectionTolerance = 1e-4f;
    static constexpr float PositionTolerance = 1e-3f;
    static constexpr float AngleTolerance = 1e-2f;

    static constexpr float ParentScale = 2.f;

    inline static const Vector3 ParentPosition{5.f, -3.f, 2.f};
    inline static const Rotation ParentRotation{Eigen::AngleAxis<Scalar>(utilities::ToRadian(90.f), Right)};

    // the parented camera's pose relative to its parent, its rotation from parent to camera space
    inline static const Vector3 LocalPosition{1.f, 2.f, -4.f};
    inline static const Rotation LocalRotation{utilities::EulerRotationToRotationAxis({0.3f, 0.f, 0.8f})};

    // the orbit both cameras take later: center, radius, pitch and yaw
    inline static const Vector3 OrbitCenter{1.f, 1.f, 0.5f};
    static constexpr float OrbitRadius = 12.f;
    static constexpr float OrbitPitch = 20.f;
    static constexpr float OrbitYaw = -35.f;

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
            ExpectSameOrbit("the cameras derive the same orbit from their world poses");
            stage_ = Stage::VerifyAttached;
            return Result::Pending;

        case Stage::VerifyAttached:
            // the render commands of the previous frame reach the render thread before this one
            CheckSameView("the parented camera sees what a camera at its world pose under the root sees");
            stage_ = Stage::Orbit;
            return Result::Pending;

        case Stage::Orbit:
            parented_->Setup(OrbitCenter, OrbitRadius, OrbitPitch, OrbitYaw);
            reference_->Setup(OrbitCenter, OrbitRadius, OrbitPitch, OrbitYaw);
            stage_ = Stage::VerifyOrbit;
            return Result::Pending;

        case Stage::VerifyOrbit:
            CheckSameView("the parented camera orbits like a camera under the root");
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
        Orbit,
        VerifyOrbit,
        Done,
    };

    void Attach(Scene *scene)
    {
        auto parent = std::make_shared<SceneNode>(scene, "CameraParentParent");
        parent->SetTransform(ParentPosition, ParentRotation, Ones * ParentScale);

        auto [parented_node, parented] = MakeNodeWithComponent<OrbitCameraComponent>(
            scene, parent.get(), "CameraParentCamera", CameraComponent::Attribute{});
        // the node stores the inverse of the camera's orientation
        parented_node->SetTransform(LocalPosition, LocalRotation);
        parented_ = parented.get();

        // the parent moves the position with its whole transform and turns the orientation by its rotation
        const Vector3 world_position = ParentPosition + ParentRotation * Vector3(LocalPosition * ParentScale);
        const Rotation world_orientation = ParentRotation * LocalRotation.conjugate();

        auto [reference_node, reference] = MakeNodeWithComponent<OrbitCameraComponent>(
            scene, nullptr, "CameraParentReference", CameraComponent::Attribute{});
        reference_node->SetTransform(world_position, world_orientation.conjugate());
        reference_ = reference.get();

        scene->GetRootNode()->AddChild(parent);
        scene->GetRootNode()->AddChild(reference_node);
    }

    void ExpectSameOrbit(const std::string &what)
    {
        Expect((parented_->GetCenter() - reference_->GetCenter()).norm() < PositionTolerance &&
                   std::abs(parented_->GetRadius() - reference_->GetRadius()) < PositionTolerance &&
                   std::abs(parented_->GetPitch() - reference_->GetPitch()) < AngleTolerance &&
                   std::abs(parented_->GetYaw() - reference_->GetYaw()) < AngleTolerance,
               what);
    }

    void CheckSameView(const std::string &what)
    {
        render_check_ = TaskManager::RunInRenderThread(
            [this, parented = static_cast<CameraRenderProxy *>(parented_->GetRenderProxy()),
             reference = static_cast<CameraRenderProxy *>(reference_->GetRenderProxy()), what]() {
                const auto actual = parented->GetPosture();
                const auto expected = reference->GetPosture();
                Expect((actual.position - expected.position).norm() < PositionTolerance &&
                           (actual.front - expected.front).norm() < DirectionTolerance &&
                           (actual.up - expected.up).norm() < DirectionTolerance &&
                           (actual.right - expected.right).norm() < DirectionTolerance,
                       what);
            });
    }

    Stage stage_ = Stage::WaitLoaded;

    std::shared_ptr<TaskFuture<>> render_check_;

    // owned by the scene, which dies before the test case
    OrbitCameraComponent *parented_ = nullptr;
    OrbitCameraComponent *reference_ = nullptr;
};

static TestCaseRegistrar<CameraParentTest> camera_parent_test_registrar("camera_parent");
} // namespace sparkle
