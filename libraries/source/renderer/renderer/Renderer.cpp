#include "renderer/renderer/Renderer.h"

#include "core/Profiler.h"
#include "core/ThreadManager.h"
#include "renderer/graph/RenderGraph.h"
#include "renderer/proxy/CameraRenderProxy.h"
#include "renderer/proxy/SceneRenderProxy.h"
#include "renderer/renderer/CPURenderer.h"
#include "renderer/renderer/DeferredRenderer.h"
#include "renderer/renderer/ForwardRenderer.h"
#include "renderer/renderer/GPURenderer.h"
#include "rhi/RHI.h"

#include <nlohmann/json.hpp>

#include <utility>

namespace sparkle
{
std::unique_ptr<Renderer> Renderer::CreateRenderer(const RenderConfig &render_config, RHIContext *rhi_context,
                                                   SceneRenderProxy *scene_render_proxy,
                                                   RGTexturePool &graph_texture_pool)
{
    ASSERT(ThreadManager::IsInRenderThread());

    std::unique_ptr<Renderer> renderer;

    switch (render_config.pipeline)
    {
    case RenderConfig::Pipeline::Cpu:
        renderer = std::make_unique<CPURenderer>(render_config, rhi_context, scene_render_proxy, graph_texture_pool);
        break;
    case RenderConfig::Pipeline::Gpu:
        renderer = std::make_unique<GPURenderer>(render_config, rhi_context, scene_render_proxy, graph_texture_pool);
        break;
    case RenderConfig::Pipeline::Forward:
        renderer =
            std::make_unique<ForwardRenderer>(render_config, rhi_context, scene_render_proxy, graph_texture_pool);
        break;
    case RenderConfig::Pipeline::Deferred:
        renderer =
            std::make_unique<DeferredRenderer>(render_config, rhi_context, scene_render_proxy, graph_texture_pool);
        break;
    default:
        UnImplemented(render_config.pipeline);
        break;
    }

    rhi_context->BeginCommandBuffer();

    renderer->InitRenderResources();

    rhi_context->SubmitCommandBuffer();

    // the first initialization is very special. it's better to wait for completion.
    rhi_context->WaitForDeviceIdle();

    return renderer;
}

Renderer::Renderer(const RenderConfig &render_config, RHIContext *rhi_context, SceneRenderProxy *scene_render_proxy,
                   RGTexturePool &graph_texture_pool)
    : rhi_(rhi_context), scene_render_proxy_(scene_render_proxy), resolution_(render_config.GetResolution()),
      render_config_(render_config), graph_texture_pool_(graph_texture_pool), graph_pass_timers_(rhi_context),
      graph_history_(rhi_context)
{
    Log(Info, "View size [{}, {}]", resolution_.output.x(), resolution_.output.y());

    if (resolution_.NeedUpsample())
    {
        Log(Info, "Scene renders at [{}, {}] (render_scale {})", resolution_.scene.x(), resolution_.scene.y(),
            render_config.render_scale);
    }
}

Renderer::~Renderer() = default;

void Renderer::Tick()
{
    if (const auto resolution = render_config_.GetResolution(); resolution != resolution_)
    {
        resolution_ = resolution;
        Log(Info, "Resize to [{}, {}], scene [{}, {}]", resolution_.output.x(), resolution_.output.y(),
            resolution_.scene.x(), resolution_.scene.y());
        OnResize();
    }

    auto &camera = *scene_render_proxy_->GetCamera();
    camera.SetJitter(NextViewJitter());
    scene_render_proxy_->Update(rhi_, camera, render_config_);

    Update();

    post_chain_->UpdateFrameData(scene_render_proxy_);

    if (camera.IsHistoryInvalid())
    {
        graph_history_.Invalidate();
        camera.ClearHistoryInvalid();
    }

    scene_render_proxy_->EndUpdate(rhi_);
}

void Renderer::OnFrameBufferResize(int width, int height)
{
    rhi_->RecreateFrameBuffer(width, height);
}

void Renderer::NotifySceneLoaded()
{
    scene_loaded_ = true;
    Log(Info, "Renderer notified: scene loaded");
}

bool Renderer::IsReadyForAutoScreenshot() const
{
    return scene_loaded_ && !HasPendingAsyncTasks();
}

void Renderer::RequestSaveScreenshot(const std::string &file_path, bool capture_ui,
                                     Renderer::ScreenshotCallback on_complete)
{
    post_chain_->RequestScreenshot(file_path, capture_ui, std::move(on_complete));
}

void Renderer::InitPostChain(PixelFormat screen_format, PostChain::ScreenPass screen_pass)
{
    post_chain_ = std::make_unique<PostChain>(render_config_, rhi_, screen_format, screen_pass);
}

std::shared_ptr<const nlohmann::json> Renderer::Render(bool dump)
{
    PROFILE_SCOPE("Renderer::Render");

    ASSERT(ThreadManager::IsInRenderThread());

    RenderGraph graph(rhi_, graph_texture_pool_, render_config_, &graph_history_);

    const auto scene = BuildGraph(graph);

    post_chain_->AddTo(graph, scene);

    graph.Compile();
    graph.Execute(*rhi_->GetCommandContext(), &graph_pass_timers_);

    return dump ? std::make_shared<const nlohmann::json>(graph.Dump()) : nullptr;
}
} // namespace sparkle
