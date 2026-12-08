#include "renderer/pass/GBufferPass.h"

#include "../shader/MeshPassVertexShader.h"
#include "renderer/RenderConfig.h"
#include "renderer/pass/ColorSlot.h"
#include "renderer/proxy/CameraRenderProxy.h"
#include "renderer/proxy/MaterialRenderProxy.h"
#include "renderer/proxy/MeshRenderProxy.h"
#include "renderer/proxy/SceneRenderProxy.h"
#include "rhi/RHI.h"

namespace sparkle
{
class GBufferPassPixelShader : public RHIShaderInfo
{
    REGISTGER_SHADER(GBufferPassPixelShader, RHIShaderStage::Pixel, "shaders/standard/gbuffer_pass.ps.slang")

    BEGIN_SHADER_RESOURCE_TABLE(RHIShaderResourceTable)

    USE_SHADER_RESOURCE(mesh, RHIShaderResourceReflection::ResourceType::UniformBuffer)

    USE_SHADER_RESOURCE(material, RHIShaderResourceReflection::ResourceType::UniformBuffer)
    USE_SHADER_RESOURCE(base_color_texture, RHIShaderResourceReflection::ResourceType::Texture2D)
    USE_SHADER_RESOURCE(normal_texture, RHIShaderResourceReflection::ResourceType::Texture2D)
    USE_SHADER_RESOURCE(metallic_roughness_texture, RHIShaderResourceReflection::ResourceType::Texture2D)
    USE_SHADER_RESOURCE(emissive_texture, RHIShaderResourceReflection::ResourceType::Texture2D)
    USE_SHADER_RESOURCE(material_texture_sampler, RHIShaderResourceReflection::ResourceType::Sampler)

public:
    void BindResources(MeshRenderProxy *mesh_proxy, RHIContext *rhi)
    {
        auto *material_proxy = mesh_proxy->GetMaterialRenderProxy();

        ASSERT(material_proxy);
        ASSERT_F(material_proxy->GetUBO(), "{}", material_proxy->GetName());

        mesh().BindResource(mesh_proxy->GetUniformBuffer());
        material().BindResource(material_proxy->GetUBO());

        base_color_texture().BindResource(material_proxy->GetBaseColorTexture()->GetDefaultView(rhi));
        normal_texture().BindResource(material_proxy->GetNormalTexture()->GetDefaultView(rhi));
        metallic_roughness_texture().BindResource(material_proxy->GetMetallicRoughnessTexture()->GetDefaultView(rhi));
        emissive_texture().BindResource(material_proxy->GetEmissiveTexture()->GetDefaultView(rhi));

        material_texture_sampler().BindResource(rhi->GetSampler(MeshPass::MaterialTextureSampler));
    }

