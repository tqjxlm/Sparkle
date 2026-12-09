#include "application/AppFramework.h"
#include "application/RenderFramework.h"
#include "application/TestCase.h"
#include "core/Logger.h"
#include "core/task/TaskManager.h"
#include "renderer/proxy/CameraRenderProxy.h"
#include "renderer/proxy/SceneRenderProxy.h"
#include "scene/Scene.h"
#include "scene/SceneNode.h"
#include "scene/component/Component.h"
#include "scene/component/camera/OrbitCameraComponent.h"
#include "scene/component/primitive/SpherePrimitive.h"
#include "scene/material/LambertianMaterial.h"
#include "scene/material/MaterialManager.h"

#include <array>
#include <limits>

namespace sparkle
{
// screenshots the reprojection debug view twice, each with one source of motion, so that motion vectors that miss
// either fail: motion_reprojection_camera while the camera orbits over the static scene, then
// motion_reprojection_primitive while the camera rests and a sphere the test adds in front of the scene jumps between
// two positions every frame. The positions lie farther apart than the sphere is wide, so where the sphere is now it
// covered nothing the frame before, and only motion vectors that carry its own motion find it in the previous frame.
// The test logs the screen boxes of both positions. tests/rendering/motion_reprojection_test.py judges both images
class MotionReprojectionTest : public TestCase
{
public:
    // frames of motion before each screenshot, so the frame it shows and the one before both moved
    static constexpr uint32_t MotionFrames = 8;
    // degrees the camera orbits per frame
    static constexpr float YawStep = 0.5f;
    // frames the camera rests before its view-projection is read, so that the render thread has applied its last move
    static constexpr uint32_t SettleFrames = 3;
    // the sphere's distance from the camera along the view axis, relative to the orbit radius: in front of the scene
    static constexpr float SphereDistance = 0.4f;
    // the sphere's radius relative to its distance: about a seventh of the frame height across
    static constexpr float SphereSize = 0.07f;
    // the distance of each position from the view axis, in sphere radii: the positions lie 3.5 radii apart, so the
    // sphere at one never covers the other, and the screen boxes of its bounds at both overlap little if at all
    static constexpr float SphereOffset = 1.75f;
    // a lambertian surface shades the same at both positions, and its saturated color differs from the scene behind
    inline static const Vector3 SphereColor{0.8f, 0.1f, 0.05f};

    void OnEnforceConfigs() override
    {
        EnforceConfig("debug_mode", std::string("Reprojection"));
    }

    Result OnTick(AppFramework &app) override
    {
        auto *render_framework = app.GetRenderFramework();

        switch (stage_)
        {
        case Stage::WaitInitialRender:
            if (render_framework->IsReadyForAutoScreenshot())
            {
                camera_ = dynamic_cast<OrbitCameraComponent *>(app.GetScene()->GetMainCamera());
                if (!camera_)
                {
                    Log(Error, "{}: the scene needs an orbit camera", GetName());
                    return Result::Fail;
                }
                next_frame_ = frame_ + MotionFrames;
                stage_ = Stage::OrbitCamera;
            }
            break;

        case Stage::OrbitCamera:
            Orbit();
            if (frame_ >= next_frame_)
            {
                screenshot_ = render_framework->RequestTakeScreenshot("motion_reprojection_camera");
                stage_ = Stage::WaitCameraScreenshot;
            }
            break;

        case Stage::WaitCameraScreenshot:
            // the screenshot shows a later frame, which must move too
            Orbit();
            if (screenshot_->IsCompleted())
            {
                next_frame_ = frame_ + SettleFrames;
                stage_ = Stage::Settle;
            }
            break;

        case Stage::Settle:
            if (frame_ >= next_frame_)
            {
                AddSphere(*app.GetScene());
                view_projection_ =
                    TaskManager::RunInRenderThread([scene_proxy = app.GetScene()->GetRenderProxy()]() -> Mat4 {
                        return scene_proxy->GetCamera()->GetViewProjectionMatrix();
                    });
                stage_ = Stage::ReadViewProjection;
            }
            break;

        case Stage::ReadViewProjection:
            if (view_projection_->IsReady())
            {
                for (const auto &position : sphere_positions_)
                {
                    if (!LogScreenBox(view_projection_->Get(), position))
                    {
                        return Result::Fail;
                    }
                }
                next_frame_ = frame_ + MotionFrames;
                stage_ = Stage::MoveSphere;
            }
            break;

        case Stage::MoveSphere:
            JumpSphere();
            if (frame_ >= next_frame_)
            {
                screenshot_ = render_framework->RequestTakeScreenshot("motion_reprojection_primitive");
                stage_ = Stage::WaitSphereScreenshot;
            }
            break;

        case Stage::WaitSphereScreenshot:
            JumpSphere();
            if (screenshot_->IsCompleted())
            {
                return Result::Pass;
            }
            break;

        default:
            break;
        }

        return Result::Pending;
    }

private:
    void Orbit()
    {
        camera_->Setup(camera_->GetCenter(), camera_->GetRadius(), camera_->GetPitch(), camera_->GetYaw() + YawStep);
    }

