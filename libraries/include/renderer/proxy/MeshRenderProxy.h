#pragma once

#include "renderer/proxy/PrimitiveRenderProxy.h"

#include "renderer/resource/MeshRenderResource.h"
#include "rhi/RHIPIpelineState.h"
#include "rhi/RHIRayTracing.h"

namespace sparkle
{
struct Mesh;

class MeshRenderProxy : public PrimitiveRenderProxy
{
public:
    struct alignas(16) VertexAttribute
    {
        Vector4 tangent;
        alignas(16) Vector3 normal;
        alignas(8) Vector2 tex_coord;
    };

    struct MeshUniform
    {
        Mat4 model_matrix;
        Mat4 model_matrix_inv_transpose;
        // the previous frame's model matrix, for motion vectors
        Mat4 prev_model_matrix;
    };

    explicit MeshRenderProxy(const std::shared_ptr<const Mesh> &raw_mesh, std::string_view name,
                             const AABB &local_bound);

    ~MeshRenderProxy() override;

    void Update(RHIContext *rhi, const CameraRenderProxy &camera, const RenderConfig &config) override;

    void InitRenderResources(RHIContext *rhi, const RenderConfig &config) override;

    void OnTransformDirty(RHIContext *rhi) override;

    [[nodiscard]] const Mesh &GetMesh() const
    {
        return *raw_mesh_;
    }

    // the resources this proxy shares with every proxy of its mesh, null until InitRenderResources
    [[nodiscard]] const std::shared_ptr<MeshRenderResource> &GetMeshRenderResource() const
    {
        return mesh_resource_;
    }

    [[nodiscard]] const RHIResourceRef<RHIBuffer> &GetVertexBuffer() const
    {
        return mesh_resource_->GetVertexBuffer();
    }

    [[nodiscard]] const RHIResourceRef<RHIBuffer> &GetIndexBuffer() const
    {
        return mesh_resource_->GetIndexBuffer();
    }

    [[nodiscard]] const RHIResourceRef<RHIBuffer> &GetVertexAttribBuffer() const
    {
        return mesh_resource_->GetVertexAttribBuffer();
    }

    [[nodiscard]] const RHIResourceRef<RHIBuffer> &GetUniformBuffer() const
    {
        return ubo_;
    }

    [[nodiscard]] const RHIResourceRef<RHIBLAS> &GetAccelerationStructure() const
    {
        return mesh_resource_->GetAccelerationStructure();
    }

    [[nodiscard]] const DrawArgs &GetDrawArgs() const
    {
        return draw_args_;
    }

    bool Intersect(const Ray &ray, IntersectionCandidate &candidate) const override;

    bool IntersectAnyHit(const Ray &ray, IntersectionCandidate &candidate) const override;

    void GetIntersection(const Ray &ray, const IntersectionCandidate &candidate, Intersection &intersection) override;

    template <bool AnyHit> bool IntersectInternal(const Ray &ray, IntersectionCandidate &candidate) const;

    template <bool AnyHit>
    bool IntersectTriangle(const Ray &ray, const Ray &local_ray, const Transform &inv_transform,
                           IntersectionCandidate &candidate, uint32_t face_idx) const;

    void BuildBVH() override;

protected:
    void UpdateMatrix(RHIContext *rhi);

private:
    std::shared_ptr<const Mesh> raw_mesh_;

    DrawArgs draw_args_;

    std::shared_ptr<MeshRenderResource> mesh_resource_;

    RHIResourceRef<RHIBuffer> ubo_;

    // the model matrix ubo_ holds as the current one
    Mat4 model_matrix_;

    // ubo_ holds a previous model matrix other than the current one
    bool moving_ = false;
};
} // namespace sparkle
