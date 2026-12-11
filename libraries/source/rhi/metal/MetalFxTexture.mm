#if FRAMEWORK_APPLE

#include "MetalFxTexture.h"

#include "MetalContext.h"
#include "core/Logger.h"
#include "rhi/RHI.h"

namespace sparkle
{
namespace
{
constexpr MTLTextureUsage KnownTextureUsages = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite |
                                               MTLTextureUsageRenderTarget | MTLTextureUsagePixelFormatView |
                                               MTLTextureUsageShaderAtomic;

bool HasOnlyKnownUsages(MTLTextureUsage usage, const char *name)
{
    const auto unsupported = usage & ~KnownTextureUsages;
    if (unsupported == 0)
    {
        return true;
    }

    Log(Error, "MetalFX: {} requests unsupported texture usage bits 0x{:x}", name, static_cast<uint64_t>(unsupported));
    return false;
}
} // namespace

RHIResourceRef<MetalImage> CreateMetalFxTexture(RHIContext *rhi, PixelFormat format, MTLTextureUsage required_usage,
                                                bool writable, const Vector2UInt &size, const char *name)
{
    if (!HasOnlyKnownUsages(required_usage, name))
    {
        return nullptr;
    }

    MTLTextureDescriptor *descriptor =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:GetMetalPixelFormat(format)
                                                           width:size.x()
                                                          height:size.y()
                                                       mipmapped:NO];
    descriptor.storageMode = MTLStorageModePrivate;
    descriptor.usage = required_usage | MTLTextureUsageShaderRead;
    if (writable)
    {
        descriptor.usage |= MTLTextureUsageShaderWrite;
    }

    id<MTLTexture> texture = [context->GetDevice() newTextureWithDescriptor:descriptor];
    if (!texture)
    {
        Log(Error, "MetalFX: failed to allocate {}", name);
        return nullptr;
    }
    SetDebugInfo(texture, name);

    RHIImage::Attribute attribute{.format = format,
                                  .width = size.x(),
                                  .height = size.y(),
                                  .usages = writable ? RHIImage::ImageUsage::Texture | RHIImage::ImageUsage::UAV
                                                     : RHIImage::ImageUsage::Texture,
                                  .memory_properties = RHIMemoryProperty::DeviceLocal};
    return rhi->CreateResource<MetalImage>(attribute, texture, name);
}
} // namespace sparkle

#endif
