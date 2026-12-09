#pragma once

#include "renderer/renderer/Renderer.h"

#include "renderer/denoiser/DenoiserConfig.h"
#include "renderer/denoiser/ProviderCache.h"

#include <utility>

namespace sparkle
{
class DepthPass;
class ImageBasedLighting;
class ReprojectionPass;
class SkyBoxPass;
class SkyRenderProxy;
class TaaPass;
class Upscaler;
struct LightingInputs;

// a renderer that rasterizes the scene: the IBL cook while a map cooks, a directional shadow map, the scene passes
// the derived renderer adds, and the sky box over the scene they leave, then the temporal anti-aliasing raster_aa
// selects, followed by the tone mapping post chain
class RasterRenderer : public Renderer
{
public:
    void InitRenderResources() final;

    // also waits for the history of the temporal anti-aliasing to converge
    [[nodiscard]] bool IsReadyForAutoScreenshot() const override;

    ~RasterRenderer() override;

protected:
    RasterRenderer(const RenderConfig &render_config, RHIContext *rhi_context, SceneRenderProxy *scene_render_proxy,
                   RGTexturePool &graph_texture_pool);

    static constexpr RGTextureDesc SceneDepthDesc{.format = PixelFormat::D32, .size_class = RGSizeClass::Scene};

    static constexpr RGTextureDesc SceneColorDesc{.format = PixelFormat::RGBAFloat16, .size_class = RGSizeClass::Scene};

    // the screen motion of each pixel's surface since the previous frame (motion.h.slang)
    static constexpr RGTextureDesc VelocityDesc{.format = PixelFormat::RGFloat16, .size_class = RGSizeClass::Scene};

    // the textures the scene passes leave the scene in, of SceneColorDesc, SceneDepthDesc and VelocityDesc
    struct SceneTextures
    {
        RGTexture color;
        RGTexture depth;
        // the device depth as R32Float (GBufferPass::DepthCopyDesc), valid at least while the scene passes write
        // Velocity
        RGTexture depth_copy;
        // invalid when the scene passes write no Velocity
        RGTexture velocity;
    };

    // the format of the Velocity the scene passes write, for a temporal pass or for render_graph_view.
    // PixelFormat::Count (an unused slot) when they write none
    [[nodiscard]] PixelFormat GetVelocityFormat() const;

    // a new Velocity transient when the scene passes write one, otherwise invalid
    [[nodiscard]] RGTexture CreateVelocity(RenderGraph &graph) const;

private:
    // frames a temporal anti-aliasing integrates after a reset before a screenshot shows it
    static constexpr uint32_t TemporalWarmupFrames = 32;

    // whether a temporal anti-aliasing integrates the jittered frames and their Velocity
    [[nodiscard]] bool NeedsTemporal() const;

    // whether the reprojection debug view replaces the frame
    [[nodiscard]] bool ShowsReprojection() const;

    // whether the scene passes write Velocity: for a temporal pass, the reprojection view or render_graph_view
    [[nodiscard]] bool NeedsVelocity() const;

    // creates the scene passes, writing Velocity in GetVelocityFormat()
    virtual void InitScenePasses() = 0;

    virtual void UpdateScenePasses() = 0;

    // adds the passes that draw the scene lit by `lighting`
    [[nodiscard]] virtual SceneTextures AddScenePasses(RenderGraph &graph, const LightingInputs &lighting) = 0;

    void Update() final;

    void OnResize() final;

    [[nodiscard]] Vector2 NextViewJitter() final;

    [[nodiscard]] RGTexture BuildGraph(RenderGraph &graph) final;

    void HandleSceneChanges();

    // creates the passes whose pipelines depend on GetVelocityFormat()
    void InitVelocityPasses();

    // the anti-aliasing that serves `requested` on this device, never Auto, and its upscaler, null for Off and Taa.
    // an unavailable upscaler falls back to Taa
    [[nodiscard]] std::pair<RenderConfig::RasterAa, Upscaler *> SelectTemporalAa(RenderConfig::RasterAa requested);

    // selects the frame's temporal anti-aliasing and passes it the frame
    void UpdateTemporalAa();

    [[nodiscard]] Upscaler *GetUpscaler(UpscalerProvider provider);

    // null without a directional light
    std::unique_ptr<DepthPass> directional_shadow_pass_;
    std::unique_ptr<SkyBoxPass> sky_box_pass_;

    ImageBasedLighting *ibl_ = nullptr;

    SkyRenderProxy *bound_sky_proxy_ = nullptr;

    bool ibl_cook_pending_ = false;

    // whether the scene passes write Velocity
    bool writes_velocity_ = false;

    uint32_t jitter_index_ = 0;

    // the frame's sample offset of the view (NextViewJitter)
    Vector2 view_jitter_ = Vector2::Zero();

    // the frame's temporal anti-aliasing, never Auto, and the upscaler serving Fsr and MetalFx
    RenderConfig::RasterAa temporal_aa_ = RenderConfig::RasterAa::Off;
    Upscaler *upscaler_ = nullptr;

    // frames since the temporal anti-aliasing restarted its history
    uint32_t temporal_frames_ = 0;

    ProviderCache<UpscalerProvider, Upscaler> upscalers_{"upscaler"};

    // created on first use
    std::unique_ptr<TaaPass> taa_pass_;
    std::unique_ptr<ReprojectionPass> reprojection_pass_;
};
} // namespace sparkle
