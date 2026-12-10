#if FRAMEWORK_APPLE

#include "MetalPipelineState.h"

#include "MetalBuffer.h"
#include "MetalContext.h"
#include "MetalImage.h"
#include "MetalRayTracing.h"
#include "MetalResourceArray.h"

#include <algorithm>

namespace sparkle
{
using ResourceType = RHIShaderResourceReflection::ResourceType;

static MTLCompareFunction GetMetalCompareFunction(RHIPipelineState::DepthTestState test_op)
{
    switch (test_op)
    {
    case RHIPipelineState::DepthTestState::Always:
        return MTLCompareFunctionAlways;
    case RHIPipelineState::DepthTestState::Equal:
        return MTLCompareFunctionEqual;
    case RHIPipelineState::DepthTestState::NotEqual:
        return MTLCompareFunctionNotEqual;
    case RHIPipelineState::DepthTestState::Less:
        return MTLCompareFunctionLess;
    case RHIPipelineState::DepthTestState::LessEqual:
        return MTLCompareFunctionLessEqual;
    case RHIPipelineState::DepthTestState::Greater:
        return MTLCompareFunctionGreater;
    case RHIPipelineState::DepthTestState::GreaterEqual:
        return MTLCompareFunctionGreaterEqual;
    default:
        UnImplemented(test_op);
        return MTLCompareFunctionNever;
    }
}

static MTLCullMode GetMetalCullMode(RHIPipelineState::FaceCullMode mode)
{
    switch (mode)
    {
    case RHIPipelineState::FaceCullMode::Front:
        return MTLCullModeFront;
    case RHIPipelineState::FaceCullMode::Back:
        return MTLCullModeBack;
    case RHIPipelineState::FaceCullMode::None:
        return MTLCullModeNone;
    default:
        UnImplemented(mode);
    }
}

static MTLVertexFormat GetMetalVertexFormat(RHIVertexFormat format)
{
    switch (format)
    {
    case RHIVertexFormat::R32G32B32A32Float:
        return MTLVertexFormatFloat4;
    case RHIVertexFormat::R32G32B32Float:
        return MTLVertexFormatFloat3;
    case RHIVertexFormat::R32G32Float:
        return MTLVertexFormatFloat2;
    case RHIVertexFormat::Count:
        UnImplemented(format);
    }
    return MTLVertexFormatInvalid;
}

static MTLBlendFactor GetMetalBlendFactor(RHIPipelineState::BlendFactor factor)
{
    switch (factor)
    {
    case RHIPipelineState::BlendFactor::Zero:
        return MTLBlendFactorZero;
    case RHIPipelineState::BlendFactor::One:
        return MTLBlendFactorOne;
    case RHIPipelineState::BlendFactor::SrcAlpha:
        return MTLBlendFactorSourceAlpha;
    case RHIPipelineState::BlendFactor::OneMinusSrcAlpha:
        return MTLBlendFactorOneMinusSourceAlpha;
    default:
        UnImplemented(factor);
        break;
    }
}

static MTLBlendOperation GetMetalBlendOp(RHIPipelineState::BlendOp op)
{
    switch (op)
    {
    case RHIPipelineState::BlendOp::Add:
        return MTLBlendOperationAdd;
    case RHIPipelineState::BlendOp::Min:
        return MTLBlendOperationMin;
    case RHIPipelineState::BlendOp::Max:
        return MTLBlendOperationMax;
    default:
        UnImplemented(op);
        break;
    }
}

// whether the binding takes an index in the buffer argument table, as the argument buffer of a bindless array does
static bool TakesBufferIndex(const RHIShaderResourceBinding &binding)
{
    switch (binding.GetType())
    {
    case ResourceType::UniformBuffer:
    case ResourceType::DynamicUniformBuffer:
    case ResourceType::StorageBuffer:
    case ResourceType::AccelerationStructure:
        return true;
    default:
        return binding.IsBindless();
    }
}

void MetalPipelineState::BindResources(id<MTLCommandEncoder> encoder, RHIShaderStage stage) const
{
    for (const auto *binding : active_bindings_[static_cast<size_t>(stage)])
    {
        auto *resource = binding->GetResource();
        const auto *reflection = binding->GetReflection();

        if (!resource)
        {
            Log(Error, "no resource bound to shader resource {}. did you forget to call BindResource?",
                reflection->name);
            DumpAndAbort();
        }

        if (binding->IsBindless())
        {
            RHICast<MetalResourceArray>(resource)->Bind(encoder, stage, reflection->binding);
            continue;
        }

        switch (binding->GetType())
        {
        case ResourceType::UniformBuffer:
        case ResourceType::DynamicUniformBuffer:
        case ResourceType::StorageBuffer:
            RHICast<MetalBuffer>(resource)->Bind(encoder, stage, reflection->binding);
            break;
        case ResourceType::Texture2D:
        case ResourceType::StorageImage2D:
            RHICast<MetalImageView>(resource)->Bind(encoder, stage, reflection->binding);
            break;
        case ResourceType::Sampler:
            RHICast<MetalSampler>(resource)->Bind(encoder, stage, reflection->binding);
            break;
        case ResourceType::AccelerationStructure:
            RHICast<MetalTLAS>(resource)->Bind(encoder, stage, reflection->binding);
            break;
        default:
            UnImplemented(binding->GetType());
        }
    }
}

void MetalGraphicsPipeline::Bind(id<MTLRenderCommandEncoder> encoder, const RHIAttachmentSignature &signature)
{
    [encoder setRenderPipelineState:GetPipelineState(signature)];
    [encoder setCullMode:GetMetalCullMode(rasterization_state_.cull_mode)];
    [encoder setDepthStencilState:signature.depth_unused ? unused_depth_stencil_state_ : depth_stencil_state_];

    auto vertex_buffer_index = first_vertex_buffer_index_;
    for (auto &vertex_buffer : vertex_buffers_)
    {
        auto buffer = (RHICast<MetalBuffer>(vertex_buffer))->GetResource();
        [encoder setVertexBuffer:buffer offset:0 atIndex:vertex_buffer_index++];
    }

    BindResources(encoder, RHIShaderStage::Vertex);
    BindResources(encoder, RHIShaderStage::Pixel);
}

void MetalGraphicsPipeline::CreatePipelineState()
{
    ASSERT_F(attachment_signature_, "Graphics pipeline {} needs an attachment signature before Compile", GetName());

    for (const auto *binding : active_bindings_[static_cast<size_t>(RHIShaderStage::Vertex)])
    {
        if (TakesBufferIndex(*binding))
        {
            first_vertex_buffer_index_ = std::max(first_vertex_buffer_index_, binding->GetReflection()->binding + 1);
        }
    }

    // compiles for the declared attachment signature up front
    GetPipelineState(*attachment_signature_);
}

id<MTLRenderPipelineState> MetalGraphicsPipeline::GetPipelineState(const RHIAttachmentSignature &signature)
{
    const auto found = std::ranges::find(pipeline_states_, signature, &decltype(pipeline_states_)::value_type::first);
    if (found != pipeline_states_.end())
    {
        return found->second;
    }

    NSError *error;
    id<MTLRenderPipelineState> pipeline_state =
        [context->GetDevice() newRenderPipelineStateWithDescriptor:CreatePipelineDescriptor(signature) error:&error];

    ASSERT_F(pipeline_state, "Failed to create pipeline state {}. Error: {}", GetName(),
             [error.localizedDescription UTF8String]);

    return pipeline_states_.emplace_back(signature, pipeline_state).second;
}

MTLRenderPipelineDescriptor *MetalGraphicsPipeline::CreatePipelineDescriptor(const RHIAttachmentSignature &signature)
{
    auto *vertex_shader = RHICast<MetalShader>(shaders_[static_cast<int>(RHIShaderStage::Vertex)]);
    auto *pixel_shader = RHICast<MetalShader>(shaders_[static_cast<int>(RHIShaderStage::Pixel)]);
    MTLRenderPipelineDescriptor *pipeline_state_descriptor = [[MTLRenderPipelineDescriptor alloc] init];
    pipeline_state_descriptor.label = [NSString stringWithUTF8String:GetName().c_str()];
    pipeline_state_descriptor.vertexFunction = vertex_shader->GetFunction();
    pipeline_state_descriptor.fragmentFunction = pixel_shader->GetFunction();

    pipeline_state_descriptor.vertexDescriptor = CreateVertexDescriptor(first_vertex_buffer_index_);

    for (auto i = 0u; i < MaxNumColorAttachments; ++i)
    {
        if (signature.color_formats[i] == PixelFormat::Count)
        {
            continue;
        }

        auto color_attachment = pipeline_state_descriptor.colorAttachments[i];
        color_attachment.pixelFormat = GetMetalPixelFormat(signature.color_formats[i]);
        if (signature.unwritten_color_slots & (1u << i))
        {
            color_attachment.writeMask = MTLColorWriteMaskNone;
        }
        if (blend_state_.enabled)
        {
            color_attachment.blendingEnabled = blend_state_.enabled;

            color_attachment.sourceRGBBlendFactor = GetMetalBlendFactor(blend_state_.color_factor_src);
            color_attachment.destinationRGBBlendFactor = GetMetalBlendFactor(blend_state_.color_factor_dst);
            color_attachment.rgbBlendOperation = GetMetalBlendOp(blend_state_.color_op);

            color_attachment.sourceAlphaBlendFactor = GetMetalBlendFactor(blend_state_.alpha_factor_src);
            color_attachment.destinationAlphaBlendFactor = GetMetalBlendFactor(blend_state_.alpha_factor_dst);
            color_attachment.alphaBlendOperation = GetMetalBlendOp(blend_state_.alpha_op);
        }
    }

    if (signature.depth_format != PixelFormat::Count)
    {
        pipeline_state_descriptor.depthAttachmentPixelFormat = GetMetalPixelFormat(signature.depth_format);
    }

    SetDebugInfo(pipeline_state_descriptor, GetName());

    return pipeline_state_descriptor;
}

MTLVertexDescriptor *MetalGraphicsPipeline::CreateVertexDescriptor(uint64_t buffer_index_offset)
{
    MTLVertexDescriptor *desc = [[MTLVertexDescriptor alloc] init];

    const auto &bindings = vertex_input_declaration_.GetBindings();
    for (auto binding_idx = 0u; binding_idx < bindings.size(); binding_idx++)
    {
        const auto &attribute_binding = bindings[binding_idx];
        desc.layouts[buffer_index_offset + binding_idx].stride = attribute_binding.stride;
    }

    const auto &attributes = vertex_input_declaration_.GetAttributes();
    for (auto location = 0u; location < attributes.size(); location++)
    {
        const auto &attribute = attributes[location];
        if (attribute.format == RHIVertexFormat::Count)
        {
            continue;
        }

        desc.attributes[location].bufferIndex = buffer_index_offset + attribute.binding;
        desc.attributes[location].format = GetMetalVertexFormat(attribute.format);
        desc.attributes[location].offset = attribute.offset;
    }

    return desc;
}

void MetalComputePipeline::CreatePipelineState()
{
    auto *compute_shader = RHICast<MetalShader>(shaders_[static_cast<int>(RHIShaderStage::Compute)]);

    MTLComputePipelineDescriptor *pipeline_state_descriptor = [[MTLComputePipelineDescriptor alloc] init];

    pipeline_state_descriptor.label = [NSString stringWithUTF8String:GetName().c_str()];

    pipeline_state_descriptor.computeFunction = compute_shader->GetFunction();

    SetDebugInfo(pipeline_state_descriptor, GetName());

    NSError *error;
    pipeline_state_ = [context->GetDevice() newComputePipelineStateWithDescriptor:pipeline_state_descriptor
                                                                          options:MTLPipelineOptionNone
                                                                       reflection:nil
                                                                            error:&error];

    ASSERT_F(pipeline_state_, "Failed to create pipeline state {}. Error: {}", GetName(),
             [error.localizedDescription UTF8String]);
}

void MetalGraphicsPipeline::CreateDepthStencilState()
{
    auto ds_descriptor = [[MTLDepthStencilDescriptor alloc] init];

    ds_descriptor.depthWriteEnabled = (BOOL)depth_state_.write_depth;
    ds_descriptor.depthCompareFunction = GetMetalCompareFunction(depth_state_.test_state);

    depth_stencil_state_ = [context->GetDevice() newDepthStencilStateWithDescriptor:ds_descriptor];

    // the default descriptor always passes and writes nothing
    unused_depth_stencil_state_ =
        [context->GetDevice() newDepthStencilStateWithDescriptor:[[MTLDepthStencilDescriptor alloc] init]];
}

void MetalPipelineState::LoadShaders()
{
    for (auto stage = 0u; stage < static_cast<unsigned>(RHIShaderStage::Count); stage++)
    {
        const auto &shader = shaders_[stage];
        if (!shader)
        {
            continue;
        }

        shader->Load();

        auto &resource_table = *resource_table_[stage];
        resource_table.Initialize(*shader);

        for (const auto *binding : resource_table.GetBindings())
        {
            if (binding->IsActive() && binding->GetType() != ResourceType::InputAttachment)
            {
                active_bindings_[stage].push_back(binding);
            }
        }
    }
}

void MetalGraphicsPipeline::CompileInternal()
{
    LoadShaders();

    CreatePipelineState();
    CreateDepthStencilState();
}

void MetalComputePipeline::CompileInternal()
{
    LoadShaders();

    CreatePipelineState();
}

void MetalComputePipeline::Bind(id<MTLComputeCommandEncoder> encoder)
{
    [encoder setComputePipelineState:pipeline_state_];

    BindResources(encoder, RHIShaderStage::Compute);
}
} // namespace sparkle

#endif
