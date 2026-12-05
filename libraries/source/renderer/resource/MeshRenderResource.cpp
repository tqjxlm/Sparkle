#include "renderer/resource/MeshRenderResource.h"

#include "core/Profiler.h"
#include "core/math/BVH.h"
#include "core/math/Intersection.h"
#include "core/math/Ray.h"
#include "core/math/Utilities.h"
#include "io/Mesh.h"
#include "renderer/RenderConfig.h"
#include "renderer/proxy/MeshRenderProxy.h"
#include "rhi/RHI.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#include <bvh/v2/default_builder.h>
#include <bvh/v2/executor.h>
#include <bvh/v2/stack.h>
#include <bvh/v2/thread_pool.h>
#pragma GCC diagnostic pop

#include <map>

namespace sparkle
{
class BLAS
{
public:
    explicit BLAS(const Mesh *raw_mesh) : mesh_(raw_mesh)
    {
    }

    void Build()
    {
        using Vec3 = bvh::v2::Vec<Scalar, 3>;
        using BBox = bvh::v2::BBox<Scalar, 3>;
        bvh::v2::ThreadPool thread_pool;
        bvh::v2::ParallelExecutor executor(thread_pool);

        auto num_triangles = static_cast<uint32_t>(mesh_->indices.size()) / 3;
        triangles_.resize(num_triangles);

        std::vector<BBox> bboxes(num_triangles);
        std::vector<Vec3> centers(num_triangles);
        executor.for_each(0, num_triangles, [&](uint32_t begin, uint32_t end) {
            for (uint32_t i = begin; i < end; ++i)
            {
                Vector3 min;
                Vector3 max;
                mesh_->GetTriangleMinMax(i, min, max);

                bboxes[i] = BBox(ToBVHVec3(min), ToBVHVec3(max));
                centers[i] = ToBVHVec3((min + max) / 2);

                Vector3 v0;
                Vector3 v1;
                Vector3 v2;
                mesh_->GetTriangle(i, v0, v1, v2);

                triangles_[i].Set(v0, v1, v2);
            }
        });

        bvh::v2::DefaultBuilder<Node>::Config config;
        config.quality = bvh::v2::DefaultBuilder<Node>::Quality::High;
        bvh_ = bvh::v2::DefaultBuilder<Node>::build(thread_pool, bboxes, centers, config);
    }

    bool Intersect(const Ray &ray, const Transform &transform, IntersectionCandidate &candidate)
    {
        return IntersectInternal<false>(ray, transform, candidate);
    }

    bool IntersectAnyHit(const Ray &ray, const Transform &transform, IntersectionCandidate &candidate)
    {
        return IntersectInternal<true>(ray, transform, candidate);
    }

private:
    struct Triangle
    {
        void Set(const Vector3 &v0, const Vector3 &v1, const Vector3 &v2)
        {
            p0 = v0;
            e1 = v1 - v0;
            e2 = v2 - v0;
            n = e1.cross(e2);
        }

        Vector3 p0;
        Vector3 e1;
        Vector3 e2;
        Vector3 n;
    };

    template <bool AnyHit>
    bool IntersectInternal(const Ray &world_ray, const Transform &transform, IntersectionCandidate &candidate)
    {
        // all intersection tests are done in local space so we don't update mesh data when transform changes
        // the cost is higher intersection test cost
        auto inverse_transform = transform.GetInverse();
        auto local_ray = world_ray.TransformedBy(inverse_transform);

        static constexpr size_t InvalidId = std::numeric_limits<size_t>::max();
        static constexpr size_t StackSize = 32;
        static constexpr bool UseRobustTraversal = false;

        auto prim_id = InvalidId;

        bvh::v2::Ray<Scalar, 3> bvh_ray(ToBVHVec3(local_ray.Origin()), ToBVHVec3(local_ray.Direction()));

        bvh::v2::SmallStack<Bvh::Index, StackSize> stack;
        auto leaf_fn = [this, &world_ray, &local_ray, &prim_id, &candidate, &transform](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i)
            {
                if (IntersectTriangle<AnyHit>(world_ray, local_ray, transform, candidate,
                                              static_cast<uint32_t>(bvh_.prim_ids[i])))
                {
                    prim_id = i;
                }
            }
            return prim_id != InvalidId;
        };

        bvh_.intersect<AnyHit, UseRobustTraversal>(bvh_ray, bvh_.get_root().index, stack, leaf_fn);

        return prim_id != InvalidId;
    }

    template <bool AnyHit>
    bool IntersectTriangle(const Ray &world_ray, const Ray &local_ray, const Transform &transform,
                           IntersectionCandidate &candidate, uint32_t face_idx) const
    {
        // https://en.wikipedia.org/wiki/M%C3%B6ller%E2%80%93Trumbore_intersection_algorithm

        const Vector3 direction = local_ray.Direction();
        const Vector3 origin = local_ray.Origin();

        const auto &triangle = triangles_[face_idx];

        const Vector3 e1 = triangle.e1;
        const Vector3 e2 = triangle.e2;
        const Vector3 p0 = triangle.p0;

        const Vector3 h = direction.cross(e2);

        // a is the cosine between the ray and the triangle normal, scaled by the triangle's area and the length of the
        // local direction, which both shrink with the instance's scale. compare the cosine alone.
        auto a = e1.dot(h);
        if (a * a < Eps * Eps * triangle.n.squaredNorm() * direction.squaredNorm())
        {
            // This ray is parallel to this triangle
            return false;
        }

        const Vector3 s = origin - p0;
        auto f = 1.f / a;
        auto u = f * s.dot(h);
        if (u < 0.f || u > 1.f)
        {
            // outside of the triangle
            return false;
        }

        const Vector3 q = s.cross(e1);
        auto v = f * direction.dot(q);
        if (v < 0.f || u + v > 1.f)
        {
            // outside of the triangle
            return false;
        }

        auto t = f * e2.dot(q);
        if (t > Eps)
        {
            if constexpr (AnyHit)
            {
                // any way it must be a hit
                return true;
            }

            // check closest point in world space
            Vector3 world_p = transform.TransformPoint(local_ray.At(t));
            auto world_t = world_ray.InverseAt(world_p);

            if (world_t > 0 && candidate.IsCloserHit(world_t))
            {
                candidate.t = world_t;
                candidate.u = u;
                candidate.v = v;
                candidate.face_idx = face_idx;

                return true;
            }
        }

        return false;
    }

