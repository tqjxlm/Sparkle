#include "renderer/upscaler/UpscalerFactory.h"

#include "core/Exception.h"
#include "core/Logger.h"
#include "renderer/denoiser/DenoiserConfig.h"

namespace sparkle
{
std::unique_ptr<Upscaler> CreateUpscaler(UpscalerProvider provider, [[maybe_unused]] const UpscalerDesc &desc,
                                         [[maybe_unused]] RHIContext *rhi)
{
    switch (provider)
    {
    case UpscalerProvider::Fsr:
        Log(Warn, "FSR is not part of this build");
        return nullptr;
    // auto is a selection policy and MetalFX an integrated provider, neither a split upscaler
    case UpscalerProvider::Off:
    case UpscalerProvider::Auto:
    case UpscalerProvider::MetalFx:
        return nullptr;
    default:
        UnImplemented(provider);
        return nullptr;
    }
}
} // namespace sparkle
