#pragma once

#if FRAMEWORK_APPLE

#include "MetalRHIInternal.h"
#include "rhi/RHIRayTracing.h"

#include <unordered_map>

namespace sparkle
{
class MetalBLAS : public RHIBLAS
{
public:
    using RHIBLAS::RHIBLAS;

    void Build(id<MTLAccelerationStructureCommandEncoder> command_encoder, id<MTLBuffer> __strong &scratch_buffer);
    id<MTLAccelerationStructure> Compact(id<MTLAccelerationStructureCommandEncoder> command_encoder,
                                         NSUInteger compacted_size);

    [[nodiscard]] id<MTLAccelerationStructure> GetAccelerationStructure() const
    {
        return acceleration_structure_;
    }

private:
    id<MTLAccelerationStructure> acceleration_structure_;
};

class MetalTLAS : public RHITLAS
{
public:
    using RHITLAS::RHITLAS;

    [[nodiscard]] id<MTLAccelerationStructure> GetResource() const
    {
        return tlas_;
    }

    void Build() override;

    void Bind(id<MTLCommandEncoder> encoder, RHIShaderStage stage, unsigned binding_point) const;

    void Update(const std::unordered_set<uint32_t> &instances_to_update) override;

protected:
    void RecordBuildInternal(RHICommandContext &command_context, bool rebuild) override;

private:
    // describes the instances of blas_array_
    void UpdateDescriptor();

    RHIResourceRef<RHIBuffer> blas_descriptor_buffer_;
    MTLInstanceAccelerationStructureDescriptor *tlas_descriptor_;
    id<MTLAccelerationStructure> tlas_;
    // the distinct BLAS of the instances, at their blas_indices_
    NSMutableArray *blas_array_;
    std::unordered_map<const MetalBLAS *, uint32_t> blas_indices_;
    id<MTLBuffer> scratch_buffer_;
    std::vector<uint32_t> primitive_to_instance_;
};
} // namespace sparkle

#endif
