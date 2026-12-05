#if FRAMEWORK_APPLE

#include "MetalRayTracing.h"

#include "MetalBuffer.h"
#include "MetalContext.h"

#include <limits>

namespace sparkle
{
static constexpr uint32_t InvalidInstanceIndex = std::numeric_limits<uint32_t>::max();

static void ResizeScratchBuffer(id<MTLBuffer> __strong &scratch_buffer, NSUInteger required_size)
{
    if (!scratch_buffer || scratch_buffer.length < required_size)
    {
        scratch_buffer = [context->GetDevice() newBufferWithLength:required_size options:MTLResourceStorageModePrivate];
    }
}

static id<MTLAccelerationStructure> NewAccelerationStructureWithDescriptor(
    MTLAccelerationStructureDescriptor *descriptor, id<MTLAccelerationStructureCommandEncoder> command_encoder,
    id<MTLBuffer> __strong &scratch_buffer)
{
    auto device = context->GetDevice();

    // Query for the sizes needed to store and build the acceleration structure.
    MTLAccelerationStructureSizes accel_sizes = [device accelerationStructureSizesWithDescriptor:descriptor];

    // Allocate an acceleration structure large enough for this descriptor. This method
    // doesn't actually build the acceleration structure, but rather allocates memory.
    id<MTLAccelerationStructure> acceleration_structure =
        [device newAccelerationStructureWithSize:accel_sizes.accelerationStructureSize];

    ResizeScratchBuffer(scratch_buffer, accel_sizes.buildScratchBufferSize);

    // Schedule the actual acceleration structure build.
    [command_encoder buildAccelerationStructure:acceleration_structure
                                     descriptor:descriptor
                                  scratchBuffer:scratch_buffer
                            scratchBufferOffset:0];

    return acceleration_structure;
}

// an instance of the BLAS at blas_index of the instanced acceleration structures, placed by the transform
static void FillBLASDescriptor(const TransformMatrix &transform, uint32_t blas_index, uint32_t primitive_id,
                               MTLAccelerationStructureUserIDInstanceDescriptor &out_descriptor)
{
    out_descriptor = {};
    out_descriptor.accelerationStructureIndex = blas_index;
    out_descriptor.userID = primitive_id;

    // we do not support ray tracing pipeline yet, so no need to use function table
    out_descriptor.options = MTLAccelerationStructureInstanceOptionOpaque;

    out_descriptor.mask = 0xffffffff;

    // metal assumes that the bottom row is (0, 0, 0, 1)
    for (int column = 0; column < 4; column++)
    {
        for (int row = 0; row < 3; row++)
        {
            // need to transpose the matrix
            out_descriptor.transformationMatrix.columns[column][row] = transform(row, column);
        }
    }
}

void MetalBLAS::Build(id<MTLAccelerationStructureCommandEncoder> command_encoder,
                      id<MTLBuffer> __strong &scratch_buffer)
{
    MTLAccelerationStructureTriangleGeometryDescriptor *descriptor =
        [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];

    descriptor.indexBuffer = RHICast<MetalBuffer>(index_buffer_)->GetResource();
    descriptor.indexType = MTLIndexTypeUInt32;

    descriptor.vertexBuffer = RHICast<MetalBuffer>(vertex_buffer_)->GetResource();
    descriptor.vertexStride = sizeof(Vector3);
    descriptor.triangleCount = num_primitive_;

    // Assign each piece of geometry a consecutive slot in the intersection function table.
    // descriptor.intersectionFunctionTableOffset = instance_id_;

    // Create a primitive acceleration structure descriptor to contain the single piece
    // of acceleration structure geometry.
    MTLPrimitiveAccelerationStructureDescriptor *accel_descriptor =
        [MTLPrimitiveAccelerationStructureDescriptor descriptor];

    accel_descriptor.geometryDescriptors = @[ descriptor ];

    // Build the acceleration structure.
    acceleration_structure_ = NewAccelerationStructureWithDescriptor(accel_descriptor, command_encoder, scratch_buffer);

    SetDebugInfo(acceleration_structure_, GetName());

    id_dirty_ = true;
    is_dirty_ = false;
}

id<MTLAccelerationStructure> MetalBLAS::Compact(id<MTLAccelerationStructureCommandEncoder> command_encoder,
                                                NSUInteger compacted_size)
{
    auto source = acceleration_structure_;
    auto destination = [context->GetDevice() newAccelerationStructureWithSize:compacted_size];
    if (!destination)
    {
        return nil;
    }

    [command_encoder copyAndCompactAccelerationStructure:source toAccelerationStructure:destination];
    acceleration_structure_ = destination;
    id_dirty_ = true;

    SetDebugInfo(acceleration_structure_, GetName());

    return source;
}

void MetalTLAS::Build()
{
    std::vector<std::pair<uint32_t, MetalBLAS *>> instances;
    instances.reserve(all_blas_.size());
    // instances may share a BLAS, which the instanced acceleration structures list once
    std::vector<MetalBLAS *> distinct_blas;
    blas_indices_.clear();
    size_t dirty_blas_count = 0;
    for (auto primitive_id = 0u; primitive_id < all_blas_.size(); primitive_id++)
    {
        auto *blas = RHICast<MetalBLAS>(all_blas_[primitive_id]);

        if (blas)
        {
            instances.emplace_back(primitive_id, blas);
            if (blas_indices_.try_emplace(blas, static_cast<uint32_t>(distinct_blas.size())).second)
            {
                distinct_blas.push_back(blas);
                if (blas->IsDirty())
                {
                    dirty_blas_count++;
                }
            }
        }
    }

    const size_t instance_count = instances.size();
    if (instance_count == 0)
    {
        return;
    }

    primitive_to_instance_.assign(all_blas_.size(), InvalidInstanceIndex);

    // a buffer of instance descriptors. each descriptor places a BLAS with its own transformation matrix.
    blas_descriptor_buffer_ = context->GetRHI()->CreateBuffer(
        {
            .size = sizeof(MTLAccelerationStructureUserIDInstanceDescriptor) * instance_count,
            .usages = RHIBuffer::BufferUsage::StorageBuffer,
            .mem_properties = RHIMemoryProperty::HostVisible | RHIMemoryProperty::HostCoherent,
            .is_dynamic = false,
        },
        GetName() + "_BLAS_Descriptor_Buffer");

    auto *blas_descriptors =
        static_cast<MTLAccelerationStructureUserIDInstanceDescriptor *>(blas_descriptor_buffer_->Lock());

    auto *command_context = context->GetCommandContext();
    ASSERT_F(command_context, "TLAS {} builds outside a command buffer", GetName());
    command_context->AssertOutsidePass("BLAS build");
    auto command_buffer = command_context->GetCommandBuffer();

    id<MTLAccelerationStructureCommandEncoder> command_encoder = nil;
    id<MTLBuffer> compacted_size_buffer = nil;
    if (dirty_blas_count > 0)
    {
        command_encoder = [command_buffer accelerationStructureCommandEncoder];
        compacted_size_buffer = [context->GetDevice() newBufferWithLength:sizeof(uint64_t) * dirty_blas_count
                                                                  options:MTLResourceStorageModeShared];
        if (!compacted_size_buffer)
        {
            Log(Warn, "Metal BLAS compaction skipped: failed to allocate the compacted-size buffer");
        }
    }

    std::vector<MetalBLAS *> built_blas;
    built_blas.reserve(dirty_blas_count);
    for (auto *blas : distinct_blas)
    {
        if (blas->IsDirty())
        {
            blas->Build(command_encoder, scratch_buffer_);

            if (compacted_size_buffer)
            {
                const NSUInteger offset = built_blas.size() * sizeof(uint64_t);
                [command_encoder writeCompactedAccelerationStructureSize:blas->GetAccelerationStructure()
                                                                toBuffer:compacted_size_buffer
                                                                  offset:offset
                                                            sizeDataType:MTLDataTypeULong];
                built_blas.push_back(blas);
            }
        }
    }

    for (size_t instance_index = 0; instance_index < instance_count; instance_index++)
    {
        const auto [primitive_id, blas] = instances[instance_index];
        primitive_to_instance_[primitive_id] = static_cast<uint32_t>(instance_index);

        FillBLASDescriptor(transforms_[primitive_id], blas_indices_.at(blas), primitive_id,
                           blas_descriptors[instance_index]);
    }

    blas_descriptor_buffer_->UnLock();

    if (command_encoder)
    {
        [command_encoder endEncoding];
    }

    if (!built_blas.empty())
    {
        auto build_command_buffer = command_buffer;
        context->SubmitCommandBuffer();
        [build_command_buffer waitUntilCompleted];

        if (build_command_buffer.status != MTLCommandBufferStatusCompleted)
        {
            const char *error = build_command_buffer.error
                                    ? [build_command_buffer.error.localizedDescription UTF8String]
                                    : "unknown error";
            Log(Error, "Metal BLAS build failed: {}", error);
            DumpAndAbort();
        }

        context->BeginCommandBuffer();
        command_buffer = command_context->GetCommandBuffer();
        command_encoder = [command_buffer accelerationStructureCommandEncoder];

        const auto *compacted_sizes = static_cast<const uint64_t *>(compacted_size_buffer.contents);
        NSMutableArray *retained_sources = [[NSMutableArray alloc] initWithCapacity:built_blas.size()];
        uint64_t source_bytes = 0;
        uint64_t resident_bytes = 0;
        size_t compacted_count = 0;
        for (size_t i = 0; i < built_blas.size(); i++)
        {
            auto *blas = built_blas[i];
            const NSUInteger source_size = blas->GetAccelerationStructure().size;
            const uint64_t compacted_size = compacted_sizes[i];
            source_bytes += source_size;

            if (compacted_size > 0 && compacted_size < source_size)
            {
                if (auto source = blas->Compact(command_encoder, static_cast<NSUInteger>(compacted_size)))
                {
                    [retained_sources addObject:source];
                    resident_bytes += compacted_size;
                    compacted_count++;
                    continue;
                }
            }

            resident_bytes += source_size;
        }

        [command_encoder endEncoding];

        if (retained_sources.count > 0)
        {
            NSArray *sources = [retained_sources copy];
            [command_buffer addCompletedHandler:^(id<MTLCommandBuffer>) {
              (void)sources;
            }];
        }

        const double saved_percentage = source_bytes == 0 ? 0.0
                                                          : 100.0 * static_cast<double>(source_bytes - resident_bytes) /
                                                                static_cast<double>(source_bytes);
        Log(Info, "Metal BLAS compaction: {}/{} compacted, {} source bytes -> {} resident bytes ({:.1f}% saved)",
            compacted_count, built_blas.size(), source_bytes, resident_bytes, saved_percentage);
    }

    blas_array_ = [[NSMutableArray alloc] initWithCapacity:distinct_blas.size()];
    for (const auto *blas : distinct_blas)
    {
        [blas_array_ addObject:blas->GetAccelerationStructure()];
    }

    UpdateDescriptor();

    // the instance acceleration structure that contains all instances in the scene, built by RecordBuild
    auto device = context->GetDevice();
    MTLAccelerationStructureSizes accel_sizes = [device accelerationStructureSizesWithDescriptor:tlas_descriptor_];
    tlas_ = [device newAccelerationStructureWithSize:accel_sizes.accelerationStructureSize];
    ResizeScratchBuffer(scratch_buffer_, accel_sizes.buildScratchBufferSize);
    id_dirty_ = true;

    SetDebugInfo(tlas_, GetName());

    Stage(StagedBuild::Build);
}

void MetalTLAS::UpdateDescriptor()
{
    tlas_descriptor_ = [MTLInstanceAccelerationStructureDescriptor descriptor];

    tlas_descriptor_.instancedAccelerationStructures = blas_array_;
    tlas_descriptor_.instanceCount = blas_array_.count;
    tlas_descriptor_.instanceDescriptorBuffer = RHICast<MetalBuffer>(blas_descriptor_buffer_)->GetResource();
    tlas_descriptor_.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeUserID;
    tlas_descriptor_.usage = MTLAccelerationStructureUsageRefit;
}

void MetalTLAS::RecordBuildInternal(RHICommandContext &command_context, bool rebuild)
{
    id<MTLAccelerationStructureCommandEncoder> command_encoder =
        [static_cast<MetalCommandContext &>(command_context).GetCommandBuffer() accelerationStructureCommandEncoder];

    if (rebuild)
    {
        [command_encoder buildAccelerationStructure:tlas_
                                         descriptor:tlas_descriptor_
                                      scratchBuffer:scratch_buffer_
                                scratchBufferOffset:0];
    }
    else
    {
        [command_encoder refitAccelerationStructure:tlas_
                                         descriptor:tlas_descriptor_
                                        destination:tlas_
                                      scratchBuffer:scratch_buffer_
                                scratchBufferOffset:0];
    }

    [command_encoder endEncoding];
}

void MetalTLAS::Bind(id<MTLCommandEncoder> encoder, RHIShaderStage stage, unsigned binding_point) const
{
    auto render_encoder = (id<MTLRenderCommandEncoder>)encoder;
    auto compute_encoder = (id<MTLComputeCommandEncoder>)encoder;

    switch (stage)
    {
    case RHIShaderStage::Vertex:
        [render_encoder setVertexAccelerationStructure:GetResource() atBufferIndex:binding_point];
        break;
    case RHIShaderStage::Pixel:
        [render_encoder setFragmentAccelerationStructure:GetResource() atBufferIndex:binding_point];
        break;
    case RHIShaderStage::Compute:
        [compute_encoder setAccelerationStructure:GetResource() atBufferIndex:binding_point];
        break;
    default:
        UnImplemented(stage);
        break;
    }

    for (id<MTLAccelerationStructure> blas in blas_array_)
    {
        switch (stage)
        {
        case RHIShaderStage::Vertex:
            [render_encoder useResource:blas usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
            break;
        case RHIShaderStage::Pixel:
            [render_encoder useResource:blas usage:MTLResourceUsageRead stages:MTLRenderStageFragment];
            break;
        case RHIShaderStage::Compute:
            [compute_encoder useResource:blas usage:MTLResourceUsageRead];
            break;
        default:
            UnImplemented(stage);
            break;
        }
    }
}

void MetalTLAS::Update(const std::unordered_set<uint32_t> &instances_to_update)
{
    for (auto primitive_id : instances_to_update)
    {
        if (primitive_id >= all_blas_.size() || primitive_id >= primitive_to_instance_.size())
        {
            Build();
            return;
        }

        auto *blas = RHICast<MetalBLAS>(all_blas_[primitive_id]);
        const auto instance_index = primitive_to_instance_[primitive_id];
        if (!blas || instance_index == InvalidInstanceIndex || !blas_indices_.contains(blas) || blas->IsDirty())
        {
            Build();
            return;
        }
    }

    auto *blas_descriptors =
        static_cast<MTLAccelerationStructureUserIDInstanceDescriptor *>(blas_descriptor_buffer_->Lock());

    for (auto primitive_id : instances_to_update)
    {
        auto *blas = RHICast<MetalBLAS>(all_blas_[primitive_id]);
        const auto instance_index = primitive_to_instance_[primitive_id];

        FillBLASDescriptor(transforms_[primitive_id], blas_indices_.at(blas), primitive_id,
                           blas_descriptors[instance_index]);
    }

    blas_descriptor_buffer_->UnLock();

    MTLAccelerationStructureSizes accel_sizes =
        [context->GetDevice() accelerationStructureSizesWithDescriptor:tlas_descriptor_];
    ResizeScratchBuffer(scratch_buffer_, accel_sizes.refitScratchBufferSize);

    Stage(StagedBuild::Refit);
}
} // namespace sparkle

#endif
