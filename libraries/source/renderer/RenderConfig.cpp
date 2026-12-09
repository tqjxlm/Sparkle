#include "renderer/RenderConfig.h"

#include "application/ConfigCollectionHelper.h"
#include "application/InputManager.h"
#include "application/NativeView.h"
#include "core/Logger.h"
#include "rhi/RHI.h"

#include <cmath>

namespace sparkle
{
static ConfigValue<std::string> config_pipeline("pipeline", "render pipeline", "renderer",
                                                Enum2Str<RenderConfig::Pipeline::Forward>(), true);
static ConfigValue<std::string> config_output_image("output_image", "output image", "renderer",
                                                    Enum2Str<RenderConfig::OutputImage::SceneColor>(), true);
static ConfigValue<std::string> config_debug_mode("debug_mode", "debug mode", "renderer",
                                                  Enum2Str<RenderConfig::DebugMode::Color>(), true);
static ConfigValue<std::string> config_raster_aa("raster_aa",
                                                 "temporal anti-aliasing of the raster pipelines: off, taa, fsr, "
                                                 "metalfx, or auto",
                                                 "renderer", Enum2Str<RenderConfig::RasterAa::Off>(), true);
static ConfigValue<uint32_t> config_spp("spp", "num rays per sample per frame", "renderer", 1);
static ConfigValue<bool> config_dynamic_spp("dynamic_spp", "use dynamic spp depending on framerate", "renderer", false,
                                            true);
static ConfigValue<uint32_t> config_max_spp("max_spp", "maximum num rays per sample accumulated", "renderer", 2048);
static ConfigValue<uint32_t> config_random_seed_offset(
    "random_seed_offset", "offset added to the per-frame RNG seed (0=deterministic; for MC noise filtering)",
    "renderer", 0);
static ConfigValue<uint32_t> config_width("width", "image width", "renderer", 1280);
static ConfigValue<uint32_t> config_height("height", "image height", "renderer", 720);
static ConfigValue<float> config_render_scale("render_scale",
                                              "scene render resolution as a fraction of output resolution, (0, 1]",
                                              "renderer", 1.f, true);
static ConfigValue<uint32_t> config_bounce("bounce", "num intersections allowed per ray", "renderer", 8);
static ConfigValue<bool> config_diffuse_ibl("diffuse_ibl", "enable diffuse ibl", "renderer", true, true);
static ConfigValue<bool> config_specular_ibl("specular_ibl", "enable specular ibl", "renderer", true, true);
static ConfigValue<uint32_t> config_shadow_map_resolution("shadow_map_resolution", "shadow map resolution", "renderer",
                                                          1024);
static ConfigValue<bool> config_spatial_denoise("spatial_denoise", "use spatial denoise in ray tracing procedures",
                                                "renderer", true, true);
static ConfigValue<float> config_target_framerate("target_framerate", "target frame rate", "renderer", 60.f);
static ConfigValue<float> config_gpu_budget_ratio("gpu_time_budget_ratio", "GPU time budget ratio for ray tracing",
                                                  "renderer", 0.8f);
static ConfigValue<bool> config_enable_nee("enable_nee", "enable next event estimation", "renderer", true, true);
static ConfigValue<bool> config_clear_screenshots("clear_screenshots", "clear all existing screenshots", "renderer",
                                                  false);
static ConfigValue<bool> config_manual_accumulation(
    "manual_accumulation", "debug: accumulate samples only while the accumulate key (space) or panel button is held",
    "renderer", false, true);
static ConfigValue<bool> config_render_graph_cull("render_graph_cull",
                                                  "cull render graph passes whose outputs no live pass reads",
                                                  "renderer", true, true);
static ConfigValue<bool> config_render_graph_merge(
    "render_graph_merge", "merge consecutive render graph raster passes into one render pass where they allow it",
    "renderer", true, true);
static ConfigValue<bool> config_render_graph_memoryless(
    "render_graph_memoryless",
    "keep render graph transients that live within one render pass in tile memory where the device allows it",
    "renderer", true, true);
static ConfigValue<bool> config_render_graph_pixel_local(
    "render_graph_pixel_local",
    "let render graph passes read what an earlier pass of their render pass wrote at the same pixel, where the device "
    "allows it; off samples it after the render pass instead",
    "renderer", true, true);
static ConfigValue<bool> config_render_graph_full_barriers(
    "render_graph_full_barriers",
    "debug: before each render graph pass, also wait for every access of the earlier passes", "renderer", false, true);
static ConfigValue<uint32_t> config_render_graph_tile_budget(
    "render_graph_tile_budget",
    "color attachment bytes per pixel a render graph render pass keeps in tile memory; 0 = the device's", "renderer", 0,
    true);
static ConfigValue<bool> config_render_graph_tile_budget_split(
    "render_graph_tile_budget_split", "split render graph render passes whose color attachments exceed the tile budget",
    "renderer", false, true);
static ConfigValue<std::string> config_render_graph_view(
    "render_graph_view", "render graph texture to show in place of the frame; empty = the frame", "renderer", "", true);
static ConfigValue<bool> config_render_graph_export("render_graph_export",
                                                    "export the render graph once the scene is ready for a screenshot",
                                                    "renderer", false);
static ConfigValue<uint32_t> config_render_graph_profile_frames(
    "render_graph_profile_frames",
    "render graph exports aggregate the timings of this many consecutive frames of one graph; 0 = one frame's",
    "renderer", 0, true);

void RenderConfig::Init()
{
    ConfigCollectionHelper::RegisterConfig(this, config_pipeline, pipeline);
    ConfigCollectionHelper::RegisterConfig(this, config_output_image, output_image);
    ConfigCollectionHelper::RegisterConfig(this, config_debug_mode, debug_mode);
    ConfigCollectionHelper::RegisterConfig(this, config_raster_aa, raster_aa);
    ConfigCollectionHelper::RegisterConfig(this, config_spp, sample_per_pixel);
    ConfigCollectionHelper::RegisterConfig(this, config_bounce, max_bounce);
    ConfigCollectionHelper::RegisterConfig(this, config_max_spp, max_sample_per_pixel);
    ConfigCollectionHelper::RegisterConfig(this, config_random_seed_offset, random_seed_offset);
    ConfigCollectionHelper::RegisterConfig(this, config_diffuse_ibl, use_diffuse_ibl);
    ConfigCollectionHelper::RegisterConfig(this, config_specular_ibl, use_specular_ibl);
    ConfigCollectionHelper::RegisterConfig(this, config_width, image_width);
    ConfigCollectionHelper::RegisterConfig(this, config_height, image_height);
    ConfigCollectionHelper::RegisterConfig(this, config_render_scale, render_scale);
    ConfigCollectionHelper::RegisterConfig(this, config_spatial_denoise, spatial_denoise);
    ConfigCollectionHelper::RegisterConfig(this, config_shadow_map_resolution, shadow_map_resolution);
    ConfigCollectionHelper::RegisterConfig(this, config_dynamic_spp, use_dynamic_spp);
    ConfigCollectionHelper::RegisterConfig(this, config_target_framerate, target_framerate);
    ConfigCollectionHelper::RegisterConfig(this, config_gpu_budget_ratio, gpu_time_budget_ratio);
    ConfigCollectionHelper::RegisterConfig(this, config_enable_nee, enable_nee);
    ConfigCollectionHelper::RegisterConfig(this, config_clear_screenshots, clear_screenshots);
    ConfigCollectionHelper::RegisterConfig(this, config_manual_accumulation, manual_accumulation);
    ConfigCollectionHelper::RegisterConfig(this, config_render_graph_cull, render_graph_cull);
    ConfigCollectionHelper::RegisterConfig(this, config_render_graph_merge, render_graph_merge);
    ConfigCollectionHelper::RegisterConfig(this, config_render_graph_memoryless, render_graph_memoryless);
    ConfigCollectionHelper::RegisterConfig(this, config_render_graph_pixel_local, render_graph_pixel_local);
    ConfigCollectionHelper::RegisterConfig(this, config_render_graph_full_barriers, render_graph_full_barriers);
    ConfigCollectionHelper::RegisterConfig(this, config_render_graph_tile_budget, render_graph_tile_budget);
    ConfigCollectionHelper::RegisterConfig(this, config_render_graph_tile_budget_split, render_graph_tile_budget_split);
    ConfigCollectionHelper::RegisterConfig(this, config_render_graph_view, render_graph_view);
    ConfigCollectionHelper::RegisterConfig(this, config_render_graph_export, render_graph_export);
    ConfigCollectionHelper::RegisterConfig(this, config_render_graph_profile_frames, render_graph_profile_frames);

    AddUiGenerator([this] {
        if (!manual_accumulation)
        {
            accumulate_button_held = false;
            return;
        }
        ImGui::Button("accumulate (hold)");
        accumulate_button_held = ImGui::IsItemActive();
    });

    Validate();
}

std::vector<std::unique_ptr<EventSubscription>> RenderConfig::BindInput()
{
    auto *input_manager = InputManager::Instance();
    if (!input_manager)
    {
        return {};
    }

    std::vector<std::unique_ptr<EventSubscription>> subscriptions;

    subscriptions.push_back(
        input_manager->BindKey(InputLayer::Scene, {.key = Key::Space, .action = KeyAction::Press}, [this]() {
            accumulate_key_held = true;
            return true;
        }));
    subscriptions.push_back(
        input_manager->BindKey(InputLayer::Scene, {.key = Key::Space, .action = KeyAction::Release}, [this]() {
            accumulate_key_held = false;
            return true;
        }));

    return subscriptions;
}

static RenderConfig::Pipeline GetFallbackRenderMode(RenderConfig::Pipeline mode)
{
    switch (mode)
    {
    case RenderConfig::Pipeline::Gpu:
    case RenderConfig::Pipeline::Deferred:
        return RenderConfig::Pipeline::Forward;
    default:
        return mode;
    }
}

void RenderConfig::Validate()
{
    if (rhi_ != nullptr && IsRayTracingMode())
    {
        if (!rhi_->SupportsHardwareRayTracing())
        {
            Log(Warn, "hardware ray tracing not supported. fallback to forward rendering");
            pipeline = GetFallbackRenderMode(pipeline);
            config_pipeline.Set(Enum2Str<Pipeline>(pipeline));
        }
    }

    if (rhi_ != nullptr)
    {
        Log(Info, "effective pipeline: {}", Enum2Str<Pipeline>(pipeline));
    }

    if (render_scale <= 0.f || render_scale > 1.f)
    {
        Log(Warn, "render_scale {} out of range (0, 1]. set to 1", render_scale);
        config_render_scale.Set(1.f);
        render_scale = 1.f;
    }

#if FRAMEWORK_ANDROID || FRAMEWORK_IOS
    if (view_)
    {
        int back_buffer_width;
        int back_buffer_height;
        view_->GetFrameBufferSize(back_buffer_width, back_buffer_height);
        FitToFrameBuffer(back_buffer_width, back_buffer_height);
    }
#endif
}

void RenderConfig::FitToFrameBuffer(int width, int height)
{
    if (!view_ || width <= 0 || height <= 0)
    {
        return;
    }

#if FRAMEWORK_ANDROID || FRAMEWORK_IOS
    const auto output_width = static_cast<uint32_t>(static_cast<float>(image_height) * static_cast<float>(width) /
                                                    static_cast<float>(height));
    const auto output_height = image_height;
#else
    const auto scale = view_->GetWindowScale();
    const auto output_width = static_cast<uint32_t>(std::lround(static_cast<float>(width) / scale.x()));
    const auto output_height = static_cast<uint32_t>(std::lround(static_cast<float>(height) / scale.y()));
#endif

    if (output_width == image_width && output_height == image_height)
    {
        return;
    }

    config_width.Set(output_width);
    config_height.Set(output_height);

    Log(Info, "View size [{}, {}]", image_width, image_height);
}
} // namespace sparkle
