#include "renderer/pass/ReprojectionPass.h"

#include "rhi/RHI.h"

namespace sparkle
{
class ReprojectionPixelShader : public RHIShaderInfo
{
    REGISTGER_SHADER(ReprojectionPixelShader, RHIShaderStage::Pixel, "shaders/screen/reprojection.ps.slang")

    BEGIN_SHADER_RESOURCE_TABLE(RHIShaderResourceTable)

    USE_SHADER_RESOURCE(ubo, RHIShaderResourceReflection::ResourceType::DynamicUniformBuffer)
    USE_SHADER_RESOURCE(scene_color, RHIShaderResourceReflection::ResourceType::Texture2D)
    USE_SHADER_RESOURCE(velocity, RHIShaderResourceReflection::ResourceType::Texture2D)
    USE_SHADER_RESOURCE(history, RHIShaderResourceReflection::ResourceType::Texture2D)
    USE_SHADER_RESOURCE(history_sampler, RHIShaderResourceReflection::ResourceType::Sampler)

    END_SHADER_RESOURCE_TABLE

    struct UniformBufferData
    {
        uint32_t history_valid;
    };
};

void ReprojectionPass::SetupPixelShader()
{
    pixel_shader_ = rhi_->CreateShader<ReprojectionPixelShader>();
    pipeline_state_->SetShader<RHIShaderStage::Pixel>(pixel_shader_);
}

void ReprojectionPass::BindPixelShaderResources()
{
    ps_ub_ = rhi_->CreateBuffer({.size = sizeof(ReprojectionPixelShader::UniformBufferData),
                                 .usages = RHIBuffer::BufferUsage::UniformBuffer,
                                 .mem_properties = RHIMemoryProperty::None,
                                 .is_dynamic = true},
                                "ReprojectionUBO");

    pipeline_state_->GetShaderResource<ReprojectionPixelShader>()->ubo().BindResource(ps_ub_);
}

RGTexture ReprojectionPass::AddTo(RenderGraph &graph, RGTexture scene_color, RGTexture velocity) const
{
    const auto history = graph.History("ReprojectionHistory", HistoryDesc);
    const auto output = graph.CreateTexture("Reprojection", OutputDesc);

    const ReprojectionPixelShader::UniformBufferData ubo{.history_valid = history.valid ? 1u : 0u};
    ps_ub_->Upload(rhi_, &ubo);

    graph.AddRasterPass(name_, [this, scene_color, velocity, history, output](RGBuilder &builder) {
        using Table = ReprojectionPixelShader::ResourceTable;
        builder.Sampled(scene_color, &Table::scene_color);
        builder.Sampled(velocity, &Table::velocity);
        builder.Sampled(history.previous, &Table::history, &Table::history_sampler, BilinearSampler);
        builder.ColorWrite(output, ColorSlot::SceneColor);
        builder.ColorWrite(history.current, ColorSlot::History);
        builder.FullyOverwrites();
        return [this](RGRasterContext &context) { context.DrawMesh(pipeline_state_, draw_args_); };
    });
    return output;
}
} // namespace sparkle