    const Mesh *mesh_;
    std::vector<Triangle> triangles_;
    Bvh bvh_;
};

using MeshRenderResourceKey = std::pair<const Mesh *, bool>;

// the resources alive, by mesh and ray tracing mode. a resource leaves when it is destroyed.
static std::map<MeshRenderResourceKey, std::weak_ptr<MeshRenderResource>> &GetCache()
{
    static std::map<MeshRenderResourceKey, std::weak_ptr<MeshRenderResource>> cache;
    return cache;
}

std::shared_ptr<MeshRenderResource> MeshRenderResource::Acquire(RHIContext *rhi, const RenderConfig &config,
                                                                const std::shared_ptr<const Mesh> &mesh)
{
    const bool ray_tracing = config.IsRayTracingMode();

    auto &cached = GetCache()[{mesh.get(), ray_tracing}];
    auto resource = cached.lock();
    if (!resource)
    {
        resource = std::make_shared<MeshRenderResource>(rhi, ray_tracing, mesh);
        cached = resource;
    }

    return resource;
}

MeshRenderResource::MeshRenderResource(RHIContext *rhi, bool ray_tracing, std::shared_ptr<const Mesh> mesh)
    : mesh_(std::move(mesh)), ray_tracing_(ray_tracing)
{
    PROFILE_SCOPE("MeshRenderResource::MeshRenderResource");

    const RHIBuffer::BufferUsage ray_tracing_usages =
        ray_tracing ? RHIBuffer::BufferUsage::StorageBuffer : RHIBuffer::BufferUsage::None;

    const RHIBuffer::BufferUsage blas_usages =
        ray_tracing ? (RHIBuffer::BufferUsage::DeviceAddress | RHIBuffer::BufferUsage::AccelerationStructureBuildInput)
                    : RHIBuffer::BufferUsage::None;

    vertex_buffer_ =
        rhi->CreateBuffer({.size = ARRAY_SIZE(mesh_->vertices),
                           .usages = RHIBuffer::BufferUsage::VertexBuffer | ray_tracing_usages | blas_usages,
                           .mem_properties = RHIMemoryProperty::HostVisible | RHIMemoryProperty::HostCoherent,
                           .is_dynamic = false},
                          "MeshVertexBuffer");
    index_buffer_ =
        rhi->CreateBuffer({.size = ARRAY_SIZE(mesh_->indices),
                           .usages = RHIBuffer::BufferUsage::IndexBuffer | ray_tracing_usages | blas_usages,
                           .mem_properties = RHIMemoryProperty::HostVisible | RHIMemoryProperty::HostCoherent,
                           .is_dynamic = false},
                          "MeshIndexBuffer");

    std::vector<MeshRenderProxy::VertexAttribute> attrib_buffer;
    attrib_buffer.reserve(mesh_->GetNumVertices());

    for (unsigned i = 0; i < mesh_->GetNumVertices(); i++)
    {
        attrib_buffer.emplace_back(
            MeshRenderProxy::VertexAttribute{.tangent = mesh_->tangents[i],
                                             .normal = mesh_->normals[i],
                                             .tex_coord = mesh_->uvs.empty() ? Vector2::Zero() : mesh_->uvs[i]});
    }

    vertex_attrib_buffer_ =
        rhi->CreateBuffer({.size = ARRAY_SIZE(attrib_buffer),
                           .usages = RHIBuffer::BufferUsage::VertexBuffer | ray_tracing_usages,
                           .mem_properties = RHIMemoryProperty::HostVisible | RHIMemoryProperty::HostCoherent,
                           .is_dynamic = false},
                          "MeshVertexAttribBuffer");

    vertex_buffer_->UploadImmediate(mesh_->vertices.data());
    index_buffer_->UploadImmediate(mesh_->indices.data());
    vertex_attrib_buffer_->UploadImmediate(attrib_buffer.data());

    if (ray_tracing)
    {
        blas_ = rhi->CreateBLAS(vertex_buffer_, index_buffer_, static_cast<uint32_t>(mesh_->GetNumFaces()),
                                mesh_->GetNumVertices(), "MeshBLAS");
    }
}

MeshRenderResource::~MeshRenderResource()
{
    GetCache().erase({mesh_.get(), ray_tracing_});
}

void MeshRenderResource::BuildBVH()
{
    if (bvh_)
    {
        return;
    }

    bvh_ = std::make_unique<BLAS>(mesh_.get());

    bvh_->Build();
}

bool MeshRenderResource::Intersect(const Ray &ray, const Transform &transform, IntersectionCandidate &candidate) const
{
    ASSERT(bvh_);
    return bvh_->Intersect(ray, transform, candidate);
}

bool MeshRenderResource::IntersectAnyHit(const Ray &ray, const Transform &transform,
                                         IntersectionCandidate &candidate) const
{
    ASSERT(bvh_);
    return bvh_->IntersectAnyHit(ray, transform, candidate);
}
} // namespace sparkle