    // adds the sphere on the view axis, between its two positions
    void AddSphere(Scene &scene)
    {
        const auto pose = camera_->GetWorldPose();
        const Vector3 forward = pose.GetRotation().conjugate() * Front;
        const Vector3 right = forward.cross(Up).normalized();

        const float distance = SphereDistance * camera_->GetRadius();
        sphere_radius_ = SphereSize * distance;
        const Vector3 center = pose.GetTranslation() + forward * distance;
        const Vector3 offset = right * (SphereOffset * sphere_radius_);
        sphere_positions_ = {center - offset, center + offset};

        auto [node, sphere] = MakeNodeWithComponent<SpherePrimitive>(&scene, scene.GetRootNode(), "MotionSphere");
        sphere->SetMaterial(MaterialManager::Instance().CreateMaterial<LambertianMaterial>(
            {.base_color = SphereColor, .name = "MotionSphere"}));
        sphere_ = node.get();
        sphere_->SetTransform(sphere_positions_[0], Zeros, Ones * sphere_radius_);
    }

    void JumpSphere()
    {
        sphere_at_second_ = !sphere_at_second_;
        sphere_->SetTransform(sphere_positions_[sphere_at_second_ ? 1 : 0], Zeros, Ones * sphere_radius_);
    }

    // logs the screen box, in [0, 1] with y down, of the bounds of the sphere at `center`
    [[nodiscard]] bool LogScreenBox(const Mat4 &view_projection, const Vector3 &center) const
    {
        Vector2 low = Vector2::Constant(std::numeric_limits<float>::max());
        Vector2 high = Vector2::Constant(std::numeric_limits<float>::lowest());
        for (uint32_t corner = 0; corner < 8; ++corner)
        {
            const Vector3 sign((corner & 1u) ? 1.f : -1.f, (corner & 2u) ? 1.f : -1.f, (corner & 4u) ? 1.f : -1.f);
            const Vector4 clip = view_projection * (center + sign * sphere_radius_).homogeneous();
            if (clip.w() <= 0.f)
            {
                Log(Error, "{}: the sphere lies behind the camera", GetName());
                return false;
            }
            // NDC y grows downwards like image y on every backend
            const Vector2 screen = clip.head<2>() / clip.w() * 0.5f + Vector2::Constant(0.5f);
            low = low.cwiseMin(screen);
            high = high.cwiseMax(screen);
        }
        Log(Info, "{}: sphere box {:.4f} {:.4f} {:.4f} {:.4f}", GetName(), low.x(), low.y(), high.x(), high.y());
        return true;
    }

    enum class Stage : uint8_t
    {
        WaitInitialRender,
        OrbitCamera,
        WaitCameraScreenshot,
        Settle,
        ReadViewProjection,
        MoveSphere,
        WaitSphereScreenshot,
    };

    Stage stage_ = Stage::WaitInitialRender;

    OrbitCameraComponent *camera_ = nullptr;
    // owned by the scene, which outlives the test case's ticks
    SceneNode *sphere_ = nullptr;

    std::array<Vector3, 2> sphere_positions_;
    float sphere_radius_ = 0.f;
    bool sphere_at_second_ = false;

    std::shared_ptr<ScreenshotRequest> screenshot_;
    std::shared_ptr<TaskFuture<Mat4>> view_projection_;

    uint32_t next_frame_ = 0;
};

static TestCaseRegistrar<MotionReprojectionTest> motion_reprojection_test_registrar("motion_reprojection");
} // namespace sparkle
