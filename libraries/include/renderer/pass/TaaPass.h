#pragma once

#include "renderer/pass/ColorSlot.h"
#include "renderer/pass/ScreenQuadPass.h"

#include "renderer/graph/RenderGraph.h"

namespace sparkle
{
// the built-in temporal anti-aliasing: resolves each jittered frame of the scene against the history of the previous
// ones at scene resolution (docs/RenderGraph.md#temporal-anti-aliasing)
class TaaPass : public ScreenQuadPass
{
public:
    // the resolved scene, kept as the next frame's history and read pixel-locally by tone mapping where it merges
    static constexpr RGTextureDesc HistoryDesc{.format = PixelFormat::RGBAFloat16, .size_class = RGSizeClass::Scene};

    explicit TaaPass(RHIContext *ctx)
        : ScreenQuadPass(ctx, "Taa", HistoryDesc.format, ColorSlot::SceneColor, InputFilter::Nearest)
    {
    }

    // adds a Raster pass resolving `scene_color`, sampled at its pixels' centers plus `jitter`, with the previous
    // TaaHistory reprojected through `velocity` at the nearest depth of `depth_copy` around each pixel, and returns
    // the resolved scene: the TaaHistory it writes at ColorSlot::SceneColor
    [[nodiscard]] RGTexture AddTo(RenderGraph &graph, RGTexture scene_color, RGTexture depth_copy, RGTexture velocity,
                                  const Vector2 &jitter) const;

protected:
    void SetupPixelShader() override;

    void BindPixelShaderResources() override;
};
} // namespace sparkle
