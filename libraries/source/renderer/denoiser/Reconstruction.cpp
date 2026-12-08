#include "renderer/denoiser/Reconstruction.h"

#include <algorithm>

namespace sparkle
{
namespace
{
float Halton(uint32_t index, uint32_t base)
{
    float fraction = 1.f;
    float result = 0.f;
    while (index > 0)
    {
        fraction /= static_cast<float>(base);
        result += fraction * static_cast<float>(index % base);
        index /= base;
    }
    return result;
}
} // namespace

ReconstructionPlan PlanReconstruction(DenoiserProvider denoiser, UpscalerProvider upscaler)
{
    const bool names_integrated = denoiser == DenoiserProvider::MetalFx || upscaler == UpscalerProvider::MetalFx;
    // auto prefers the integrated provider unless the upscaler asks for a split stage
    const bool auto_integrated = denoiser == DenoiserProvider::Auto && upscaler != UpscalerProvider::Fsr;
    return {
        .integrated = names_integrated || auto_integrated,
        .denoiser = denoiser == DenoiserProvider::Off ? DenoiserProvider::Off : DenoiserProvider::Nrd,
        .upscaler = upscaler == UpscalerProvider::Off ? UpscalerProvider::Off : UpscalerProvider::Fsr,
    };
}

Vector2 ComputeJitter(uint32_t index, const Vector2UInt &input_size, const Vector2UInt &output_size)
{
    constexpr float BasePhaseCount = 8.f;
    const float scale = static_cast<float>(output_size.x()) / static_cast<float>(input_size.x());
    const auto phase_count = std::max(1u, static_cast<uint32_t>(BasePhaseCount * scale * scale));
    const uint32_t phase = index % phase_count + 1;
    return {Halton(phase, 2) - 0.5f, Halton(phase, 3) - 0.5f};
}

Mat4 JitterProjection(const Mat4 &projection, const Vector2 &jitter, const Vector2UInt &size)
{
    // moves the image by minus the jitter, so each pixel center sees what lay at center plus jitter: clip xy shift by w
    // times the NDC offset, which the perspective divide turns into the NDC offset. NDC y grows downwards like image y
    // on every backend (Metal flips its viewport)
    const Vector2 ndc_offset = 2.f * jitter.cwiseQuotient(size.cast<Scalar>());
    Mat4 jittered = projection;
    jittered.row(0) -= ndc_offset.x() * projection.row(3);
    jittered.row(1) -= ndc_offset.y() * projection.row(3);
    return jittered;
}
} // namespace sparkle
