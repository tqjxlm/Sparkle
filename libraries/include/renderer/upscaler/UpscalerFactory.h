#pragma once

#include <cstdint>
#include <memory>

namespace sparkle
{
class Upscaler;
class RHIContext;
enum class UpscalerProvider : uint8_t;
struct UpscalerDesc;

// returns null for a provider this build or device cannot serve as a split upscaler
std::unique_ptr<Upscaler> CreateUpscaler(UpscalerProvider provider, const UpscalerDesc &desc, RHIContext *rhi);

// Defined in rhi/metal/MetalFxUpscaler.mm: MetalFX is reachable only through Objective-C++, so the MetalFX temporal
// scaler lives with the Metal backend. Returns null when the scaler is unsupported.
std::unique_ptr<Upscaler> CreateMetalFxUpscaler(RHIContext *rhi, const UpscalerDesc &desc);
} // namespace sparkle
