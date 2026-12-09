#if FRAMEWORK_APPLE

#include "MetalFxUpscaler.h"

#include "MetalCommandContext.h"
#include "MetalContext.h"
#include "MetalFxTexture.h"
#include "MetalImage.h"
#include "core/Exception.h"
#include "core/Logger.h"
#include "renderer/upscaler/UpscalerFactory.h"

#if !defined(SPARKLE_DISABLE_METALFX) && __has_include(<MetalFX/MTLFXTemporalScaler.h>)
#import <MetalFX/MetalFX.h>
#define SPARKLE_HAS_METALFX_TEMPORAL 1
#else
#define SPARKLE_HAS_METALFX_TEMPORAL 0
#endif

namespace sparkle
{
namespace
{
// the input formats the scaler is created for: those of the raster pipelines' SceneColor, DepthCopy and Velocity
constexpr PixelFormat ColorFormat = PixelFormat::RGBAFloat16;
constexpr PixelFormat DepthFormat = PixelFormat::R32Float;
constexpr PixelFormat MotionFormat = PixelFormat::RGFloat16;

#if SPARKLE_HAS_METALFX_TEMPORAL
// graph textures have the usages of their declared accesses, so an input is only known to have the usage of the
// scaler's sampled read
bool SampledReadSuffices(MTLTextureUsage required_usage, const char *name)
{
    const auto missing = required_usage & ~MTLTextureUsageShaderRead;
    if (missing == 0)
    {
        return true;
    }

    Log(Info, "MetalFX: temporal scaler unsupported: its {} input requires texture usage bits 0x{:x}", name,
        static_cast<uint64_t>(missing));
    return false;
}
#endif
} // namespace

struct MetalFxUpscaler::Impl
{
    Impl(RHIContext *in_rhi, const UpscalerDesc &in_desc) : rhi(in_rhi), desc(in_desc)
    {
    }

#if SPARKLE_HAS_METALFX_TEMPORAL
    // the scaler and its output for the descriptor's extents. returns whether the device serves them.
    API_AVAILABLE(macos(14.0), ios(17.0)) bool CreateScaler()
    {
        scaler = nil;

        if (desc.input_size.x() == 0 || desc.input_size.y() == 0 || desc.output_size.x() == 0 ||
            desc.output_size.y() == 0)
        {
            Log(Error, "MetalFX: input and output extents must be nonzero");
            return false;
        }

        id<MTLDevice> device = context->GetDevice();
        const float min_scale = [MTLFXTemporalScalerDescriptor supportedInputContentMinScaleForDevice:device];
        const float max_scale = [MTLFXTemporalScalerDescriptor supportedInputContentMaxScaleForDevice:device];
        const float scale_x = static_cast<float>(desc.output_size.x()) / static_cast<float>(desc.input_size.x());
        const float scale_y = static_cast<float>(desc.output_size.y()) / static_cast<float>(desc.input_size.y());
        if (scale_x < min_scale || scale_x > max_scale || scale_y < min_scale || scale_y > max_scale)
        {
            Log(Info, "MetalFX: temporal scaler unsupported for input scales [{}, {}] outside [{}, {}]", scale_x,
                scale_y, min_scale, max_scale);
            return false;
        }

        MTLFXTemporalScalerDescriptor *descriptor = [[MTLFXTemporalScalerDescriptor alloc] init];
        descriptor.colorTextureFormat = GetMetalPixelFormat(ColorFormat);
        descriptor.depthTextureFormat = GetMetalPixelFormat(DepthFormat);
        descriptor.motionTextureFormat = GetMetalPixelFormat(MotionFormat);
        descriptor.outputTextureFormat = GetMetalPixelFormat(desc.output_format);
        descriptor.inputWidth = desc.input_size.x();
        descriptor.inputHeight = desc.input_size.y();
        descriptor.outputWidth = desc.output_size.x();
        descriptor.outputHeight = desc.output_size.y();
        descriptor.autoExposureEnabled = NO;

        id<MTLFXTemporalScaler> new_scaler = [descriptor newTemporalScalerWithDevice:device];
        if (!new_scaler)
        {
            Log(Info, "MetalFX: temporal scaler unsupported: creating it failed");
            return false;
        }

        if (!SampledReadSuffices(new_scaler.colorTextureUsage, "color") ||
            !SampledReadSuffices(new_scaler.depthTextureUsage, "depth") ||
            !SampledReadSuffices(new_scaler.motionTextureUsage, "motion"))
        {
            return false;
        }

        // writable: the render graph declares the scaler's write as a storage write
        output = CreateMetalFxTexture(rhi, desc.output_format, new_scaler.outputTextureUsage, true, desc.output_size,
                                      "MetalFxUpscalerOutput");
        if (!output)
        {
            return false;
        }

        scaler = new_scaler;
        reset_history = true;
        Log(Info, "MetalFX: temporal scaler ready, input [{} x {}], output [{} x {}]", desc.input_size.x(),
            desc.input_size.y(), desc.output_size.x(), desc.output_size.y());
        return true;
    }
#endif

    [[nodiscard]] bool ValidInputs(const RenderGraph &graph, const UpscalerInputs &inputs) const
    {
        const auto valid_input = [this, &graph](RGTexture texture, PixelFormat format, const char *name) {
            const auto size = graph.GetSize(texture);
            if (size.x() == desc.input_size.x() && size.y() == desc.input_size.y() &&
                graph.GetFormat(texture) == format)
            {
                return true;
            }

            Log(Error, "MetalFX: the {} input does not match the temporal scaler's input size and format", name);
            return false;
        };
        return valid_input(inputs.color, ColorFormat, "color") && valid_input(inputs.depth, DepthFormat, "depth") &&
               valid_input(inputs.motion, MotionFormat, "motion");
    }

