#pragma once

#include "rhi/RHIBuffer.h"
#include "rhi/RHIRayTracing.h"

#include <memory>

namespace sparkle
{
struct Mesh;
struct RenderConfig;
struct IntersectionCandidate;
class RHIContext;
class Ray;
class Transform;
class BLAS;

// the render resources of a mesh in object space, which every MeshRenderProxy of the mesh shares: the vertex, index and
// vertex attribute buffers, the BLAS in ray tracing mode and the cpu path tracer's BVH. the render thread caches one
// per mesh and ray tracing mode while a proxy holds it. the last holder releases it, and its RHI resources through
// deferred deletion.
class MeshRenderResource
{
public:
    // the cached resource of the mesh, created on first use
    static std::shared_ptr<MeshRenderResource> Acquire(RHIContext *rhi, const RenderConfig &config,
                                                       const std::shared_ptr<const Mesh> &mesh);

    MeshRenderResource(RHIContext *rhi, bool ray_tracing, std::shared_ptr<const Mesh> mesh);

    ~MeshRenderResource();

    [[nodiscard]] const RHIResourceRef<RHIBuffer> &GetVertexBuffer() const
    {
        return vertex_buffer_;
    }

    [[nodiscard]] const RHIResourceRef<RHIBuffer> &GetIndexBuffer() const
    {
        return index_buffer_;
    }

    [[nodiscard]] const RHIResourceRef<RHIBuffer> &GetVertexAttribBuffer() const
    {
        return vertex_attrib_buffer_;
    }

    // null outside ray tracing mode
    [[nodiscard]] const RHIResourceRef<RHIBLAS> &GetAccelerationStructure() const
    {
        return blas_;
    }

    // builds the cpu path tracer's BVH unless it exists
    void BuildBVH();

    // intersect the BVH with a world space ray, given the transform of the instance
    bool Intersect(const Ray &ray, const Transform &transform, IntersectionCandidate &candidate) const;

    bool IntersectAnyHit(const Ray &ray, const Transform &transform, IntersectionCandidate &candidate) const;

private:
    std::shared_ptr<const Mesh> mesh_;
    bool ray_tracing_;

    RHIResourceRef<RHIBuffer> vertex_buffer_;
    RHIResourceRef<RHIBuffer> index_buffer_;
    RHIResourceRef<RHIBuffer> vertex_attrib_buffer_;

    RHIResourceRef<RHIBLAS> blas_;

    std::unique_ptr<BLAS> bvh_;
};
} // namespace sparkle
