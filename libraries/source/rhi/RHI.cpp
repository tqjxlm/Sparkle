#include "rhi/RHI.h"

#include "application/NativeView.h"
#include "core/Exception.h"
#include "core/Profiler.h"
#include "io/Image.h"
#include "rhi/RHIConfig.h"
#include "rhi/RHINrdBackend.h"
#include "rhi/RHIUiHandler.h"

#if FRAMEWORK_APPLE
#include "rhi/MetalRHI.h"
#endif
#if ENABLE_VULKAN
#include "rhi/VulkanRHI.h"
#endif

namespace sparkle
{
#ifndef NDEBUG
std::unordered_set<size_t> RHIContext::deleted_resources_;
#endif

std::unique_ptr<RHIContext> RHIContext::CreateRHI(const RHIConfig &config)
{
    std::unique_ptr<RHIContext> context;

    switch (config.api_platform)
    {
    case RHIConfig::ApiPlatform::Vulkan:
#if ENABLE_VULKAN
        context = std::make_unique<VulkanRHI>(config);
        break;
#endif
    case RHIConfig::ApiPlatform::Metal:
#if FRAMEWORK_APPLE
        context = std::make_unique<MetalRHI>(config);
        break;
#endif
    case RHIConfig::ApiPlatform::None:
    default:
        UnImplemented(config.api_platform);
    }

    return context;
}

RHIContext::RHIContext(const RHIConfig &config) : config_(config)
{
}

bool RHIContext::IsHeadless() const
{
    return view_ != nullptr && view_->IsHeadless();
}

void RHIContext::Cleanup()
{
    ReleaseRenderResources();

    ui_handler_instance_ = nullptr;

    samplers_.clear();
    dummy_textures_.clear();

    // discard unfinished tasks before releasing the resources they may retain
    before_frame_tasks_.clear();
    end_of_frame_tasks_.clear();
    end_of_render_tasks_.clear();

    // logical dynamic buffers must return their suballocations while the manager is alive
    FlushDeferredDeletions();

    buffer_manager_ = nullptr;

    // deleting the manager releases its physical backing buffers
    FlushDeferredDeletions();

    CleanupInternal();

    CheckRHIResourceLeak();
}

bool RHIContext::InitRHI(NativeView *inWindow, std::string &error)
{
    view_ = inWindow;
    error = "unhandled error";

    buffer_manager_ = std::make_unique<RHIBufferManager>(this);

    return true;
}

RHIResourceRef<RHISampler> RHIContext::GetSampler(RHISampler::SamplerAttribute attribute)
{
    attribute.enable_anisotropy = attribute.enable_anisotropy && config_.sampler_anisotropy;

    auto found = samplers_.find(attribute);
    if (found != samplers_.end())
    {
        return found->second;
    }

    auto sampler = CreateSampler(attribute, std::string("Sampler") + std::to_string(samplers_.size()));
    samplers_.insert_or_assign(attribute, sampler);

    return sampler;
}

RHIResourceRef<RHIPass> RHIContext::CreateRenderPass(const std::string &name, bool need_timestamp)
{
    return CreateResource<RHIPass>(this, need_timestamp, name);
}

std::unique_ptr<RHINrdBackend> RHIContext::CreateNrdBackend()
{
    return nullptr;
}

RHIResourceRef<RHIUiHandler> RHIContext::GetUiHandler()
{
    if (!ui_handler_instance_)
    {
        ui_handler_instance_ = CreateUiHandler();
    }
    return ui_handler_instance_;
}

RHIResourceRef<RHIImage> RHIContext::CreateTexture(const Image2D *image, const std::string &name)
{
    if (!image)
    {
        return nullptr;
    }

    const Image2D *upload_image = image;
    if (IsCompressedFormat(image->GetFormat()) && !SupportsSampledFormat(image->GetFormat()))
    {
        Log(Warn, "texture {} uploads uncompressed: device cannot sample {}", name, Enum2Str(image->GetFormat()));
        upload_image = &image->EnsureDecoded();
    }

    RHIImage::Attribute attribute;
    attribute.format = upload_image->GetFormat();
    attribute.width = upload_image->GetWidth();
    attribute.height = upload_image->GetHeight();
    attribute.mip_levels = static_cast<uint8_t>(upload_image->GetMipCount());
    attribute.usages = RHIImage::ImageUsage::Texture | RHIImage::ImageUsage::TransferDst;

    auto rhi_image = CreateImage(attribute, name);
    rhi_image->Upload(*GetCommandContext(), upload_image->GetRawData());

    return rhi_image;
}

RHIResourceRef<RHIImage> RHIContext::CreateTextureCube(const Image2DCube *image, const std::string &name)
{
    if (!image)
    {
        return nullptr;
    }

    std::array<const Image2D *, Image2DCube::FaceId::Count> upload_faces;
    const bool decode = IsCompressedFormat(image->GetFormat()) && !SupportsSampledFormat(image->GetFormat());
    if (decode)
    {
        static std::unordered_set<std::string> warned_cubes;
        if (warned_cubes.insert(name).second)
        {
            Log(Warn, "texture cube {} uploads uncompressed: device cannot sample {}", name,
                Enum2Str(image->GetFormat()));
        }
    }
    for (auto i = 0u; i < Image2DCube::FaceId::Count; i++)
    {
        const auto &face = image->GetFace(static_cast<Image2DCube::FaceId>(i));
        upload_faces[i] = decode ? &face.EnsureDecoded() : &face;
    }

    RHIImage::Attribute attribute;
    attribute.format = upload_faces[0]->GetFormat();
    attribute.width = image->GetWidth();
    attribute.height = image->GetHeight();
    attribute.usages = RHIImage::ImageUsage::Texture | RHIImage::ImageUsage::TransferDst;
    attribute.type = RHIImage::ImageType::Image2DCube;

    auto rhi_image = CreateImage(attribute, name);

    std::array<const uint8_t *, 6> data;
    for (auto i = 0u; i < Image2DCube::FaceId::Count; i++)
    {
        data[i] = upload_faces[i]->GetRawData();
    }
    rhi_image->UploadFaces(*GetCommandContext(), data);

    return rhi_image;
}

void RHIContext::CheckRHIResourceLeak()
{
#ifndef NDEBUG
    // check for resource leak
    int leaked_count = 0;
    for (const auto &resource : registered_resources_)
    {
        if (!resource.expired())
        {
            const auto &rhi_resource = resource.lock();

            // weak_ptr::lock created an additional ref count, so the actual ref is use_count() - 1
            Log(Error, "Resource leak name {}. ref count {}. address {}", rhi_resource->GetName(),
                resource.use_count() - 1, reinterpret_cast<uint64_t>(rhi_resource.get()));
            Log(Warn, "Allocation stack: {}", rhi_resource->GetDebugStack());

            leaked_count++;
        }
    }

    ASSERT_EQUAL(leaked_count, 0);
#endif
}

bool RHIContext::BeginFrame()
{
    frame_active_ = false;
    frame_memory_.Reset();

    std::vector<std::function<void(void)>> tasks;
    std::swap(before_frame_tasks_, tasks);
    for (const auto &task : tasks)
    {
        task();
    }

    if (!BeginFrameInternal())
    {
        return false;
    }
    frame_active_ = true;

    is_deleting_deferred_resources_ = true;
    deferred_deletion_[frame_index_].DeleteResources();
    is_deleting_deferred_resources_ = false;
    deferred_deletion_outside_frame_.MoveTo(deferred_deletion_[frame_index_]);

    for (auto &task : end_of_render_tasks_[frame_index_])
    {
        task();
    }
    end_of_render_tasks_[frame_index_].clear();

    return true;
}

void RHIContext::EndFrame()
{
    EndFrameInternal();
    frame_active_ = false;

    if (!end_of_frame_tasks_.empty())
    {
        std::vector<std::function<void(void)>> tasks;
        swap(tasks, end_of_frame_tasks_);
        for (auto &task : tasks)
        {
            task();
        }
    }

    // next frame
    frame_index_ = (frame_index_ + 1) % max_frames_in_flight_;

    total_frame_++;
}

RHICommandContext &RHIContext::BeginCommandBuffer()
{
    ASSERT_F(!frame_active_, "BeginCommandBuffer inside a frame; record through the frame's context");
    return BeginCommandBufferInternal();
}

RHICommandContext *RHIContext::GetCommandContext()
{
    ASSERT_F(!executing_graph_, "a graph pass records through its pass context, not RHIContext::GetCommandContext");
    return GetCommandContextInternal();
}

void RHIContext::RecreateBuffer(RHIBuffer::Attribute attribute, const std::string &name,
                                RHIResourceRef<RHIBuffer> &in_out_existing_buffer)
{
    static constexpr size_t BaseSize = 128;

    size_t required_size = attribute.size;
    if (in_out_existing_buffer && in_out_existing_buffer->GetSize() >= required_size)
    {
        return;
    }

    // we enlarge the buffer size by a factor of 2 until it reaches the required_size capacity
    size_t buffer_size = in_out_existing_buffer ? in_out_existing_buffer->GetSize() : BaseSize;
    while (buffer_size < required_size)
    {
        buffer_size *= 2;
    }

    attribute.size = buffer_size;
    in_out_existing_buffer = CreateBuffer(attribute, name);
}

RHIResourceRef<RHIBuffer> RHIContext::CreateUploadStagingBuffer(size_t size)
{
    constexpr uint32_t UploadStagingBufferCapacity = 4 * 1024 * 1024;

    RHIBuffer::Attribute attribute{.size = size,
                                   .usages = RHIBuffer::BufferUsage::TransferSrc,
                                   .mem_properties = RHIMemoryProperty::HostVisible | RHIMemoryProperty::HostCoherent,
                                   .is_dynamic = false,
                                   .dynamic_buffer_capacity = UploadStagingBufferCapacity};
    attribute.is_dynamic = frame_active_ && buffer_manager_->CanSubAllocateDynamicBuffer(attribute);
    return CreateBuffer(attribute, "UploadStagingBuffer");
}

void RHIContext::DeferResourceDeletion(RHIResource *resource)
{
    ASSERT(resource);

    // if we are in the middle of deleting deferred resources, do not lock because it will cause deadlock
    auto &deletion = frame_active_ || is_deleting_deferred_resources_ ? deferred_deletion_[frame_index_]
                                                                      : deferred_deletion_outside_frame_;
    deletion.PushResource(resource, !is_deleting_deferred_resources_);
}

void RHIContext::DeferredDeletion::DeleteResources()
{
    std::scoped_lock<std::mutex> lock(*mutex);

    // to handle recursive deletion, we poll resources until it is empty
    while (!resources.empty())
    {
        std::vector<RHIResource *> resource_to_delete;
        std::swap(resource_to_delete, resources);
        for (auto &resource : resource_to_delete)
        {
#ifndef NDEBUG
            deleted_resources_.emplace(resource->GetId());
#endif
            delete resource;
        }
    }

    ASSERT(resources.empty());

#ifndef NDEBUG
    duplication_guard.clear();
#endif
}

void RHIContext::DeferredDeletion::PushResource(RHIResource *resource, bool should_lock)
{
    if (should_lock)
    {
        mutex->lock();
    }

    resources.emplace_back(resource);

#ifndef NDEBUG
    auto name = resource->GetName();

    ASSERT_F(!duplication_guard.contains(resource), "double deletion of resource {}", name);
    duplication_guard.insert(resource);
#endif

    if (should_lock)
    {
        mutex->unlock();
    }
}

void RHIContext::DeferredDeletion::MoveTo(DeferredDeletion &other)
{
    std::scoped_lock<std::mutex, std::mutex> lock(*mutex, *other.mutex);

    other.resources.insert(other.resources.end(), resources.begin(), resources.end());
    resources.clear();

#ifndef NDEBUG
    other.duplication_guard.merge(duplication_guard);
    duplication_guard.clear();
#endif
}

RHIContext::DeferredDeletion::DeferredDeletion() : mutex(std::make_unique<std::mutex>())
{
}

RHIContext::DeferredDeletion::~DeferredDeletion()
{
    DeleteResources();
}

RHIContext::DeferredDeletion::DeferredDeletion(DeferredDeletion &&other) noexcept
{
    resources = std::move(other.resources);
    mutex = std::move(other.mutex);
#ifndef NDEBUG
    duplication_guard = std::move(other.duplication_guard);
#endif
}

void RHIContext::SetMaxFramesInFlight(unsigned max_frames_in_flight)
{
    // frozen after first init: dynamic buffer sub-allocations bake the count into their size and
    // mapped addresses. a later swap chain recreation may report a different image count (e.g. on
    // device rotation) — per-image resources track the swap chain independently.
    if (max_frames_in_flight_ != 0)
    {
        if (max_frames_in_flight != max_frames_in_flight_)
        {
            Log(Debug, "Keeping frames in flight at {} (requested {})", max_frames_in_flight_, max_frames_in_flight);
        }
        return;
    }

    max_frames_in_flight_ = max_frames_in_flight;
    end_of_render_tasks_.resize(max_frames_in_flight_);
    deferred_deletion_.resize(max_frames_in_flight_);
    frame_stats_.resize(max_frames_in_flight_);
}

void RHIContext::FlushDeferredDeletions()
{
    PROFILE_SCOPE("RHIContext::FlushDeferredDeletions");

    is_deleting_deferred_resources_ = true;

    deferred_deletion_outside_frame_.DeleteResources();

    // a deletion cascades into the current frame's list, so that list goes last
    for (auto i = 1u; i <= max_frames_in_flight_; i++)
    {
        deferred_deletion_[(frame_index_ + i) % max_frames_in_flight_].DeleteResources();
    }

    is_deleting_deferred_resources_ = false;

#ifndef NDEBUG
    // After flushing all deferred deletions (always preceded by WaitForDeviceIdle),
    // no valid code should reference old resources. Clear the set to prevent
    // unbounded growth and false-positive assertions from ID collisions.
    deleted_resources_.clear();
#endif
}

void RHIContext::ReleaseRenderResources()
{
    frame_active_ = false;

    WaitForDeviceIdle();

    // deliberately NOT the sampler/dummy-texture caches: this also runs mid-session (swap chain
    // recreation on rotation, surface loss), where live pipelines still bind those resources
    // through raw pointers. they are released in Cleanup only.
    // nor the ui handler: its texture queue cannot hand ImGui's textures back to the backend while the main thread
    // runs ImGui, and its backend depends on no surface.
}

RHIResourceRef<RHIImage> RHIContext::GetOrCreateDummyTexture(RHIImage::Attribute attribute)
{
    // we don't care about the content of a dummy texture. it is just a place holder.
    attribute.initial_layout = RHIImageLayout::Undefined;
    attribute.width = attribute.height = 1;

    auto found = dummy_textures_.find(attribute);
    if (found != dummy_textures_.end())
    {
        return found->second;
    }

    auto texture = CreateImage(attribute, std::format("DummyTexture_{}", dummy_textures_.size()));
    // a dummy never gets per-use transitions, so it rests in the one layout that satisfies all
    // bindings it can appear in: General when it can be bound as storage, Read otherwise
    const bool has_uav_usage = attribute.usages & RHIImage::ImageUsage::UAV;
    texture->Transition(*GetCommandContext(),
                        {.target_layout = has_uav_usage ? RHIImageLayout::General : RHIImageLayout::Read,
                         .after_stage = RHIPipelineStage::Top,
                         .before_stage = RHIPipelineStage::Bottom});
    dummy_textures_.emplace(attribute, texture);

    return texture;
}
} // namespace sparkle
