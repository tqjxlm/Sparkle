#include "renderer/renderer/RasterRenderer.h"

#include "core/Logger.h"
#include "core/Profiler.h"
#include "renderer/denoiser/Reconstruction.h"
#include "renderer/graph/RenderGraph.h"
#include "renderer/pass/DepthPass.h"
#include "renderer/pass/LightingInputs.h"
#include "renderer/pass/ReprojectionPass.h"
#include "renderer/pass/SkyBoxPass.h"
#include "renderer/pass/TaaPass.h"
#include "renderer/pass/ToneMappingPass.h"
#include "renderer/proxy/CameraRenderProxy.h"
#include "renderer/proxy/DirectionalLightRenderProxy.h"
#include "renderer/proxy/SceneRenderProxy.h"
#include "renderer/proxy/SkyRenderProxy.h"
#include "renderer/resource/ImageBasedLighting.h"
#include "renderer/upscaler/Upscaler.h"
#include "renderer/upscaler/UpscalerFactory.h"
#include "rhi/RHI.h"

#include <algorithm>

namespace sparkle
{
namespace
{
constexpr const char *VelocityName = "Velocity";

// a cube map the sky box shows and the sampler it samples the map with
struct SkyBoxMap
{
    RHIResourceRef<RHIImage> image;
    RHISampler::SamplerAttribute sampler;
};

// the cube map the sky box shows in output mode `mode`: an IBL map once it is ready in the IBL map modes, otherwise
// `sky_map`
SkyBoxMap GetSkyBoxMap(RenderConfig::OutputImage mode, const ImageBasedLighting *ibl,
                       const RHIResourceRef<RHIImage> &sky_map)
{
    RHIResourceRef<RHIImage> ibl_map;
    if (ibl && mode == RenderConfig::OutputImage::IBLDiffuseMap)
    {
        ibl_map = ibl->GetDiffuseMap();
    }
    else if (ibl && mode == RenderConfig::OutputImage::IBLSpecularMap)
    {
        ibl_map = ibl->GetSpecularMap();
    }
    return ibl_map ? SkyBoxMap{.image = ibl_map, .sampler = ImageBasedLighting::MapSampler}
                   : SkyBoxMap{.image = sky_map, .sampler = SkyRenderProxy::SkyMapSampler};
}
} // namespace

RasterRenderer::RasterRenderer(const RenderConfig &render_config, RHIContext *rhi_context,
                               SceneRenderProxy *scene_render_proxy, RGTexturePool &graph_texture_pool)
    : Renderer(render_config, rhi_context, scene_render_proxy, graph_texture_pool)
{
}

RasterRenderer::~RasterRenderer() = default;

void RasterRenderer::InitRenderResources()
{
    scene_render_proxy_->InitRenderResources(rhi_, render_config_);

    InitPostChain(ToneMappingPass::ScreenFormat, PostChain::ScreenPass::ToneMapping);

    writes_velocity_ = NeedsVelocity();
    InitVelocityPasses();
}

void RasterRenderer::InitVelocityPasses()
{
    InitScenePasses();

    sky_box_pass_ = PipelinePass::Create<SkyBoxPass>(render_config_, rhi_, SceneColorDesc.format, SceneDepthDesc.format,
                                                     GetVelocityFormat());
}

PixelFormat RasterRenderer::GetVelocityFormat() const
{
    return writes_velocity_ ? VelocityDesc.format : PixelFormat::Count;
}

RGTexture RasterRenderer::CreateVelocity(RenderGraph &graph) const
{
    return writes_velocity_ ? graph.CreateTexture(VelocityName, VelocityDesc) : RGTexture{};
}

bool RasterRenderer::IsReadyForAutoScreenshot() const
{
    return Renderer::IsReadyForAutoScreenshot() &&
           (temporal_aa_ == RenderConfig::RasterAa::Off || temporal_frames_ >= TemporalWarmupFrames);
}

bool RasterRenderer::NeedsTemporal() const
{
    return render_config_.raster_aa != RenderConfig::RasterAa::Off && !ShowsReprojection();
}

bool RasterRenderer::ShowsReprojection() const
{
    return render_config_.debug_mode == RenderConfig::DebugMode::Reprojection;
}

bool RasterRenderer::NeedsVelocity() const
{
    return NeedsTemporal() || ShowsReprojection() || render_config_.render_graph_view == VelocityName;
}

Vector2 RasterRenderer::NextViewJitter()
{
    view_jitter_ =
        NeedsTemporal() ? ComputeJitter(jitter_index_++, resolution_.scene, resolution_.output) : Vector2::Zero();
    return view_jitter_;
}

void RasterRenderer::OnResize()
{
    upscalers_.Resize(resolution_.scene, resolution_.output);
    temporal_frames_ = 0;
}

Upscaler *RasterRenderer::GetUpscaler(UpscalerProvider provider)
{
    return upscalers_.Get(provider, [this](UpscalerProvider created) {
        return CreateUpscaler(created,
                              {
                                  .input_size = resolution_.scene,
                                  .output_size = resolution_.output,
                                  .output_format = SceneColorDesc.format,
                              },
                              rhi_);
    });
}

std::pair<RenderConfig::RasterAa, Upscaler *> RasterRenderer::SelectTemporalAa(RenderConfig::RasterAa requested)
{
    using Aa = RenderConfig::RasterAa;

    const auto upscale = [this](Aa aa, UpscalerProvider provider) {
        Upscaler *upscaler = GetUpscaler(provider);
        return std::pair{upscaler ? aa : Aa::Taa, upscaler};
    };

    switch (requested)
    {
    case Aa::Fsr:
        return upscale(Aa::Fsr, UpscalerProvider::Fsr);
    case Aa::MetalFx:
        return upscale(Aa::MetalFx, UpscalerProvider::MetalFx);
    case Aa::Auto: {
        // MetalFX exists only on Apple platforms
        const auto metal_fx = FRAMEWORK_APPLE ? upscale(Aa::MetalFx, UpscalerProvider::MetalFx)
                                              : std::pair<Aa, Upscaler *>{Aa::Taa, nullptr};
        // FSR gains least over TAA where it costs most: on mobile GPUs and software rasterizers
        const bool fsr_suits = !(PLATFORM_ANDROID || PLATFORM_IOS) && rhi_->HasPhysicalGpu();
        return metal_fx.second || !fsr_suits ? metal_fx : upscale(Aa::Fsr, UpscalerProvider::Fsr);
    }
    default:
        return {requested, nullptr};
    }
}

void RasterRenderer::UpdateTemporalAa()
{
    const auto requested = NeedsTemporal() ? render_config_.raster_aa : RenderConfig::RasterAa::Off;
    const auto [aa, upscaler] = SelectTemporalAa(requested);

    auto *camera = scene_render_proxy_->GetCamera();
    const bool reset = aa != temporal_aa_ || upscaler != upscaler_ || camera->IsHistoryInvalid();
    if (aa != temporal_aa_)
    {
        if (aa != requested && requested != RenderConfig::RasterAa::Auto)
        {
            Log(Warn, "raster_aa: {} unavailable, using {}", Enum2Str(requested), Enum2Str(aa));
        }
        Log(Info, "raster_aa: effective {}", Enum2Str(aa));
    }
    temporal_aa_ = aa;
    upscaler_ = upscaler;
    temporal_frames_ = reset ? 0 : std::min(temporal_frames_ + 1, TemporalWarmupFrames);

    if (temporal_aa_ == RenderConfig::RasterAa::Taa && !taa_pass_)
    {
        taa_pass_ = PipelinePass::Create<TaaPass>(render_config_, rhi_);
    }

    if (ShowsReprojection() && !reprojection_pass_)
    {
        reprojection_pass_ = PipelinePass::Create<ReprojectionPass>(render_config_, rhi_);
    }

    if (upscaler_)
    {
        upscaler_->UpdateFrameData({
            .projection = camera->GetProjectionMatrix(),
            .jitter = view_jitter_,
            .near_plane = camera->GetNear(),
            .far_plane = camera->GetFar(),
            .delta_time = render_config_.delta_time,
            .reset_history = reset,
        });
    }
}

RGTexture RasterRenderer::BuildGraph(RenderGraph &graph)
{
    PROFILE_SCOPE("RasterRenderer::BuildGraph");

    if (ibl_cook_pending_)
    {
        if (!ibl_->NeedUpdate())
        {
            UnregisterAsyncTask();
            ibl_cook_pending_ = false;
        }
    }

    if (ibl_)
    {
        ibl_->AddCookPasses(graph, render_config_);
    }

    const auto shadow_map = directional_shadow_pass_ ? directional_shadow_pass_->AddTo(graph) : RGTexture{};
    const auto lighting = LightingInputs::Import(graph, shadow_map, ibl_);
    const auto scene = AddScenePasses(graph, lighting);

    const auto output_mode = render_config_.output_image;
    const auto sky_map = GetSkyBoxMap(output_mode, ibl_, bound_sky_proxy_ ? bound_sky_proxy_->GetSkyMap() : nullptr);
    if (sky_map.image)
    {
        sky_box_pass_->AddTo(graph, graph.Import("SkyMap", sky_map.image), sky_map.sampler, scene.color, scene.depth,
                             scene.velocity);
    }

    if (ShowsReprojection())
    {
        return reprojection_pass_->AddTo(graph, scene.color, scene.velocity);
    }

    switch (temporal_aa_)
    {
    case RenderConfig::RasterAa::Taa:
        return taa_pass_->AddTo(graph, scene.color, scene.depth_copy, scene.velocity, view_jitter_);
    case RenderConfig::RasterAa::Fsr:
    case RenderConfig::RasterAa::MetalFx:
        return upscaler_->AddTo(graph, {.color = scene.color, .depth = scene.depth_copy, .motion = scene.velocity});
    default:
        return scene.color;
    }
}

void RasterRenderer::Update()
{
    PROFILE_SCOPE("RasterRenderer::Update");

    HandleSceneChanges();

    if (const bool writes_velocity = NeedsVelocity(); writes_velocity != writes_velocity_)
    {
        writes_velocity_ = writes_velocity;
        InitVelocityPasses();
    }

    UpdateTemporalAa();

    auto *directional_light = scene_render_proxy_->GetDirectionalLight();

    if (directional_shadow_pass_)
    {
        directional_shadow_pass_->SetProjectionMatrix(directional_light->GetRenderData().shadow_matrix);
        directional_shadow_pass_->UpdateFrameData(render_config_, scene_render_proxy_);
    }

    UpdateScenePasses();

    sky_box_pass_->UpdateFrameData(render_config_, scene_render_proxy_);
}

void RasterRenderer::HandleSceneChanges()
{
    auto *directional_light = scene_render_proxy_->GetDirectionalLight();

    if (directional_light)
    {
        if (!directional_shadow_pass_)
        {
            directional_shadow_pass_ = PipelinePass::Create<DepthPass>(render_config_, rhi_, scene_render_proxy_,
                                                                       render_config_.shadow_map_resolution,
                                                                       render_config_.shadow_map_resolution);
        }
    }
    else
    {
        directional_shadow_pass_.reset();
    }

    auto *sky_proxy = scene_render_proxy_->GetSkyLight();
    if (sky_proxy != nullptr && !sky_proxy->GetSkyMap())
    {
        sky_proxy = nullptr;
    }

    if (bound_sky_proxy_ != sky_proxy)
    {
        if (ibl_cook_pending_)
        {
            UnregisterAsyncTask();
            ibl_cook_pending_ = false;
        }

        bound_sky_proxy_ = sky_proxy;
        ibl_ = sky_proxy ? sky_proxy->GetImageBasedLighting() : nullptr;

        if (ibl_ && ibl_->NeedUpdate())
        {
            RegisterAsyncTask();
            ibl_cook_pending_ = true;
        }
    }
}
} // namespace sparkle