    END_SHADER_RESOURCE_TABLE
};

GBufferPass::GBufferPass(RHIContext *ctx, SceneRenderProxy *scene_proxy, PixelFormat depth_format,
                         PixelFormat velocity_format)
    : MeshPass(ctx, scene_proxy)
{
    signature_.color_formats[ColorSlot::GBufferPacked] = PackedDesc.format;
    signature_.color_formats[ColorSlot::DepthCopy] = DepthCopyDesc.format;
    signature_.color_formats[ColorSlot::Velocity] = velocity_format;
    signature_.depth_format = depth_format;
}

void GBufferPass::InitRenderResources(const RenderConfig &)
{
    const auto variant = GetVelocityVariant(signature_.color_formats[ColorSlot::Velocity]);
    vertex_shader_ = rhi_->CreateShader<StandardVertexShader>(variant);
    pixel_shader_ = rhi_->CreateShader<GBufferPassPixelShader>(variant);
}

void GBufferPass::SetupVertices(const RHIResourceRef<RHIPipelineState> &pso, MeshRenderProxy *mesh_proxy)
{
    pso->SetVertexBuffer(0, mesh_proxy->GetVertexBuffer());
    pso->SetVertexBuffer(1, mesh_proxy->GetVertexAttribBuffer());
    pso->SetIndexBuffer(mesh_proxy->GetIndexBuffer());

    auto &vertex_decl = pso->GetVertexInputDeclaration();
    vertex_decl.SetAttribute(0, 0, {RHIVertexFormat::R32G32B32Float, 0});
    vertex_decl.SetAttribute(1, 1,
                             {RHIVertexFormat::R32G32B32A32Float, offsetof(MeshRenderProxy::VertexAttribute, tangent)});
    vertex_decl.SetAttribute(
        2, 1, {RHIVertexFormat::R32G32B32Float, offsetof(MeshRenderProxy::VertexAttribute, normal), sizeof(Vector4)});
    vertex_decl.SetAttribute(
        3, 1, {RHIVertexFormat::R32G32Float, offsetof(MeshRenderProxy::VertexAttribute, tex_coord), sizeof(Vector4)});
}

void GBufferPass::SetupVertexShader(const RHIResourceRef<RHIPipelineState> &pso) const
{
    pso->SetShader<RHIShaderStage::Vertex>(vertex_shader_);
}

void GBufferPass::SetupPixelShader(const RHIResourceRef<RHIPipelineState> &pso) const
{
    pso->SetShader<RHIShaderStage::Pixel>(pixel_shader_);
}

void GBufferPass::BindShaderResources(const RHIResourceRef<RHIPipelineState> &pso, MeshRenderProxy *mesh_proxy) const
{
    auto *vs_resources = pso->GetShaderResource<StandardVertexShader>();
    vs_resources->mesh().BindResource(mesh_proxy->GetUniformBuffer());
    BindView(*pso, scene_proxy_->GetCamera()->GetViewBuffer().get());

    auto *ps_resources = pso->GetShaderResource<GBufferPassPixelShader>();
    ps_resources->BindResources(mesh_proxy, rhi_);
}

void GBufferPass::BindView(RHIPipelineState &pso, RHIBuffer *view_buffer) const
{
    pso.GetShaderResource<StandardVertexShader>()->view().BindResource(view_buffer);
}

void GBufferPass::HandleNewPrimitive(MeshRenderProxy *mesh_proxy, uint32_t primitive_id)
{
    ASSERT_F(pipeline_states_[primitive_id] == nullptr,
             "do not overwrite an existing primitive. remove or move it first!");

    pipeline_states_[primitive_id] =
        rhi_->CreatePipelineState(RHIPipelineState::PipelineType::Graphics, "GBufferPassMeshPipelineState");

    auto &pso = pipeline_states_[primitive_id];

    pso->SetAttachmentSignature(signature_);

    SetupVertexShader(pso);
    SetupPixelShader(pso);
    SetupVertices(pso, mesh_proxy);

    pso->Compile();

    BindShaderResources(pso, mesh_proxy);
}

void GBufferPass::HandleUpdatedPrimitive([[maybe_unused]] uint32_t primitive_id)
{
}

GBufferPass::Textures GBufferPass::AddTo(RenderGraph &graph, RGTexture scene_depth, RGTexture velocity) const
{
    ASSERT_EQUAL(velocity.IsValid(), signature_.color_formats[ColorSlot::Velocity] != PixelFormat::Count);

    const Textures gbuffer{.packed = graph.CreateTexture("GBufferPacked", PackedDesc),
                           .depth_copy = graph.CreateTexture("DepthCopy", DepthCopyDesc)};
    graph.AddRasterPass("GBuffer", [this, gbuffer, scene_depth, velocity](RGBuilder &builder) {
        builder.ColorWrite(gbuffer.packed, ColorSlot::GBufferPacked, Vector4(0.f, 0.f, 0.f, 1.f));
        builder.ColorWrite(gbuffer.depth_copy, ColorSlot::DepthCopy, Vector4(1.f, 0.f, 0.f, 0.f));
        if (velocity.IsValid())
        {
            builder.ColorWrite(velocity, ColorSlot::Velocity, Vector4::Zero());
        }
        builder.DepthWrite(scene_depth, 1.f);
        return [this](RGRasterContext &context) { DrawPrimitives(context); };
    });
    return gbuffer;
}
} // namespace sparkle
