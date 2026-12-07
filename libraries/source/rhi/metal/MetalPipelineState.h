#pragma once

#if FRAMEWORK_APPLE

#include "MetalRHIInternal.h"

#include "MetalShader.h"

namespace sparkle
{

class MetalPipelineState : public RHIPipelineState
{
public:
    MetalPipelineState(PipelineType type, const std::string &name) : RHIPipelineState(type, name)
    {
    }

protected:
    // loads every stage's shader and resolves its resource table against the shader's manifest
    void LoadShaders();

    void BindResources(id<MTLCommandEncoder> encoder, RHIShaderStage stage) const;

    // per stage, the active bindings that bind a resource: all but framebuffer fetches. each binds at its manifest
    // binding, the index in its argument table
    std::array<std::vector<const RHIShaderResourceBinding *>, static_cast<size_t>(RHIShaderStage::Count)>
        active_bindings_;
};

class MetalGraphicsPipeline final : public MetalPipelineState
{
public:
    using MetalPipelineState::MetalPipelineState;

    void CompileInternal() override;

    void Bind(id<MTLRenderCommandEncoder> encoder, const RHIAttachmentSignature &signature);

private:
    void CreatePipelineState();

    // compiled on first use for each attachment signature
    id<MTLRenderPipelineState> GetPipelineState(const RHIAttachmentSignature &signature);

    MTLRenderPipelineDescriptor *CreatePipelineDescriptor(const RHIAttachmentSignature &signature);

    MTLVertexDescriptor *CreateVertexDescriptor(uint64_t buffer_index_offset);

    void CreateDepthStencilState();

    std::vector<std::pair<RHIAttachmentSignature, id<MTLRenderPipelineState>>> pipeline_states_;
    id<MTLDepthStencilState> depth_stencil_state_;
    id<MTLDepthStencilState> unused_depth_stencil_state_;

    // vertex buffers share the vertex stage's buffer argument table with its resources, so they take the indices after
    // the last one the vertex shader uses
    uint32_t first_vertex_buffer_index_ = 0;
};

class MetalComputePipeline final : public MetalPipelineState
{
public:
    using MetalPipelineState::MetalPipelineState;

    void CompileInternal() override;

    void Bind(id<MTLComputeCommandEncoder> encoder);

    void CreatePipelineState();

private:
    id<MTLComputePipelineState> pipeline_state_;
};

} // namespace sparkle

#endif
