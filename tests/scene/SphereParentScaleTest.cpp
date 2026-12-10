#include "application/AppFramework.h"
#include "application/RenderFramework.h"
#include "application/TestCase.h"
#include "core/math/Intersection.h"
#include "core/math/Ray.h"
#include "core/task/TaskManager.h"
#include "scene/FindPrimitiveProxy.h"
#include "scene/Scene.h"
#include "scene/SceneNode.h"
#include "scene/component/Component.h"
#include "scene/component/primitive/SpherePrimitive.h"
#include "scene/material/LambertianMaterial.h"
#include "scene/material/MaterialManager.h"

#include <cmath>
#include <memory>
#include <string>

namespace sparkle
{
// a sphere with a scale of its own sits on a child node of a scaled parent, then the parent's scale changes. the raster
// and gpu pipelines draw the unit sphere mesh under the world transform, so the sphere's world bounds and the radius
// the cpu path tracer intersects on its render proxy must both follow the parent's scale times the sphere's.
class SphereParentScaleTest : public TestCase
{
    static constexpr const char *SphereName = "SphereParentScaleSphere";
    static constexpr float Tolerance = 1e-4f;

    static constexpr float SphereScale = 0.5f;
    static constexpr float ParentScale = 3.f;
    static constexpr float ChangedParentScale = 2.f;

    // the distance from the sphere's center a test ray starts at
    static constexpr float RayDistance = 10.f;

    // far from the packaged scene's geometry
    inline static const Vector3 ParentPosition{0.f, -80.f, 10.f};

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
            ExpectWorldRadius(ParentScale * SphereScale, "the sphere's world bounds take the parent's scale");
            stage_ = Stage::VerifyAttached;
            return Result::Pending;

        case Stage::VerifyAttached:
            // the render commands of the previous frame reach the render thread before this one
            CheckRenderRadius(scene, ParentScale * SphereScale,
                              "the sphere's render proxy starts with the radius of its world scale");
            stage_ = Stage::Rescale;
            return Result::Pending;

        case Stage::Rescale:
            parent_->SetTransform(ParentPosition, Zeros, Ones * ChangedParentScale);
            ExpectWorldRadius(ChangedParentScale * SphereScale, "the sphere's world bounds follow the parent's scale");
            stage_ = Stage::VerifyRescaled;
            return Result::Pending;

        case Stage::VerifyRescaled:
            CheckRenderRadius(scene, ChangedParentScale * SphereScale,
                              "the sphere's render proxy follows the parent's scale");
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
        Rescale,
        VerifyRescaled,
        Done,
    };

    void Attach(Scene *scene)
    {
        auto parent = std::make_shared<SceneNode>(scene, "SphereParentScaleParent");
        parent->SetTransform(ParentPosition, Zeros, Ones * ParentScale);

        auto [child, sphere] = MakeNodeWithComponent<SpherePrimitive>(scene, parent.get(), SphereName);
        child->SetTransform(Zeros, Zeros, Ones * SphereScale);
        sphere->SetMaterial(MaterialManager::Instance().CreateMaterial<LambertianMaterial>({.name = SphereName}));
        sphere_ = sphere.get();

        scene->GetRootNode()->AddChild(parent);
        parent_ = parent.get();
    }

    void ExpectWorldRadius(float radius, const std::string &what)
    {
        Expect((sphere_->GetWorldBoundingBox().HalfSize() - Ones * radius).norm() < Tolerance, what);
    }

    void CheckRenderRadius(Scene *scene, float radius, const std::string &what)
    {
        render_check_ = TaskManager::RunInRenderThread([this, scene_proxy = scene->GetRenderProxy(), radius, what]() {
            const auto *proxy = FindPrimitiveProxy(*scene_proxy, SphereName);
            if (!proxy)
            {
                Expect(false, what);
                return;
            }

            // a ray toward the center from outside the sphere hits its surface at the distance minus the radius
            const Vector3 center = proxy->GetTransform().GetTranslation();
            Ray ray;
            ray.Reset(center + Right * RayDistance, -Right);

            IntersectionCandidate candidate;
            const bool hit = proxy->Intersect(ray, candidate);
            Expect(hit && std::abs(candidate.t - (RayDistance - radius)) < Tolerance, what);
        });
    }

    Stage stage_ = Stage::WaitLoaded;

    std::shared_ptr<TaskFuture<>> render_check_;

    // owned by the scene, which dies before the test case
    SceneNode *parent_ = nullptr;
    SpherePrimitive *sphere_ = nullptr;
};

static TestCaseRegistrar<SphereParentScaleTest> sphere_parent_scale_test_registrar("sphere_parent_scale");
} // namespace sparkle
