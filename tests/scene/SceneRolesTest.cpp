#include "application/AppFramework.h"
#include "application/RenderFramework.h"
#include "application/TestCase.h"
#include "core/task/TaskManager.h"
#include "renderer/proxy/CameraRenderProxy.h"
#include "renderer/proxy/DirectionalLightRenderProxy.h"
#include "renderer/proxy/SceneRenderProxy.h"
#include "renderer/proxy/SkyRenderProxy.h"
#include "scene/Scene.h"
#include "scene/SceneNode.h"
#include "scene/component/Component.h"
#include "scene/component/camera/OrbitCameraComponent.h"
#include "scene/component/light/DirectionalLight.h"
#include "scene/component/light/SkyLight.h"

#include <memory>
#include <string>

namespace sparkle
{
// a second camera, directional light and sky attach to the loaded scene, then the ones that take effect leave it:
// the last camera and sky to attach take effect, the first directional light keeps it, and the scene and its render
// proxy fall back to the ones left. without any camera the scene renders nothing, until a camera attaches again.
class SceneRolesTest : public TestCase
{
    static constexpr uint32_t CameraLessFrames = 10;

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
            AddSecondRoles(scene);
            stage_ = Stage::VerifyAdded;
            return Result::Pending;

        case Stage::VerifyAdded:
            CheckRenderRoles(scene, "after a second of each attached");
            stage_ = Stage::RemoveActive;
            return Result::Pending;

        case Stage::RemoveActive:
            RemoveActiveRoles(scene);
            stage_ = Stage::VerifyFallback;
            return Result::Pending;

        case Stage::VerifyFallback:
            CheckRenderRoles(scene, "after the active ones left");
            stage_ = Stage::RemoveCameras;
            return Result::Pending;

        case Stage::RemoveCameras:
            while (auto *camera = scene->GetMainCamera())
            {
                RemoveNode(camera->GetNode());
                if (scene->GetMainCamera() == camera)
                {
                    Expect(false, "a camera whose node is removed leaves the scene");
                    return Result::Fail;
                }
            }
            pending_ = TaskManager::RunInRenderThread([this, scene_proxy = scene->GetRenderProxy()]() {
                Expect(scene_proxy->GetCamera() == nullptr, "the render thread holds no camera once all left");
            });
            camera_less_until_frame_ = frame_ + CameraLessFrames;
            stage_ = Stage::RestoreCamera;
            return Result::Pending;

        case Stage::RestoreCamera:
            if (frame_ < camera_less_until_frame_)
            {
                return Result::Pending;
            }
            RestoreCamera(scene);
            stage_ = Stage::VerifyRestored;
            return Result::Pending;

        case Stage::VerifyRestored:
            CheckRenderRoles(scene, "after a camera attached again");
            // a frame renders through the restored camera
            screenshot_ = app.GetRenderFramework()->RequestTakeScreenshot("scene_roles");
            stage_ = Stage::Done;
            return Result::Pending;

        case Stage::Done:
            if (!screenshot_->IsCompleted())
            {
                return Result::Pending;
            }
            return HasFailed() ? Result::Fail : Result::Pass;

        default:
            return Result::Fail;
        }
    }

