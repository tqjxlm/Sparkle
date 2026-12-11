#pragma once

#if FRAMEWORK_APPLE

#include "renderer/upscaler/Upscaler.h"

#include <memory>

namespace sparkle
{
class RHIContext;

// Apple's MetalFX temporal scaler (MTLFXTemporalScaler): reads the color, depth and motion at input size and writes its
// output at output size, in one External pass.
class MetalFxUpscaler final : public Upscaler
{
public:
    MetalFxUpscaler(RHIContext *rhi, const UpscalerDesc &desc);

    ~MetalFxUpscaler() override;

    [[nodiscard]] bool IsReady() const override;

    [[nodiscard]] const char *GetName() const override;

    [[nodiscard]] RHIResourceRef<RHIImage> GetOutput() const override;

    void UpdateFrameData(const UpscalerFrameData &frame) override;

    void Resize(const Vector2UInt &input_size, const Vector2UInt &output_size) override;

    [[nodiscard]] RGTexture AddTo(RenderGraph &graph, const UpscalerInputs &inputs) override;

private:
    void Encode(RGExternalContext &pass_context, const UpscalerInputs &inputs);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace sparkle

#endif
