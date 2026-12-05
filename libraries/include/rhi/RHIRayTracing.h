#pragma once

#include "rhi/RHIResource.h"

#include "core/math/Types.h"
#include "rhi/RHICommandContext.h"

#include <algorithm>
#include <unordered_set>

namespace sparkle
{
class RHIBuffer;

class RHIBLAS : public RHIResource
{
public:
    using RHIResource::RHIResource;

    // the geometry is in object space: the TLAS instances referencing it carry their transforms
    RHIBLAS(const RHIResourceRef<RHIBuffer> &vertex_buffer, const RHIResourceRef<RHIBuffer> &index_buffer,
            uint32_t num_primitive, uint32_t num_vertex, const std::string &name)
        : RHIResource(name), vertex_buffer_(vertex_buffer), index_buffer_(index_buffer), num_primitive_(num_primitive),
          num_vertex_(num_vertex)
    {
    }

    [[nodiscard]] bool IsDirty() const
    {
        return is_dirty_;
    }

protected:
    RHIResourceRef<RHIBuffer> vertex_buffer_;
    RHIResourceRef<RHIBuffer> index_buffer_;
    uint32_t num_primitive_;
    uint32_t num_vertex_;

    bool is_dirty_ = true;
};

// a top-level acceleration structure with one instance per primitive id: a BLAS, which instances may share, and the
// instance's object-to-world transform. Build and Update stage a change before the frame's passes record: they build
// dirty BLAS, write the instances and allocate the structure. RecordBuild then records the staged build or refit.
class RHITLAS : public RHIResource
{
public:
    using RHIResource::RHIResource;

    // stages a build over the BLAS set with SetBLAS
    virtual void Build() = 0;

    // stages a refit of the given instances, or a build when they changed structurally
    virtual void Update(const std::unordered_set<uint32_t> &instances_to_update) = 0;

    [[nodiscard]] bool HasStagedBuild() const
    {
        return staged_ != StagedBuild::None;
    }

    void RecordBuild(RHICommandContext &command_context)
    {
        ASSERT(HasStagedBuild());
        command_context.AssertOutsidePass("TLAS build");
        RecordBuildInternal(command_context, staged_ == StagedBuild::Build);
        staged_ = StagedBuild::None;
    }

    void SetBLAS(RHIBLAS *blas, unsigned primitive_id)
    {
        ResizeToFit(primitive_id);

        if (all_blas_[primitive_id] == blas)
        {
            return;
        }

        all_blas_[primitive_id] = blas;

        // BLAS change will surely invalidate TLAS, so a new id should be generated
        id_dirty_ = true;
    }

    // the next Build or Update writes the transform into the instance
    void SetTransform(const TransformMatrix &transform, unsigned primitive_id)
    {
        ResizeToFit(primitive_id);

        transforms_[primitive_id] = transform;
    }

    [[nodiscard]] bool HasInstances() const
    {
        return std::ranges::any_of(all_blas_, [](const auto *blas) { return blas != nullptr; });
    }

    // the accesses the next barrier on this resource must wait for
    [[nodiscard]] RHITrackedAccess &GetTracked()
    {
        return tracked_;
    }

protected:
    enum class StagedBuild : uint8_t
    {
        None,
        Refit,
        Build,
    };

    // a staged build covers a refit staged with it
    void Stage(StagedBuild build)
    {
        staged_ = std::max(staged_, build);
    }

    // records a build when `rebuild`, otherwise a refit
    virtual void RecordBuildInternal(RHICommandContext &command_context, bool rebuild) = 0;

    // the array may not be contiguous. do validate when iterating through it.
    std::vector<RHIBLAS *> all_blas_;

    // the transform of each instance of all_blas_
    std::vector<TransformMatrix> transforms_;

private:
    void ResizeToFit(unsigned primitive_id)
    {
        if (all_blas_.size() < primitive_id + 1)
        {
            all_blas_.resize(primitive_id + 1);
            transforms_.resize(primitive_id + 1, TransformMatrix::Identity());
        }
    }

    StagedBuild staged_ = StagedBuild::None;
    RHITrackedAccess tracked_;
};
} // namespace sparkle
