#include "application/AppFramework.h"
#include "application/RenderFramework.h"
#include "application/TestCase.h"
#include "core/task/TaskManager.h"
#include "io/Mesh.h"
#include "renderer/proxy/MeshRenderProxy.h"
#include "renderer/proxy/SceneRenderProxy.h"
#include "scene/Scene.h"
#include "scene/SceneNode.h"
#include "scene/component/Component.h"
#include "scene/component/primitive/MeshPrimitive.h"
#include "scene/material/LambertianMaterial.h"
#include "scene/material/MaterialManager.h"

#include <algorithm>
#include <format>
#include <memory>
#include <vector>

namespace sparkle
{
// attaches primitives that share one mesh, then checks on the render thread that their render proxies share one mesh
// render resource, BLAS included in ray tracing mode, that removing all but one primitive keeps it, and that removing
// the last releases it. the mesh is a copy of the unit sphere, so no primitive of the loaded scene shares it.
class MeshSharingTest : public TestCase
{
    static constexpr uint32_t PrimitiveCount = 16;

    // frames for the render thread to create the render resources, or to delete removed render proxies once the GPU
    // finished the frames that used them
    static constexpr uint32_t SettleFrames = 10;

public:
    Result OnTick(AppFramework &app) override
    {
        if (check_ && !check_->IsReady())
        {
            return Result::Pending;
        }

        auto *scene = app.GetScene();

        switch (stage_)
        {
        case Stage::WaitLoaded:
            if (!app.GetRenderFramework()->IsSceneFullyLoaded())
            {
                return Result::Pending;
            }
            AddPrimitives(scene);
            Settle(Stage::CheckShared);
            return Result::Pending;

        case Stage::CheckShared:
            Check(scene, PrimitiveCount, app.GetRenderConfig().IsRayTracingMode());
            stage_ = Stage::RemoveAllButOne;
            return Result::Pending;

        case Stage::RemoveAllButOne:
            while (nodes_.size() > 1)
            {
                scene->GetRootNode()->RemoveChild(nodes_.back());
                nodes_.pop_back();
            }
            Settle(Stage::CheckKept);
            return Result::Pending;

        case Stage::CheckKept:
            Check(scene, 1, app.GetRenderConfig().IsRayTracingMode());
            stage_ = Stage::RemoveLast;
            return Result::Pending;

        case Stage::RemoveLast:
            scene->GetRootNode()->RemoveChild(nodes_.back());
            nodes_.pop_back();
            Settle(Stage::CheckReleased);
            return Result::Pending;

        case Stage::CheckReleased:
            check_ = TaskManager::RunInRenderThread([this] {
                Expect(resource_.expired(), "removing the last primitive releases the mesh render resource");
            });
            stage_ = Stage::Done;
            return Result::Pending;

        case Stage::Done:
            return HasFailed() ? Result::Fail : Result::Pass;

        case Stage::Settle:
            if (frame_ >= settle_until_frame_)
            {
                stage_ = next_stage_;
            }
            return Result::Pending;

        default:
            return Result::Fail;
        }
    }

private:
    enum class Stage : uint8_t
    {
        WaitLoaded,
        CheckShared,
        RemoveAllButOne,
        CheckKept,
        RemoveLast,
        CheckReleased,
        Done,
        Settle,
    };

    void Settle(Stage next_stage)
    {
        stage_ = Stage::Settle;
        next_stage_ = next_stage;
        settle_until_frame_ = frame_ + SettleFrames;
    }

    void AddPrimitives(Scene *scene)
    {
        mesh_ = std::make_shared<Mesh>(*Mesh::GetUnitSphere());

        auto material = MaterialManager::Instance().CreateMaterial<LambertianMaterial>({.name = "MeshSharing"});

        for (uint32_t i = 0; i < PrimitiveCount; i++)
        {
            auto [node, primitive] = MakeNodeWithComponent<MeshPrimitive>(scene, scene->GetRootNode(),
                                                                          "MeshSharing" + std::to_string(i), mesh_);
            node->SetTransform(Vector3(static_cast<float>(i), -20.f, 0.5f), Zeros, Ones * 0.4f);
            primitive->SetMaterial(material);
            nodes_.push_back(node.get());
        }
    }

    // expects `count` render proxies of the mesh, all holding the mesh render resource the first check found
    void Check(Scene *scene, uint32_t count, bool ray_tracing)
    {
        check_ = TaskManager::RunInRenderThread([this, scene_proxy = scene->GetRenderProxy(), count, ray_tracing] {
            std::vector<const MeshRenderProxy *> proxies;
            for (auto *primitive : scene_proxy->GetPrimitives())
            {
                if (primitive->IsMesh() && &primitive->As<MeshRenderProxy>()->GetMesh() == mesh_.get())
                {
                    proxies.push_back(primitive->As<MeshRenderProxy>());
                }
            }

            Expect(proxies.size() == count, std::format("the scene has {} render proxies of the mesh", count));
            if (proxies.empty())
            {
                return;
            }

            const auto &resource = proxies.front()->GetMeshRenderResource();
            if (!resource)
            {
                Expect(false, "the render proxies have render resources");
                return;
            }

            if (resource_.expired())
            {
                resource_ = resource;
            }

            Expect(resource == resource_.lock(), "the mesh render resource outlives the removed render proxies");
            Expect(std::ranges::all_of(proxies,
                                       [&resource](const MeshRenderProxy *proxy) {
                                           return proxy->GetMeshRenderResource() == resource &&
                                                  proxy->GetVertexBuffer() == resource->GetVertexBuffer() &&
                                                  proxy->GetAccelerationStructure() ==
                                                      resource->GetAccelerationStructure();
                                       }),
                   "the render proxies of the mesh share one mesh render resource and one BLAS");
            Expect((resource->GetAccelerationStructure().get() != nullptr) == ray_tracing,
                   "the mesh render resource has a BLAS exactly in ray tracing mode");
        });
    }

    Stage stage_ = Stage::WaitLoaded;
    Stage next_stage_ = Stage::WaitLoaded;
    uint32_t settle_until_frame_ = 0;

    std::shared_ptr<Mesh> mesh_;

    // owned by the scene, which dies before the test case: a node the test case kept would outlive it
    std::vector<SceneNode *> nodes_;

    // written and read on the render thread only
    std::weak_ptr<MeshRenderResource> resource_;

    std::shared_ptr<TaskFuture<>> check_;
};

static TestCaseRegistrar<MeshSharingTest> mesh_sharing_test_registrar("mesh_sharing");
} // namespace sparkle
