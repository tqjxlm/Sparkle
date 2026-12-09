#include "renderer/pass/TaaPass.h"

#include "rhi/RHI.h"

namespace sparkle
{
class TaaPixelShader : public RHIShaderInfo
{
    REGISTGER_SHADER(TaaPixelShader, RHIShaderStage::Pixel, "shaders/screen/taa.ps.slang")

    BEGIN_SHADER_RESOURCE_TABLE(RHIShaderResourceTable)

    USE_SHADER_RESOURCE(ubo, RHIShaderResourceReflection::ResourceType::DynamicUniformBuffer)
    USE_SHADER_RESOURCE(scene_color, RHIShaderResourceReflection::ResourceType::Texture2D)
    USE_SHADER_RESOURCE(depth_copy, RHIShaderResourceReflection::ResourceType::Texture2D)
    USE_SHADER_RESOURCE(velocity, RHIShaderResourceReflection::ResourceType::Texture2D)
    USE_SHADER_RESOURCE(history, RHIShaderResourceReflection::ResourceType::Texture2D)
    USE_SHADER_RESOURCE(history_sampler, RHIShaderResourceReflection::ResourceType::Sampler)

    END_SHADER_RESOURCE_TABLE

    struct UniformBufferData
    {
        Vector2 jitter;
        uint32_t history_valid;
    };
};

void TaaPass::SetupPixelShader()
{
    pixel_shader_ = rhi_->CreateShader<TaaPixelShader>();
    pipeline_state_->SetShader<RHIShaderStage::Pixel>(pixel_shader_);
}

void TaaPass::BindPixelShaderResources()
{
    ps_ub_ = rhi_->CreateBuffer({.size = sizeof(TaaPixelShader::UniformBufferData),
                                 .usages = RHIBuffer::BufferUsage::UniformBuffer,
                                 .mem_properties = RHIMemoryProperty::None,
                                 .is_dynamic = true},
                                "TaaUBO");

    pipeline_state_->GetShaderResource<TaaPixelShader>()->ubo().BindResource(ps_ub_);
}

RGTexture TaaPass::AddTo(RenderGraph &graph, RGTexture scene_color, RGTexture depth_copy, RGTexture velocity,
                         const Vector2 &jitter) const
{
    const auto history = graph.History("TaaHistory", HistoryDesc,
                                       RHIImage::ImageUsage::ColorAttachment | RHIImage::ImageUsage::Texture |
                                           RHIImage::ImageUsage::InputAttachment);

    const TaaPixelShader::UniformBufferData ubo{.jitter = jitter, .history_valid = history.valid ? 1u : 0u};
    ps_ub_->Upload(rhi_, &ubo);

    graph.AddRasterPass(name_, [this, scene_color, depth_copy, velocity, history](RGBuilder &builder) {
        using Table = TaaPixelShader::ResourceTable;
        builder.Sampled(scene_color, &Table::scene_color);
        builder.Sampled(depth_copy, &Table::depth_copy);
        builder.Sampled(velocity, &Table::velocity);
        builder.Sampled(history.previous, &Table::history, &Table::history_sampler, BilinearSampler);
        builder.ColorWrite(history.current, ColorSlot::SceneColor);
        builder.FullyOverwrites();
        return [this](RGRasterContext &context) { context.DrawMesh(pipeline_state_, draw_args_); };
    });
    return history.current;
}
} // namespace sparkle
