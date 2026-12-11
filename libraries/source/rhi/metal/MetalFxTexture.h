#pragma once

#if FRAMEWORK_APPLE

#include "MetalImage.h"

namespace sparkle
{
class RHIContext;

// a private texture of `size` for a MetalFX scaler: shader-readable, shader-writable when `writable`, with the usages
// the scaler requires of it. null when the scaler requires a usage the RHI does not know, or allocation fails.
RHIResourceRef<MetalImage> CreateMetalFxTexture(RHIContext *rhi, PixelFormat format, MTLTextureUsage required_usage,
                                                bool writable, const Vector2UInt &size, const char *name);
} // namespace sparkle

#endif
