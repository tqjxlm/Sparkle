#include "application/AppFramework.h"
#include "application/RenderFramework.h"
#include "application/TestCase.h"
#include "core/math/Intersection.h"
#include "core/math/Ray.h"
#include "core/task/TaskManager.h"
#include "io/Mesh.h"
#include "renderer/proxy/PrimitiveRenderProxy.h"
#include "renderer/proxy/SceneRenderProxy.h"
#include "scene/Scene.h"
#include "scene/SceneNode.h"
#include "scene/component/Component.h"
#include "scene/component/primitive/MeshPrimitive.h"
#include "scene/material/LambertianMaterial.h"
#include "scene/material/MaterialManager.h"

#include <format>
#include <memory>
#include <string>

namespace sparkle
{
// attaches a triangle under a rotation and a non-uniform scale, then intersects it on the render thread with the cpu
// path tracer's BVH and checks the world normal and tangent. the triangle lies in the object plane x + z = 0 with
// vertex normal (1, 0, 1) and tangent (1, 0, -1), so after scaling x by 4 the surface normal is (1, 0, 4), where the
// matrix that moves points would give (4, 0, 1), and the tangent is (4, 0, -1), both rotated.
class IntersectionTransformTest : public TestCase
{
    // frames for the render thread to create the render proxy and rebuild the BVH
    static constexpr uint32_t SettleFrames = 10;

    // matches unit vectors up to fp32 rounding of the transform and its inverse
    static constexpr float Tolerance = 1e-4f;

    static constexpr float XScale = 4.f;

    // far from the packaged scene's geometry, so the ray sees only the triangle
    inline static const Vector3 Location{0.f, -80.f, 10.f};

    inline static const Rotation Orientation{Eigen::AngleAxis<Scalar>(utilities::ToRadian(90.f), Up)};

public:
    void OnEnforceConfigs() override
    {
        EnforceConfig("pipeline", std::string("cpu"));
    }

    Result OnTick(AppFramework &app) override
    {
        if (check_ && !check_->IsReady())
        {
            return Result::Pending;
        }

        switch (stage_)
        {
        case Stage::WaitLoaded:
            if (!app.GetRenderFramework()->IsSceneFullyLoaded())
            {
                return Result::Pending;
            }
            AddTriangle(app.GetScene());
            settle_until_frame_ = frame_ + SettleFrames;
            stage_ = Stage::Settle;
            return Result::Pending;

        case Stage::Settle:
            if (frame_ >= settle_until_frame_)
            {
                Check(app.GetScene());
                stage_ = Stage::Done;
            }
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
        Settle,
        Done,
    };

    static void AddTriangle(Scene *scene)
    {
        auto mesh = std::make_shared<Mesh>();
        mesh->vertices = {Vector3(-1.f, -1.f, 1.f), Vector3(1.f, -1.f, -1.f), Vector3(0.f, 1.f, 0.f)};
        mesh->normals.assign(3, Vector3(1.f, 0.f, 1.f).normalized());
        mesh->tangents.assign(3, utilities::ConcatVector(Vector3(1.f, 0.f, -1.f).normalized(), 1.f));
        mesh->indices = {0, 1, 2};
        mesh->center = Zeros;
        mesh->extent = Ones;

        auto material =
            MaterialManager::Instance().CreateMaterial<LambertianMaterial>({.name = "IntersectionTransform"});

        auto [node, primitive] =
            MakeNodeWithComponent<MeshPrimitive>(scene, scene->GetRootNode(), "IntersectionTransform", mesh);
        node->SetTransform(Location, Orientation, Vector3(XScale, 1.f, 1.f));
        primitive->SetMaterial(material);
    }

    void Check(Scene *scene)
    {
        check_ = TaskManager::RunInRenderThread([this, scene_proxy = scene->GetRenderProxy()] {
            // through the object origin, which the triangle contains, and not axis-aligned
            const Vector3 direction = Vector3(1.f, 1.f, -4.f).normalized();
            Ray ray;
            ray.Reset(Location - direction * 5.f, direction);

            Intersection intersection;
            scene_proxy->Intersect<false>(ray, intersection);

            if (!intersection.IsHit() || intersection.GetPrimitive()->GetName() != "IntersectionTransform")
            {
                Expect(false, "the ray hits the transformed triangle");
                return;
            }

            const Vector3 normal = intersection.GetNormal();
            const Vector3 tangent = intersection.GetTangent().normalized();
            const Vector3 expected_normal = Orientation * Vector3(1.f, 0.f, XScale).normalized();
            const Vector3 expected_tangent = Orientation * Vector3(XScale, 0.f, -1.f).normalized();

            Expect((normal - expected_normal).norm() < Tolerance,
                   std::format("the world normal {} is {}", utilities::VectorToString(normal),
                               utilities::VectorToString(expected_normal)));
            Expect((tangent - expected_tangent).norm() < Tolerance,
                   std::format("the world tangent {} is {}", utilities::VectorToString(tangent),
                               utilities::VectorToString(expected_tangent)));
        });
    }

    Stage stage_ = Stage::WaitLoaded;
    uint32_t settle_until_frame_ = 0;

    std::shared_ptr<TaskFuture<>> check_;
};

static TestCaseRegistrar<IntersectionTransformTest> intersection_transform_test_registrar("intersection_transform");
} // namespace sparkle
