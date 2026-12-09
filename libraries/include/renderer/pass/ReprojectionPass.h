#pragma once

#include "renderer/pass/ColorSlot.h"
#include "renderer/pass/ScreenQuadPass.h"

#include "renderer/graph/RenderGraph.h"

namespace sparkle
{
// the reprojection debug view (debug_mode Reprojection): how far each pixel of the scene differs from the previous
// frame's scene reprojected to it through Velocity, in red; without reprojection, in green; and in blue where the
// reprojection leaves the screen (docs/RenderGraph.md#reprojection-debug-view)
class ReprojectionPass : public ScreenQuadPass
{
public:
    // the scene color the next frame reprojects
    static constexpr RGTextureDesc HistoryDesc{.format = PixelFormat::RGBAFloat16, .size_class = RGSizeClass::Scene};

    static constexpr RGTextureDesc OutputDesc{.format = PixelFormat::RGBAFloat16, .size_class = RGSizeClass::Scene};

    explicit ReprojectionPass(RHIContext *ctx)
        : ScreenQuadPass(ctx, "Reprojection", OutputDesc.format, ColorSlot::SceneColor, InputFilter::Nearest)
    {
        AddOutput(ColorSlot::History, HistoryDesc.format);
    }

    // adds a Raster pass comparing `scene_color` with the previous frame's, reprojected through `velocity`, into a new
    // Reprojection texture at ColorSlot::SceneColor, which it returns, and keeping `scene_color` in
    // ReprojectionHistory at ColorSlot::History. black while the history is invalid. it replaces the screen quad's
    // AddTo, which draws one input into a given output
    // NOLINTNEXTLINE(bugprone-derived-method-shadowing-base-method)
    [[nodiscard]] RGTexture AddTo(RenderGraph &graph, RGTexture scene_color, RGTexture velocity) const;

protected:
    void SetupPixelShader() override;

    void BindPixelShaderResources() override;
};
} // namespace sparkle
