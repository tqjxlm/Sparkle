#pragma once

#include "renderer/pass/PipelinePass.h"

#include "renderer/resource/IblSettings.h"
#include "rhi/RHIComputePass.h"
#include "rhi/RHIImage.h"
#include "rhi/RHIPIpelineState.h"

#include <functional>

namespace sparkle
{
class Image2DCube;
class RenderGraph;
struct RGTexture;

// cooks an IBL map on the GPU in steps that each add a batch of samples, then reads it back as an artifact
class IBLPass : public PipelinePass
{
public:
    // how the environment cooks read their cook source: trilinear over its whole mip chain
    static constexpr RHISampler::SamplerAttribute CookSourceSampler{
        .address_mode = RHISampler::SamplerAddressMode::ClampToEdge,
        .filtering_method_min = RHISampler::FilteringMethod::Linear,
        .filtering_method_mag = RHISampler::FilteringMethod::Linear,
        .filtering_method_mipmap = RHISampler::FilteringMethod::Linear,
        .max_lod = RHISampler::SamplerAttribute::UnclampedLod,
        .enable_anisotropy = false};

    IBLPass(RHIContext *ctx, const RHIResourceRef<RHIImage> &env_map);

    ~IBLPass() override;

    [[nodiscard]] RHIResourceRef<RHIImage> GetResource() const
    {
        if (!is_ready_)
        {
            return nullptr;
        }
        return ibl_image_;
    }

    [[nodiscard]] bool IsReady() const
    {
        return is_ready_;
    }

    // adds the passes of one cook step, which accumulates `samples_per_dispatch` more samples
    virtual void AddTo(RenderGraph &graph, unsigned samples_per_dispatch) = 0;

    // Consume a self-describing payload: the fp16 master or a family transcode. Render
    // thread only. Returns false when the payload does not match this pass's resource layout.
    bool ApplyArtifact(RHICommandContext &command_context, const std::vector<char> &payload);

    // Receives the compact payload after GPU generation. Persistence belongs to the
    // derived-resource coordinator or cook job, never to the GPU pass.
    void SetArtifactReadyCallback(std::function<void(std::vector<char>)> callback)
    {
        artifact_ready_callback_ = std::move(callback);
    }

    // uploads the IblCookSource of `environment`, which the environment cooks integrate instead of the sky map
    [[nodiscard]] static RHIResourceRef<RHIImage> CreateCookSource(RHIContext *rhi, RHICommandContext &command_context,
                                                                   const Image2DCube &environment);

    // the environment passes need one before their first cook step; the pass releases it once the cook completes
    void SetCookSource(RHIResourceRef<RHIImage> cook_source)
    {
        cook_source_ = std::move(cook_source);
    }

protected:
    void Complete();

    void PrepareForCooking();

    // imports the map being cooked as `name`. the first step first adds a pass clearing each of its subresources.
    [[nodiscard]] RGTexture ImportCookingMap(RenderGraph &graph, const std::string &name);

    virtual RHIResourceRef<RHIImage> CreateIBLMap(bool for_cooking, bool allow_write, PixelFormat resource_format) = 0;

    RHIResourceRef<RHIImage> ibl_image_;

    RHIResourceRef<RHIImage> env_map_;

    RHIResourceRef<RHIImage> cook_source_;

    RHIResourceRef<RHIShader> compute_shader_;

    RHIResourceRef<RHIComputePass> compute_pass_;

    RHIResourceRef<RHIPipelineState> pipeline_state_;

    RHIResourceRef<RHIBuffer> cs_ub_;

    unsigned sample_count_ = 0;
    unsigned target_sample_count_ = IblSettings::EnvironmentSampleCount;

private:
    void Finalize();

    // builds the resident image from an artifact payload: native when the device samples the
    // payload's format, an fp16 decode otherwise. null on a bad payload
    RHIResourceRef<RHIImage> MakeIblResource(RHICommandContext &command_context, const std::vector<char> &payload);

    bool is_ready_ = false;
    bool cleared_ = false;

    std::function<void(std::vector<char>)> artifact_ready_callback_;
};
} // namespace sparkle
