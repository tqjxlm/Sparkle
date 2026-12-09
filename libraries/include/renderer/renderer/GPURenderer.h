#pragma once

#include "renderer/renderer/Renderer.h"

#include "core/Timer.h"
#include "renderer/denoiser/ProviderCache.h"
#include "renderer/denoiser/Reconstruction.h"
#include "rhi/RHIComputePass.h"
#include "rhi/RHIPIpelineState.h"
#include "rhi/RHIRayTracing.h"
#include "rhi/RHIShader.h"

#include <memory>
#include <utility>
#include <vector>

namespace sparkle
{
class SkyRenderProxy;
class Denoiser;
class Upscaler;
class EmissiveTriangles;
class PathTracingDenoiserInputs;
struct DenoiserInputs;

class GPURenderer : public Renderer
{
public:
    GPURenderer(const RenderConfig &render_config, RHIContext *rhi_context, SceneRenderProxy *scene_render_proxy,
                RGTexturePool &graph_texture_pool);

    [[nodiscard]] RenderConfig::Pipeline GetRenderMode() const override
    {
        return RenderConfig::Pipeline::Gpu;
    }

    void InitRenderResources() override;

    [[nodiscard]] bool IsReadyForAutoScreenshot() const override;

    ~GPURenderer() override;

private:
    void Update() override;

    void OnResize() override;

    void CreateAccumulator();

    [[nodiscard]] RGTexture BuildGraph(RenderGraph &graph) override;

    // the R32Float device depth of the primary hits, which an upscaler reads
    [[nodiscard]] RGTexture AddDeviceDepth(RenderGraph &graph, const DenoiserInputs &inputs);

    void InitSceneRenderResources();

    void BindDenoiserInputs();

    [[nodiscard]] Denoiser *GetDenoiser(DenoiserProvider provider);

    [[nodiscard]] Upscaler *GetUpscaler(UpscalerProvider provider);

    [[nodiscard]] std::pair<Denoiser *, Upscaler *> SelectReconstruction(const ReconstructionPlan &plan);

    void BindBindlessResources();

    void BindEmissiveTriangles();

    void MeasurePerformance();

    [[nodiscard]] bool AccumulationPaused() const
    {
        return render_config_.manual_accumulation &&
               !(render_config_.accumulate_key_held || render_config_.accumulate_button_held);
    }

    RHIResourceRef<RHIShader> compute_shader_;
    RHIResourceRef<RHIComputePass> compute_pass_;

    RHIResourceRef<RHIBuffer> uniform_buffer_;
    RHIResourceRef<RHITLAS> tlas_;

    RHIResourceRef<RHIImage> scene_texture_;
    std::unique_ptr<PathTracingDenoiserInputs> denoiser_inputs_;

    // what tone mapping displayed last: the accumulator, a denoiser's or an upscaler's output
    RHIResourceRef<RHIImage> displayed_image_;

    RHIResourceRef<RHIPipelineState> pipeline_state_;

    RHIResourceRef<RHIShader> device_depth_shader_;
    RHIResourceRef<RHIPipelineState> device_depth_pipeline_;
    RHIResourceRef<RHIComputePass> device_depth_pass_;
    RHIResourceRef<RHIBuffer> device_depth_ubo_;

    SkyRenderProxy *bound_sky_proxy_ = nullptr;

    std::unique_ptr<EmissiveTriangles> emissive_triangles_;

    // bound while the sky has no sampling table, which the tracer then never reads
    RHIResourceRef<RHIBuffer> empty_sky_sampling_table_;

    ProviderCache<DenoiserProvider, Denoiser> denoisers_{"denoiser"};
    ProviderCache<UpscalerProvider, Upscaler> upscalers_{"upscaler"};

    Denoiser *frame_denoiser_ = nullptr;
    Upscaler *frame_upscaler_ = nullptr;
    ReconstructionPlan plan_;
    uint32_t jitter_index_ = 0;
    bool gbuffer_write_this_frame_ = false;
    bool denoiser_reset_this_frame_ = false;
    bool final_frame_this_frame_ = false;
    bool scene_ready_last_ = false;
    bool nee_enabled_ = false;

    struct ComputePerformanceRecord
    {
        uint32_t spp = 0;
    };

    std::vector<ComputePerformanceRecord> performance_history_;
    float running_time_per_spp_ = 0.f;

    uint32_t last_second_total_spp_ = 0;
    uint32_t seed_counter_ = 0;

    TimerCaller spp_logger_;
};
} // namespace sparkle