    RHIContext *rhi;
    UpscalerDesc desc;
    UpscalerFrameData frame;
    bool ready = false;
    // a reset requested on a frame the scaler does not run carries over to the next one it does
    bool reset_history = true;

    id scaler = nil;
    RHIResourceRef<MetalImage> output;
};

MetalFxUpscaler::MetalFxUpscaler(RHIContext *rhi, const UpscalerDesc &desc) : impl_(std::make_unique<Impl>(rhi, desc))
{
#if SPARKLE_HAS_METALFX_TEMPORAL
    if (@available(macOS 14.0, iOS 17.0, *))
    {
        if (![MTLFXTemporalScalerDescriptor supportsDevice:context->GetDevice()])
        {
            Log(Info, "MetalFX: temporal scaler unsupported by this device");
            return;
        }
        impl_->ready = impl_->CreateScaler();
    }
    else
    {
        Log(Info, "MetalFX: temporal scaler unsupported before macOS 14 and iOS 17");
    }
#elif defined(SPARKLE_DISABLE_METALFX)
    Log(Info, "MetalFX: temporal scaler unsupported on the iOS simulator");
#else
    Log(Info, "MetalFX: temporal scaler unsupported: its header is missing from this SDK");
#endif
}

MetalFxUpscaler::~MetalFxUpscaler() = default;

bool MetalFxUpscaler::IsReady() const
{
    return impl_->ready;
}

const char *MetalFxUpscaler::GetName() const
{
    return "MetalFX";
}

RHIResourceRef<RHIImage> MetalFxUpscaler::GetOutput() const
{
    return impl_->output;
}

void MetalFxUpscaler::UpdateFrameData(const UpscalerFrameData &frame)
{
    impl_->frame = frame;
    impl_->reset_history = impl_->reset_history || frame.reset_history;
}

void MetalFxUpscaler::Resize(const Vector2UInt &input_size, const Vector2UInt &output_size)
{
    impl_->desc.input_size = input_size;
    impl_->desc.output_size = output_size;
#if SPARKLE_HAS_METALFX_TEMPORAL
    if (@available(macOS 14.0, iOS 17.0, *))
    {
        impl_->ready = impl_->CreateScaler();
    }
#endif
}

// the scaler writes the output outside any shader the graph knows, as a storage write
RGTexture MetalFxUpscaler::AddTo(RenderGraph &graph, const UpscalerInputs &inputs)
{
    ASSERT(impl_->ready);

    // the frame shows its color as it is, and the renderer selects another provider next frame
    if (!impl_->ValidInputs(graph, inputs))
    {
        impl_->ready = false;
        return inputs.color;
    }

    const auto output = graph.Import("MetalFxUpscalerOutput", impl_->output);
    graph.AddExternalPass("MetalFxUpscaler", [this, inputs, output](RGBuilder &builder) {
        for (const auto input : {inputs.color, inputs.depth, inputs.motion})
        {
            builder.Sampled(input, RHIShaderStageMask::Compute);
        }
        builder.StorageWrite(output);
        return [this, inputs](RGExternalContext &pass_context) { Encode(pass_context, inputs); };
    });
    return output;
}

void MetalFxUpscaler::Encode([[maybe_unused]] RGExternalContext &pass_context,
                             [[maybe_unused]] const UpscalerInputs &inputs)
{
#if SPARKLE_HAS_METALFX_TEMPORAL
    if (@available(macOS 14.0, iOS 17.0, *))
    {
        // a ready upscaler has a scaler
        id<MTLFXTemporalScaler> scaler = impl_->scaler;
        ASSERT(scaler != nil);

        const auto texture = [&pass_context](RGTexture input) {
            return RHICast<MetalImage>(pass_context.GetImage(input))->GetResource();
        };
        const auto &size = impl_->desc.input_size;
        scaler.colorTexture = texture(inputs.color);
        scaler.depthTexture = texture(inputs.depth);
        scaler.motionTexture = texture(inputs.motion);
        scaler.outputTexture = impl_->output->GetResource();
        scaler.inputContentWidth = size.x();
        scaler.inputContentHeight = size.y();
        scaler.preExposure = 1.f;
        // MetalFX takes the offset from a pixel's sample back to its center (pixel center minus sample position), in
        // input pixels with y down; the engine's jitter is the sample's offset from the center
        scaler.jitterOffsetX = -impl_->frame.jitter.x();
        scaler.jitterOffsetY = -impl_->frame.jitter.y();
        // the motion runs from the current to the previous position in uv, which MetalFX scales to input pixels
        scaler.motionVectorScaleX = static_cast<float>(size.x());
        scaler.motionVectorScaleY = static_cast<float>(size.y());
        scaler.depthReversed = NO;
        scaler.reset = impl_->reset_history;

        auto &command_context = static_cast<MetalCommandContext &>(pass_context.GetCommandContext());
        command_context.AssertOutsidePass("MetalFX temporal scaler");
        id<MTLCommandBuffer> command_buffer = command_context.GetCommandBuffer();
        [command_buffer pushDebugGroup:@"MetalFX temporal scaler"];
        [scaler encodeToCommandBuffer:command_buffer];
        [command_buffer popDebugGroup];
        impl_->reset_history = false;
    }
#endif
}

std::unique_ptr<Upscaler> CreateMetalFxUpscaler(RHIContext *rhi, const UpscalerDesc &desc)
{
    auto upscaler = std::make_unique<MetalFxUpscaler>(rhi, desc);
    if (!upscaler->IsReady())
    {
        return nullptr;
    }
    return upscaler;
}
} // namespace sparkle

#endif