private:
    enum class Stage : uint8_t
    {
        WaitLoaded,
        VerifyAdded,
        RemoveActive,
        VerifyFallback,
        RemoveCameras,
        RestoreCamera,
        VerifyRestored,
        Done,
    };

    void AddSecondRoles(Scene *scene)
    {
        auto *loaded_camera = scene->GetMainCamera();
        auto *loaded_light = scene->GetDirectionalLight();
        auto *loaded_sky = scene->GetSkyLight();
        Expect(loaded_camera != nullptr && loaded_light != nullptr && loaded_sky != nullptr,
               "the loaded scene has a camera, a directional light and a sky");

        auto *root = scene->GetRootNode();
        auto [camera_node, camera] =
            MakeNodeWithComponent<OrbitCameraComponent>(scene, root, "RolesCamera", CameraComponent::Attribute{});
        camera->Setup(Zeros, 10.f, 0.f, 0.f);
        auto [light_node, light] = MakeNodeWithComponent<DirectionalLight>(scene, root, "RolesLight");
        auto [sky_node, sky] = MakeNodeWithComponent<SkyLight>(scene, root, "RolesSky");

        Expect(scene->GetMainCamera() == camera.get(), "the last camera to attach is main");
        Expect(scene->GetDirectionalLight() == loaded_light, "the first directional light keeps taking effect");
        Expect(scene->GetSkyLight() == sky.get(), "the last sky to attach takes effect");

        added_camera_ = camera.get();
        added_sky_ = sky.get();
        loaded_camera_ = loaded_camera;
        added_light_ = light.get();
        loaded_sky_ = loaded_sky;

        pending_ = TaskManager::RunInRenderThread([] {});
    }

    void RemoveActiveRoles(Scene *scene)
    {
        RemoveNode(added_camera_->GetNode());
        RemoveNode(scene->GetDirectionalLight()->GetNode());
        RemoveNode(added_sky_->GetNode());

        Expect(scene->GetMainCamera() == loaded_camera_, "the main camera falls back to the one attached before");
        Expect(scene->GetDirectionalLight() == added_light_, "the directional light falls back to the one left");
        Expect(scene->GetSkyLight() == loaded_sky_, "the sky falls back to the one attached before");

        pending_ = TaskManager::RunInRenderThread([] {});
    }

    void RestoreCamera(Scene *scene)
    {
        auto [node, camera] = MakeNodeWithComponent<OrbitCameraComponent>(
            scene, scene->GetRootNode(), "RolesRestoredCamera", CameraComponent::Attribute{});
        camera->Setup(Zeros, 10.f, 0.f, 0.f);
        Expect(scene->GetMainCamera() == camera.get(), "a camera attaching to a camera-less scene is main");

        pending_ = TaskManager::RunInRenderThread([] {});
    }

    // the scene's choice of each, which the render thread must hold once it ran the render commands queued so far
    void CheckRenderRoles(Scene *scene, const std::string &when)
    {
        const auto *camera = ProxyOf(scene->GetMainCamera());
        const auto *light = ProxyOf(scene->GetDirectionalLight());
        const auto *sky = ProxyOf(scene->GetSkyLight());
        pending_ =
            TaskManager::RunInRenderThread([this, scene_proxy = scene->GetRenderProxy(), camera, light, sky, when]() {
                Expect(camera != nullptr && scene_proxy->GetCamera() == camera,
                       "the render thread holds the main camera " + when);
                Expect(light != nullptr && scene_proxy->GetDirectionalLight() == light,
                       "the render thread holds the directional light " + when);
                Expect(sky != nullptr && scene_proxy->GetSkyLight() == sky, "the render thread holds the sky " + when);
            });
    }

    static const RenderProxy *ProxyOf(const RenderableComponent *component)
    {
        return component ? component->GetRenderProxy() : nullptr;
    }

    static void RemoveNode(SceneNode *node)
    {
        node->GetParent()->RemoveChild(node);
    }

    Stage stage_ = Stage::WaitLoaded;

    std::shared_ptr<TaskFuture<>> pending_;

    uint32_t camera_less_until_frame_ = 0;

    std::shared_ptr<ScreenshotRequest> screenshot_;

    // owned by the scene, which dies before the test case
    CameraComponent *loaded_camera_ = nullptr;
    CameraComponent *added_camera_ = nullptr;
    DirectionalLight *added_light_ = nullptr;
    SkyLight *loaded_sky_ = nullptr;
    SkyLight *added_sky_ = nullptr;
};

static TestCaseRegistrar<SceneRolesTest> scene_roles_test_registrar("scene_roles");
} // namespace sparkle
