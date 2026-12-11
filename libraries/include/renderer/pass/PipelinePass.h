#pragma once

#include "io/ImageTypes.h"
#include "rhi/RHIShader.h"

namespace sparkle
{
class RHIContext;
struct RenderConfig;
class SceneRenderProxy;

// a pipeline pass manages a series of draw calls with the same type of primitives
class PipelinePass
{
public:
    virtual void InitRenderResources(const RenderConfig &config) = 0;
    virtual ~PipelinePass() = default;

    template <class T, typename... Args>
        requires std::derived_from<T, PipelinePass>
    static std::unique_ptr<T> Create(const RenderConfig &config, Args &&...args)
    {
        auto pass = std::make_unique<T>(std::forward<Args>(args)...);
        pass->InitRenderResources(config);
        return std::move(pass);
    }

    virtual void UpdateFrameData([[maybe_unused]] const RenderConfig &config, [[maybe_unused]] SceneRenderProxy *scene)
    {
    }

protected:
    explicit PipelinePass(RHIContext *ctx) : rhi_(ctx)
    {
    }

    // the variant of a scene pass's shaders that also write Velocity in `velocity_format` at ColorSlot::Velocity, the
    // base variant for PixelFormat::Count
    static std::string GetVelocityVariant(PixelFormat velocity_format)
    {
        return velocity_format == PixelFormat::Count ? std::string{} : "VELOCITY";
    }

    RHIContext *rhi_;
    RHIResourceRef<RHIShader> vertex_shader_;
    RHIResourceRef<RHIShader> pixel_shader_;
};
} // namespace sparkle
