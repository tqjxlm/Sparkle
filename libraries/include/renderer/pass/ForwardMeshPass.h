#pragma once

#include "renderer/pass/MeshPass.h"

namespace sparkle
{
class MeshRenderProxy;
class RenderGraph;
struct LightingInputs;
struct RGTexture;

class ForwardMeshPass : public MeshPass
{
public:
    // draws into a color attachment of `color_format` at ColorSlot::SceneColor and a depth attachment of
    // `depth_format`, and unless `velocity_format` is PixelFormat::Count, the screen motion into one of
    // `velocity_format` at ColorSlot::Velocity and the device depth into a depth copy at ColorSlot::DepthCopy
    ForwardMeshPass(RHIContext *ctx, SceneRenderProxy *scene_proxy, PixelFormat color_format, PixelFormat depth_format,
                    PixelFormat velocity_format);

    void InitRenderResources(const RenderConfig &config) override;

    void UpdateFrameData(const RenderConfig &config, SceneRenderProxy *scene) override;

    void HandleNewPrimitive(MeshRenderProxy *mesh_proxy, uint32_t primitive_id) override;

    void HandleUpdatedPrimitive(uint32_t primitive_id) override;

    // adds a Raster pass shading the scene, lit by `lighting`, into `scene_color` and `scene_depth`, and its motion
    // into `velocity`, valid when the pass writes Velocity; all cleared. returns the new DepthCopy (of
    // GBufferPass::DepthCopyDesc, cleared to the far plane) when the pass writes Velocity, otherwise invalid
    [[nodiscard]] RGTexture AddTo(RenderGraph &graph, const LightingInputs &lighting, RGTexture scene_color,
                                  RGTexture scene_depth, RGTexture velocity) const;

private:
    static void SetupVertices(const RHIResourceRef<RHIPipelineState> &pso, MeshRenderProxy *mesh_proxy);
    void SetupVertexShader(const RHIResourceRef<RHIPipelineState> &pso) const;
    void SetupPixelShader(const RHIResourceRef<RHIPipelineState> &pso) const;
    void BindPassResources(const RHIResourceRef<RHIPipelineState> &pso) const;

    void BindView(RHIPipelineState &pso, RHIBuffer *view_buffer) const override;

    RHIAttachmentSignature signature_;

    RHIResourceRef<RHIBuffer> uniform_buffer_;
};
} // namespace sparkle
