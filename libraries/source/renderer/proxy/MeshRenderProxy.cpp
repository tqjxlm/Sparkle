#include "renderer/proxy/MeshRenderProxy.h"

#include "core/Profiler.h"
#include "core/math/Intersection.h"
#include "core/math/Ray.h"
#include "core/math/Utilities.h"
#include "io/Mesh.h"
#include "renderer/proxy/MaterialRenderProxy.h"
#include "renderer/proxy/PrimitiveRenderProxy.h"
#include "rhi/RHI.h"

namespace sparkle
{
MeshRenderProxy::MeshRenderProxy(const std::shared_ptr<const Mesh> &raw_mesh, std::string_view name,
                                 const AABB &local_bound)
    : PrimitiveRenderProxy(name, local_bound), raw_mesh_(raw_mesh)
{
    ASSERT(raw_mesh_);

    is_mesh_ = true;
}

MeshRenderProxy::~MeshRenderProxy() = default;

void MeshRenderProxy::InitRenderResources(RHIContext *rhi, const RenderConfig &config)
{
    PROFILE_SCOPE("MeshRenderProxy::InitRenderResources");

    PrimitiveRenderProxy::InitRenderResources(rhi, config);

    mesh_resource_ = MeshRenderResource::Acquire(rhi, config, raw_mesh_);

    draw_args_.vertex_count = raw_mesh_->GetNumVertices();
    draw_args_.index_count = raw_mesh_->GetNumIndices();

    ubo_ = rhi->CreateBuffer({.size = sizeof(MeshUniform),
                              .usages = RHIBuffer::BufferUsage::UniformBuffer | RHIBuffer::BufferUsage::TransferDst,
                              .mem_properties = RHIMemoryProperty::DeviceLocal,
                              .is_dynamic = false},
                             "ModelUBO");

    // a new primitive starts without motion
    model_matrix_ = GetTransform().GetMatrix();
}

void MeshRenderProxy::Update(RHIContext *rhi, const CameraRenderProxy &camera, const RenderConfig &config)
{
    const bool moved = transform_dirty_;

    PrimitiveRenderProxy::Update(rhi, camera, config);

    // the first frame without movement stops the motion of the last one
    if (!moved && moving_)
    {
        UpdateMatrix(rhi);
    }
}

void MeshRenderProxy::UpdateMatrix(RHIContext *rhi)
{
    ASSERT(ubo_);

    MeshUniform ubo;

    auto matrix = GetTransform().GetMatrix();

    ubo.model_matrix = matrix;
    ubo.model_matrix_inv_transpose = ubo.model_matrix.inverse().transpose();
    ubo.prev_model_matrix = model_matrix_;
    ubo_->Upload(rhi, &ubo);

    moving_ = ubo.prev_model_matrix != ubo.model_matrix;
    model_matrix_ = ubo.model_matrix;
}

void MeshRenderProxy::BuildBVH()
{
    // a primitive added and removed within one frame has no render resources
    if (mesh_resource_)
    {
        mesh_resource_->BuildBVH();
    }
}

template <bool AnyHit> bool MeshRenderProxy::IntersectInternal(const Ray &ray, IntersectionCandidate &candidate) const
{
    if constexpr (AnyHit)
    {
        return mesh_resource_->IntersectAnyHit(ray, GetTransform(), candidate);
    }
    else
    {
        return mesh_resource_->Intersect(ray, GetTransform(), candidate);
    }
}

bool MeshRenderProxy::IntersectAnyHit(const Ray &ray, IntersectionCandidate &candidate) const
{
    return IntersectInternal<true>(ray, candidate);
}

bool MeshRenderProxy::Intersect(const Ray &ray, IntersectionCandidate &candidate) const
{
    return IntersectInternal<false>(ray, candidate);
}

void MeshRenderProxy::GetIntersection(const Ray &ray, const IntersectionCandidate &candidate,
                                      Intersection &intersection)
{
    Vector2 tex_coord = raw_mesh_->GetTexCoord(candidate.face_idx, candidate.u, candidate.v);
    Vector3 surface_normal =
        raw_mesh_->GetShadingNormal(candidate.face_idx, candidate.u, candidate.v, candidate.geometry_normal);
    Vector4 tangent = raw_mesh_->GetTangent(candidate.face_idx, candidate.u, candidate.v);

    [[likely]] if (material_proxy_->HasNormalTexture())
    {
        auto tangent_normal = material_proxy_->GetNormal(tex_coord);

        surface_normal =
            utilities::TangentSpaceToWorldSpace(tangent_normal, tangent.head<3>(), surface_normal, tangent.w());
    }

    const auto transform = GetTransform();
    Vector3 world_normal = transform.TransformNormal(surface_normal).normalized();
    Vector3 world_tangent = transform.TransformDirection(tangent.head<3>());
    intersection.Update(ray, this, candidate.t, world_normal, world_tangent, tex_coord);
}

void MeshRenderProxy::OnTransformDirty(RHIContext *rhi)
{
    PrimitiveRenderProxy::OnTransformDirty(rhi);

    UpdateMatrix(rhi);
}
} // namespace sparkle
