#if ENABLE_VULKAN

#include "VulkanContext.h"

#include "VulkanCommandBuffer.h"
#include "VulkanCommon.h"
#include "VulkanDescriptorSetManager.h"
#include "VulkanFunctionLoader.h"
#include "VulkanImage.h"
#include "VulkanSwapChain.h"
#include "application/NativeView.h"
#include "rhi/RHIConfig.h"

#include <algorithm>
#include <array>
#include <format>
#include <span>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace sparkle
{
// buffer device address, descriptor indexing and SPIR-V 1.4, which acceleration structures and ray queries also
// require, are core in Vulkan 1.2
static constexpr std::array RayTracingExtensions = {
    VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME,
    // Required by VK_KHR_acceleration_structure
    VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME};

static VkResult CreateDebugUtilsMessengerExt(VkInstance instance, const VkDebugUtilsMessengerCreateInfoEXT *pCreateInfo,
                                             const VkAllocationCallbacks *pAllocator,
                                             VkDebugUtilsMessengerEXT *pDebugMessenger)
{
    auto func = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
    if (func != nullptr)
    {
        return func(instance, pCreateInfo, pAllocator, pDebugMessenger);
    }

    return VK_ERROR_EXTENSION_NOT_PRESENT;
}

// MoltenVK 1.4.2 reports every attachment whose format cannot blend, even with blending disabled
static bool IsKnownFalsePositive(std::string_view message)
{
    return message.find("Blending is enabled for attachment with format") != std::string_view::npos;
}

static VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
                                                    VkDebugUtilsMessageTypeFlagsEXT messageType,
                                                    const VkDebugUtilsMessengerCallbackDataEXT *pCallbackData, // NOLINT
                                                    void *pUserData)
{
    if (messageSeverity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT &&
        messageType & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT && !IsKnownFalsePositive(pCallbackData->pMessage))
    {
        static_cast<std::atomic<unsigned> *>(pUserData)->fetch_add(1, std::memory_order_relaxed);
    }

    if (messageSeverity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
    {
        Log(Error, "validation error! {}", pCallbackData->pMessage);
    }
    else if (messageSeverity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
    {
        Log(Warn, "validation warning! {}", pCallbackData->pMessage);
    }

#ifndef NDEBUG
    if (messageSeverity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
    {
        ASSERT(false);
    }
#endif

    return VK_FALSE;
}

static void PopulateDebugMessengerCreateInfo(VkDebugUtilsMessengerCreateInfoEXT &createInfo,
                                             std::atomic<unsigned> &issue_count)
{
    createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    createInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT |
                                 VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                 VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    createInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                             VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                             VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    createInfo.pfnUserCallback = DebugCallback;
    createInfo.pUserData = &issue_count;
}

static void DestroyDebugUtilsMessengerExt(VkInstance instance, VkDebugUtilsMessengerEXT debugMessenger,
                                          const VkAllocationCallbacks *pAllocator)
{
    auto func = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
    if (func != nullptr)
    {
        func(instance, debugMessenger, pAllocator);
    }
}

static bool CheckDeviceExtensionSupport(VkPhysicalDevice device, std::span<const char *const> device_extensions)
{
    uint32_t extension_count;
    vkEnumerateDeviceExtensionProperties(device, nullptr, &extension_count, nullptr);

    std::vector<VkExtensionProperties> available_extensions(extension_count);
    vkEnumerateDeviceExtensionProperties(device, nullptr, &extension_count, available_extensions.data());

    Log(Debug, "available device extensions:");

    for (const auto &extension : available_extensions)
    {
        Log(Debug, "\t{}", extension.extensionName);
    }

    std::unordered_set<std::string> required_extensions(device_extensions.begin(), device_extensions.end());

    for (const auto &extension : available_extensions)
    {
        required_extensions.erase(extension.extensionName);
    }

    bool const all_extension_good = required_extensions.empty();
    if (!all_extension_good)
    {
        Log(Warn, "Device extension check failed!");
        for (const auto &missing_extension : required_extensions)
        {
            Log(Warn, "missing: {}", missing_extension.data());
        }
    }

    return all_extension_good;
}

static bool HasDeviceExtension(VkPhysicalDevice device, std::string_view name)
{
    uint32_t extension_count = 0;
    vkEnumerateDeviceExtensionProperties(device, nullptr, &extension_count, nullptr);
    std::vector<VkExtensionProperties> extensions(extension_count);
    vkEnumerateDeviceExtensionProperties(device, nullptr, &extension_count, extensions.data());
    return std::ranges::any_of(extensions, [name](const VkExtensionProperties &extension) {
        return std::string_view(extension.extensionName) == name;
    });
}

template <class T> static T QueryDeviceFeatures(VkPhysicalDevice device, VkStructureType type)
{
    T features{};
    features.sType = type;
    VkPhysicalDeviceFeatures2 device_features{};
    device_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    device_features.pNext = &features;
    vkGetPhysicalDeviceFeatures2(device, &device_features);
    return features;
}

static bool DeviceSupportHardwareRayTracing(VkPhysicalDevice device)
{
    if (!CheckDeviceExtensionSupport(device, RayTracingExtensions))
    {
        return false;
    }

    VkPhysicalDeviceAccelerationStructureFeaturesKHR acceleration_structure_features{};
    acceleration_structure_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;

    VkPhysicalDeviceFeatures2 device_features2{};
    device_features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    device_features2.pNext = &acceleration_structure_features;
    vkGetPhysicalDeviceFeatures2(device, &device_features2);

    VkPhysicalDeviceAccelerationStructurePropertiesKHR acceleration_properties{};
    acceleration_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;

    VkPhysicalDeviceProperties2 device_properties{};
    device_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    device_properties.pNext = &acceleration_properties;

    vkGetPhysicalDeviceProperties2(device, &device_properties);

    Log(Debug, "Acceleration structure buffer alignment {}",
        acceleration_properties.minAccelerationStructureScratchOffsetAlignment);

    return acceleration_structure_features.accelerationStructure != 0;
}

static bool IsDeviceSuitable(VkPhysicalDevice device, VkSurfaceKHR surface,
                             std::span<const char *const> deviceExtensions, bool require_surface)
{
    VkPhysicalDeviceProperties device_properties;
    vkGetPhysicalDeviceProperties(device, &device_properties);

    VkPhysicalDeviceFeatures device_features;
    vkGetPhysicalDeviceFeatures(device, &device_features);

    const bool api_version_supported = device_properties.apiVersion >= ApiVersion;

    QueueFamilyIndices const indices = FindQueueFamilies(device, surface);

    bool const extensions_supported = CheckDeviceExtensionSupport(device, deviceExtensions);

    bool swap_chain_adequate = !require_surface;
    if (extensions_supported && require_surface)
    {
        SwapChainSupportDetails const swap_chain_support = QuerySwapChainSupport(device, surface);
        swap_chain_adequate = !swap_chain_support.formats.empty() && !swap_chain_support.presentModes.empty();
    }

    bool is_suitable = false;
    std::string fail_reason;
    if (!api_version_supported)
    {
        fail_reason = std::format("Vulkan {}.{} required, device supports {}.{}", VK_API_VERSION_MAJOR(ApiVersion),
                                  VK_API_VERSION_MINOR(ApiVersion), VK_API_VERSION_MAJOR(device_properties.apiVersion),
                                  VK_API_VERSION_MINOR(device_properties.apiVersion));
    }
    else if (!indices.IsComplete())
    {
        fail_reason = "Queue family incomplete";
    }
    else if (!extensions_supported)
    {
        fail_reason = "Extension missing";
    }
    else if (require_surface && !swap_chain_adequate)
    {
        fail_reason = "Swap chain not adequate";
    }
    else if (device_features.samplerAnisotropy == 0)
    {
        fail_reason = "Anisotropy sampling not supported";
    }
    else if (device_features.independentBlend == 0)
    {
        fail_reason = "Independent blend not supported";
    }
    else
    {
        is_suitable = true;
    }

    if (is_suitable)
    {
        Log(Info, "Checking device [{}]: OK!", device_properties.deviceName);
    }
    else
    {
        Log(Info, "Checking device [{}]: Failed! {}", device_properties.deviceName, fail_reason.data());
    }

    return is_suitable;
}

VulkanContext::VulkanContext(VulkanRHI *in_rhi) : rhi_(in_rhi)
{
    if (!rhi_->IsHeadless())
    {
        device_extensions_.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }

    descriptor_set_manager_ = std::make_unique<VulkanDescriptorSetManager>();
}

VulkanContext::~VulkanContext() = default;

void VulkanContext::SetupDebugMessenger()
{
    if (!enable_validation_)
    {
        return;
    }

    VkDebugUtilsMessengerCreateInfoEXT create_info;
    PopulateDebugMessengerCreateInfo(create_info, validation_issue_count_);

    CHECK_VK_ERROR(CreateDebugUtilsMessengerExt(instance_, &create_info, nullptr, &debug_messenger_));
}

bool VulkanContext::Init()
{
    if (!VulkanFunctionLoader::Init())
    {
        return false;
    }

    if (!CreateInstance())
    {
        return false;
    }

    SetupDebugMessenger();

    if (!RecreateSurface())
    {
        return false;
    }
    if (!PickPhysicalDevice())
    {
        return false;
    }
    if (!CreateLogicalDevice())
    {
        return false;
    }

    SetupMemoryAllocator();
    CreateCommandPool();
    descriptor_set_manager_->Init();
    rhi_->CreateBackBuffer();

    return true;
}

void VulkanContext::Cleanup()
{
    // safe to free unconditionally: the RHI waits for device idle before cleanup
    while (!pending_command_buffer_resources_.empty())
    {
        pending_command_buffer_resources_.pop();
    }

    vmaDestroyAllocator(allocator_);

    vkDestroyCommandPool(device_, command_pool_, nullptr);
    descriptor_set_manager_->Cleanup();
    vkDestroyDevice(device_, nullptr);

    DestroySurface();

    if (enable_validation_)
    {
        DestroyDebugUtilsMessengerExt(instance_, debug_messenger_, nullptr);
    }
    vkDestroyInstance(instance_, nullptr);
}

void VulkanContext::ReleaseRenderResources()
{
    ASSERT_F(command_context_ != &frame_command_context_, "render resources are released inside a frame");
    ASSERT(upload_replays_.empty());
    // the device is idle
    submitted_upload_replays_.clear();

    if (!command_buffers_.empty())
    {
        vkFreeCommandBuffers(device_, command_pool_, static_cast<uint32_t>(command_buffers_.size()),
                             command_buffers_.data());
        command_buffers_.resize(0);
    }

    for (auto &image_available_semaphore : image_acquire_semaphores_per_image_)
    {
        vkDestroySemaphore(device_, image_available_semaphore, nullptr);
    }

    for (auto &commands_finish_semaphore : commands_finish_semaphores_per_image_)
    {
        vkDestroySemaphore(device_, commands_finish_semaphore, nullptr);
    }

    // if we have one valid fence, then we should have all of them valid
    if (!queue_finish_fences_.empty() && queue_finish_fences_[0])
    {
        vkResetFences(device_, static_cast<unsigned>(queue_finish_fences_.size()), queue_finish_fences_.data());
    }

    for (auto &in_flight_fence : queue_finish_fences_)
    {
        vkDestroyFence(device_, in_flight_fence, nullptr);
    }

    image_acquire_semaphores_per_image_.clear();
    commands_finish_semaphores_per_image_.clear();
    queue_finish_fences_.clear();
    queue_finish_fences_for_image_.clear();
    acquire_semaphores_in_use_.clear();
    next_acquire_semaphore_index_ = 0;

    swap_chain_ = nullptr;
}

bool VulkanContext::RecreateSurface()
{
    if (rhi_->IsHeadless())
    {
        DestroySurface();
        surface_ = VK_NULL_HANDLE;
        Log(Info, "Headless mode: skip Vulkan surface creation");
        return true;
    }

    // the swap chain must not outlive the surface it was created on
    if (swap_chain_)
    {
        CHECK_VK_ERROR(vkDeviceWaitIdle(device_));
        swap_chain_ = nullptr;
    }

    DestroySurface();
    const bool success = rhi_->GetHardwareInterface()->CreateVulkanSurface(instance_, static_cast<void *>(&surface_));
    if (!success)
    {
        Log(Info, "Vulkan surface creation deferred until a native window is available");
        return false;
    }

    ASSERT(surface_);
    Log(Debug, "Vulkan surface created");

    return true;
}

void VulkanContext::DestroySurface()
{
    if (surface_)
    {
        vkDestroySurfaceKHR(instance_, surface_, nullptr);
        surface_ = VK_NULL_HANDLE;
        Log(Debug, "Vulkan surface destroyed");
    }
}

bool VulkanContext::BeginFrame()
{
    auto frame_index = rhi_->GetFrameIndex();

    if (rhi_->IsHeadless())
    {
        CHECK_VK_ERROR(vkWaitForFences(device_, 1, &queue_finish_fences_[frame_index], VK_TRUE, UINT64_MAX));
        CHECK_VK_ERROR(vkResetFences(device_, 1, &queue_finish_fences_[frame_index]));

        BeginFrameCommandBuffer(frame_index);
        return true;
    }

    if (!swap_chain_)
    {
        return false;
    }

    // the per-image fence waits below are not enough when the swap chain holds more images than frames in flight
    CHECK_VK_ERROR(vkWaitForFences(device_, 1, &queue_finish_fences_[frame_index], VK_TRUE, UINT64_MAX));

    while (true)
    {
        // only a successful acquire signals its semaphore, so only it moves on to the next one
        VkSemaphore acquire_semaphore = image_acquire_semaphores_per_image_[next_acquire_semaphore_index_];

        const auto acquire_result = swap_chain_->AcquireImage(acquire_semaphore);
        if (acquire_result == VK_SUCCESS || acquire_result == VK_SUBOPTIMAL_KHR)
        {
            next_acquire_semaphore_index_ =
                (next_acquire_semaphore_index_ + 1) % image_acquire_semaphores_per_image_.size();
            // Store which semaphore we're using for this frame
            acquire_semaphores_in_use_[frame_index] = acquire_semaphore;
            break;
        }

        if (acquire_result == VK_ERROR_SURFACE_LOST_KHR)
        {
            Log(Info, "Vulkan surface lost while acquiring an image. Waiting for a new native window...");
            return false;
        }

        if (acquire_result != VK_ERROR_OUT_OF_DATE_KHR)
        {
            CHECK_VK_ERROR(acquire_result);
            return false;
        }

        if (!rhi_->GetHardwareInterface()->CanRender())
        {
            return false;
        }

        Log(Info, "swap chain out of date on image acquisition. recreating...");

        // nothing is recorded for this frame yet, so this is a safe point for a full recreation.
        // it also replaces the semaphore pool we are drawing from, hence the retry loop.
        rhi_->RecreateSwapChain();
    }

    auto image_index = swap_chain_->GetCurrentImageIndex();

    // if we want to render to an image, the last command buffer that renders to it should be finished
    if (queue_finish_fences_for_image_[image_index] != VK_NULL_HANDLE)
    {
        CHECK_VK_ERROR(vkWaitForFences(device_, 1, &queue_finish_fences_for_image_[image_index], VK_TRUE, UINT64_MAX));
    }
    queue_finish_fences_for_image_[image_index] = queue_finish_fences_[frame_index];

    BeginFrameCommandBuffer(frame_index);
    return true;
}

void VulkanContext::BeginFrameCommandBuffer(unsigned frame_index)
{
    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = 0;
    begin_info.pInheritanceInfo = nullptr;

    CHECK_VK_ERROR(vkBeginCommandBuffer(command_buffers_[frame_index], &begin_info));

    frame_command_context_.Begin(command_buffers_[frame_index]);
    command_context_ = &frame_command_context_;
}

VkCommandBuffer VulkanContext::EndFrameCommandBuffer()
{
    VkCommandBuffer command_buffer = frame_command_context_.GetCommandBuffer();
    frame_command_context_.End();
    command_context_ = nullptr;
    CHECK_VK_ERROR(vkEndCommandBuffer(command_buffer));
    return command_buffer;
}

void VulkanContext::SubmitUploadReplays()
{
    submitted_upload_replays_.clear();
    if (upload_replays_.empty())
    {
        return;
    }

    {
        OneShotCommandBufferScope scope;
        for (const auto &replay : upload_replays_)
        {
            RHICast<VulkanImage>(replay.image.get())->RecordUploadCopy(scope.GetCommandContext(), replay.staging.get());
        }
    }
    Log(Debug, "copied {} uploads again after their frame", upload_replays_.size());
    submitted_upload_replays_ = std::exchange(upload_replays_, {});
}

void VulkanContext::ReleaseFinishedCommandBufferResources()
{
    while (!pending_command_buffer_resources_.empty() && pending_command_buffer_resources_.front().Finished())
    {
        pending_command_buffer_resources_.pop();
    }
}

VkResult VulkanContext::EndFrame()
{
    auto frame_index = rhi_->GetFrameIndex();

    if (rhi_->IsHeadless())
    {
        VkCommandBuffer command_buffer = EndFrameCommandBuffer();

        VkSubmitInfo submit_info{};
        submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit_info.commandBufferCount = 1;
        submit_info.pCommandBuffers = &command_buffer;

        CHECK_VK_ERROR(vkQueueSubmit(graphics_queue_, 1, &submit_info, queue_finish_fences_[frame_index]));
        SubmitUploadReplays();

        ReleaseFinishedCommandBufferResources();

        return VK_SUCCESS;
    }

    auto image_index = swap_chain_->GetCurrentImageIndex();
    auto back_buffer_color = swap_chain_->GetImage(image_index);

    back_buffer_color->Transition(frame_command_context_, {.target_layout = RHIImageLayout::Present,
                                                           .after_stage = RHIPipelineStage::ColorOutput,
                                                           .before_stage = RHIPipelineStage::Bottom});

    VkCommandBuffer command_buffer = EndFrameCommandBuffer();

    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;

    // Color output should wait for the swap chain image to be ready
    // Commands before that are free to fire
    VkSemaphore wait_semaphores[] = {acquire_semaphores_in_use_[frame_index]};
    VkPipelineStageFlags wait_stages[] = {static_cast<VkPipelineStageFlags>(AcquireWaitStage)};
    submit_info.waitSemaphoreCount = 1;
    submit_info.pWaitSemaphores = wait_semaphores;
    submit_info.pWaitDstStageMask = wait_stages;

    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &command_buffer;

    // Use per-image semaphore for signaling to avoid conflicts with vsync
    VkSemaphore signal_semaphores[] = {commands_finish_semaphores_per_image_[image_index]};
    submit_info.signalSemaphoreCount = 1;
    submit_info.pSignalSemaphores = signal_semaphores;

    vkResetFences(device_, 1, &queue_finish_fences_[frame_index]);
    CHECK_VK_ERROR(vkQueueSubmit(graphics_queue_, 1, &submit_info, queue_finish_fences_[frame_index]));
    SubmitUploadReplays();

    VkPresentInfoKHR present_info{};
    present_info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;

    present_info.waitSemaphoreCount = 1;
    present_info.pWaitSemaphores = signal_semaphores;

    VkSwapchainKHR swap_chains[] = {swap_chain_->GetSwapchain()};
    uint32_t image_indices[] = {image_index};
    present_info.swapchainCount = 1;
    present_info.pSwapchains = swap_chains;
    present_info.pImageIndices = image_indices;
    present_info.pResults = nullptr;

    const VkResult result = vkQueuePresentKHR(present_queue_, &present_info);

    ReleaseFinishedCommandBufferResources();

    return result;
}

void VulkanContext::InitRenderResources()
{
    ASSERT(command_buffers_.empty());

    command_buffers_.resize(rhi_->GetMaxFramesInFlight());

    VkCommandBufferAllocateInfo alloc_info{};
    alloc_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc_info.commandPool = command_pool_;
    alloc_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc_info.commandBufferCount = static_cast<uint32_t>(command_buffers_.size());

    CHECK_VK_ERROR(vkAllocateCommandBuffers(device_, &alloc_info, command_buffers_.data()));

    queue_finish_fences_.resize(rhi_->GetMaxFramesInFlight());

    VkFenceCreateInfo fence_info{};
    fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    for (auto &fence : queue_finish_fences_)
    {
        CHECK_VK_ERROR(vkCreateFence(device_, &fence_info, nullptr, &fence));
    }

    if (rhi_->IsHeadless())
    {
        return;
    }

    // the swap chain image count can differ from the (frozen) frames-in-flight count after a
    // swap chain recreation, e.g. on device rotation
    const uint32_t swapchain_image_count = swap_chain_->GetSwapChainImageCount();

    // Create more acquire semaphores than swapchain images to avoid reuse conflicts
    const uint32_t acquire_semaphore_count = swapchain_image_count * 2;
    image_acquire_semaphores_per_image_.resize(acquire_semaphore_count);

    acquire_semaphores_in_use_.resize(rhi_->GetMaxFramesInFlight(), VK_NULL_HANDLE);
    commands_finish_semaphores_per_image_.resize(swapchain_image_count);
    queue_finish_fences_for_image_.resize(swapchain_image_count);

    VkSemaphoreCreateInfo semaphore_info{};
    semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    for (auto &semaphore : image_acquire_semaphores_per_image_)
    {
        CHECK_VK_ERROR(vkCreateSemaphore(device_, &semaphore_info, nullptr, &semaphore));
    }

    for (auto &semaphore : commands_finish_semaphores_per_image_)
    {
        CHECK_VK_ERROR(vkCreateSemaphore(device_, &semaphore_info, nullptr, &semaphore));
    }

    std::ranges::fill(queue_finish_fences_for_image_, VK_NULL_HANDLE);
}

bool VulkanContext::CheckValidationLayerSupport()
{
    uint32_t layer_count;
    vkEnumerateInstanceLayerProperties(&layer_count, nullptr);

    std::vector<VkLayerProperties> available_layers(layer_count);
    vkEnumerateInstanceLayerProperties(&layer_count, available_layers.data());

#ifndef NDEBUG
    Log(Debug, "available validation layers:");
    for (const auto &layer_properties : available_layers)
    {
        Log(Debug, "\t{}", layer_properties.layerName);
    }
#endif

    std::unordered_set<std::string> required_validation_layers(validation_layers_.begin(), validation_layers_.end());

    for (const auto &layer_properties : available_layers)
    {
        required_validation_layers.erase(layer_properties.layerName);
    }

    return required_validation_layers.empty();
}

bool VulkanContext::CheckInstanceExtensionSupport()
{
    uint32_t extension_count = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &extension_count, nullptr);

    std::vector<VkExtensionProperties> extensions(extension_count);

    vkEnumerateInstanceExtensionProperties(nullptr, &extension_count, extensions.data());

#ifndef NDEBUG
    Log(Debug, "available instance extensions:");
    for (const auto &extension : extensions)
    {
        Log(Debug, "\t{}", extension.extensionName);
    }
#endif

    return true;
}

void VulkanContext::BeginCommandBuffer()
{
    if (command_context_ != nullptr)
    {
        return;
    }

    ASSERT_F(!temporary_command_buffer_, "A temporary command buffer is active, should not begin another one");

    // resources released in this scope land in the current frame slot's deferred-deletion
    // bucket, which empties at the next BeginFrame regardless of this scope's own fence;
    // block that frame on the fence so the deletions stay safe
    temporary_command_buffer_.emplace(true);
    command_context_ = &temporary_command_buffer_->GetCommandContext();
}

void VulkanContext::SubmitCommandBuffer()
{
    if (command_context_ == nullptr)
    {
        return;
    }

    ASSERT_F(temporary_command_buffer_, "No active command buffer to submit");

    command_context_ = nullptr;
    temporary_command_buffer_.reset();
}

void VulkanContext::SetupMemoryAllocator()
{
    VmaAllocatorCreateInfo allocator_info = {};
    allocator_info.vulkanApiVersion = ApiVersion;
    if (rhi_->SupportsHardwareRayTracing())
    {
        allocator_info.flags |= VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    }
    allocator_info.physicalDevice = physical_device_;
    allocator_info.device = device_;
    allocator_info.instance = instance_;

#if VULKAN_USE_VOLK
    VmaVulkanFunctions functions;
    // function pointers have been fetched by volk, just use them
    vmaImportVulkanFunctionsFromVolk(&allocator_info, &functions);
    allocator_info.pVulkanFunctions = &functions;
#endif
    vmaCreateAllocator(&allocator_info, &allocator_);
}

bool VulkanContext::PickPhysicalDevice()
{
    uint32_t device_count = 0;
    vkEnumeratePhysicalDevices(instance_, &device_count, nullptr);

    ASSERT_F(device_count != 0, "failed to find GPUs with Vulkan support!");
    if (device_count == 0)
    {
        return false;
    }

    std::vector<VkPhysicalDevice> devices(device_count);
    vkEnumeratePhysicalDevices(instance_, &device_count, devices.data());

    for (const auto &device : devices)
    {
        // always enable ray tracing when we can
        bool can_enable_ray_tracing = DeviceSupportHardwareRayTracing(device);
        auto device_extensions = device_extensions_;
        if (can_enable_ray_tracing)
        {
            device_extensions.insert(device_extensions.end(), RayTracingExtensions.begin(), RayTracingExtensions.end());
        }

        if (IsDeviceSuitable(device, GetSurface(), device_extensions, !rhi_->IsHeadless()))
        {
            physical_device_ = device;
            enable_ray_tracing_ = can_enable_ray_tracing;
            device_extensions_ = std::move(device_extensions);
            // a device that exposes the portability subset requires it enabled
            if (HasDeviceExtension(device, "VK_KHR_portability_subset"))
            {
                device_extensions_.push_back("VK_KHR_portability_subset");
            }

            VkPhysicalDeviceProperties device_properties;
            vkGetPhysicalDeviceProperties(physical_device_, &device_properties);
            min_buffer_offset_alignment_ =
                std::max({min_buffer_offset_alignment_,
                          static_cast<uint32_t>(device_properties.limits.minUniformBufferOffsetAlignment),
                          static_cast<uint32_t>(device_properties.limits.minStorageBufferOffsetAlignment)});

            QuerySubgroupQuadSupport();
            QueryTimestampSupport();
            QueryOptionalDeviceFeatures();

            break;
        }
    }

    ASSERT_F(physical_device_ != VK_NULL_HANDLE, "failed to find a suitable GPU!");
    return physical_device_ != VK_NULL_HANDLE;
}

bool VulkanContext::CreateInstance()
{
    if (rhi_->GetConfig().enable_validation)
    {
        if (CheckValidationLayerSupport())
        {
            enable_validation_ = true;
        }
        else
        {
            Log(Warn, "validation layers requested, but not available!");
        }
    }

    VkApplicationInfo app_info{};
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "Sparkle";
    app_info.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    app_info.pEngineName = "Sparkle";
    app_info.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    app_info.apiVersion = ApiVersion;

    GetRequiredInstanceExtensions();
    CheckInstanceExtensionSupport();

    VkInstanceCreateInfo create_info{};
    create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create_info.pApplicationInfo = &app_info;
    create_info.enabledExtensionCount = static_cast<uint32_t>(instance_extensions_.size());
    create_info.ppEnabledExtensionNames = instance_extensions_.data();

    std::vector<VkLayerSettingEXT> layer_settings;

#if PLATFORM_MACOS
    create_info.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;

    const int use_metal_argument_buffers = 1;
    layer_settings.push_back({"MoltenVK", "MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS", VK_LAYER_SETTING_TYPE_INT32_EXT, 1,
                              &use_metal_argument_buffers});
#ifndef NDEBUG
    const int mvk_debug_value = 1;
    const int mvk_log_level = 2;
    layer_settings.push_back({"MoltenVK", "MVK_CONFIG_DEBUG", VK_LAYER_SETTING_TYPE_INT32_EXT, 1, &mvk_debug_value});
    layer_settings.push_back({"MoltenVK", "MVK_CONFIG_LOG_LEVEL", VK_LAYER_SETTING_TYPE_INT32_EXT, 1, &mvk_log_level});
#endif
#endif // PLATFORM_MACOS

    if (enable_validation_ && rhi_->GetConfig().enable_sync_validation)
    {
        static constexpr VkBool32 ValidateSync = VK_TRUE;
        layer_settings.push_back(
            {validation_layers_.front(), "validate_sync", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &ValidateSync});
        enable_sync_validation_ = true;
        Log(Info, "Vulkan synchronization validation enabled");
    }

    const VkLayerSettingsCreateInfoEXT layer_settings_create_info = {
        .sType = VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT,
        .pNext = nullptr,
        .settingCount = static_cast<uint32_t>(layer_settings.size()),
        .pSettings = layer_settings.data(),
    };
    if (!layer_settings.empty())
    {
        create_info.pNext = &layer_settings_create_info;
    }

    if (enable_validation_)
    {
        create_info.enabledLayerCount = static_cast<uint32_t>(validation_layers_.size());
        create_info.ppEnabledLayerNames = validation_layers_.data();
    }
    else
    {
        create_info.enabledLayerCount = 0;
    }

    auto result = vkCreateInstance(&create_info, nullptr, &instance_);
    auto success = result == VK_SUCCESS;
    ASSERT_F(success, "{}", static_cast<int>(result));

    if (success)
    {
        VulkanFunctionLoader::LoadInstance(instance_);

        // skip labels and names rather than call a command the loader did not resolve
        supports_debug_utils_ = supports_debug_utils_ && vkCmdBeginDebugUtilsLabelEXT != nullptr &&
                                vkCmdEndDebugUtilsLabelEXT != nullptr && vkSetDebugUtilsObjectNameEXT != nullptr;
    }
    return success;
}

void VulkanContext::QuerySubgroupQuadSupport()
{
    VkPhysicalDeviceSubgroupProperties subgroup_properties{};
    subgroup_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
    VkPhysicalDeviceProperties2 properties2{};
    properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties2.pNext = &subgroup_properties;
    vkGetPhysicalDeviceProperties2(physical_device_, &properties2);

    supports_subgroup_quad_ops_ = (subgroup_properties.supportedOperations & VK_SUBGROUP_FEATURE_QUAD_BIT) != 0u &&
                                  (subgroup_properties.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) != 0u;
}

void VulkanContext::QueryTimestampSupport()
{
    uint32_t queue_family_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical_device_, &queue_family_count, nullptr);
    std::vector<VkQueueFamilyProperties> queue_families(queue_family_count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical_device_, &queue_family_count, queue_families.data());

    const auto graphics_family = FindQueueFamilies(physical_device_, surface_).graphicsFamily;
    timestamp_valid_bits_ = queue_families[graphics_family].timestampValidBits;
}

void VulkanContext::QueryOptionalDeviceFeatures()
{
    // the android emulator (gfxstream over llvmpipe) emulates compressed formats by decoding them when it
    // intercepts vkCmdPipelineBarrier; its vkCmdPipelineBarrier2 skips the decode (fixed in gfxstream 9068c3aa)
    VkPhysicalDeviceProperties device_properties;
    vkGetPhysicalDeviceProperties(physical_device_, &device_properties);
    compressed_image_barriers_need_sync1_ =
        FRAMEWORK_ANDROID && std::string_view(device_properties.deviceName).find("llvmpipe") != std::string_view::npos;

    // MoltenVK ends the Metal render pass at a by-region input attachment barrier and begins another, which stores and
    // reloads the attachments (MVKCmdPipelineBarrier::encode)
    VkPhysicalDeviceDriverProperties driver_properties{};
    driver_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
    VkPhysicalDeviceProperties2 device_properties2{};
    device_properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    device_properties2.pNext = &driver_properties;
    vkGetPhysicalDeviceProperties2(physical_device_, &device_properties2);
    keeps_memoryless_across_pixel_local_barrier_ = driver_properties.driverID != VK_DRIVER_ID_MOLTENVK;

    // MoltenVK on the Apple Paravirtual device (hosted macOS CI runners) can lose a texture uploaded in the frame that
    // creates it, from that frame's first render pass on; a copy submitted after that frame is kept
    const auto upload_replay = rhi_->GetConfig().upload_replay;
    replay_uploads_ = upload_replay == RHIConfig::UploadReplay::On ||
                      (upload_replay == RHIConfig::UploadReplay::Auto &&
                       std::string_view(device_properties.deviceName) == "Apple Paravirtual device");
    if (replay_uploads_)
    {
        Log(Info, "uploads into new read-only textures are copied again after their frame");
    }

    supports_astc_hdr_ = QueryDeviceFeatures<VkPhysicalDeviceVulkan13Features>(
                             physical_device_, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES)
                             .textureCompressionASTC_HDR == VK_TRUE;

    supports_dynamic_rendering_local_read_ =
        HasDeviceExtension(physical_device_, VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME) &&
        QueryDeviceFeatures<VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR>(
            physical_device_, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR)
                .dynamicRenderingLocalRead == VK_TRUE;
    if (supports_dynamic_rendering_local_read_)
    {
        device_extensions_.push_back(VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME);
    }
}

bool VulkanContext::SupportsLazilyAllocatedImage(VkFormat format, VkImageUsageFlags usage) const
{
    VkImageCreateInfo image_info{};
    image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = format;
    image_info.extent = {.width = 1, .height = 1, .depth = 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = usage;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkDeviceImageMemoryRequirements requirements_info{};
    requirements_info.sType = VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS;
    requirements_info.pCreateInfo = &image_info;
    VkMemoryRequirements2 requirements{};
    requirements.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
    vkGetDeviceImageMemoryRequirements(device_, &requirements_info, &requirements);

    VkPhysicalDeviceMemoryProperties memory_properties;
    vkGetPhysicalDeviceMemoryProperties(physical_device_, &memory_properties);
    for (auto type = 0u; type < memory_properties.memoryTypeCount; type++)
    {
        if ((requirements.memoryRequirements.memoryTypeBits & (1u << type)) != 0u &&
            (memory_properties.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) != 0u)
        {
            return true;
        }
    }
    return false;
}

bool VulkanContext::CreateLogicalDevice()
{
    QueueFamilyIndices const indices = FindQueueFamilies(physical_device_, surface_);

    std::vector<VkDeviceQueueCreateInfo> queue_create_infos;
    std::unordered_set<uint32_t> const unique_queue_families = {indices.graphicsFamily, indices.presentFamily};

    float const queue_priority = 1.0f;
    for (uint32_t const queue_family : unique_queue_families)
    {
        VkDeviceQueueCreateInfo queue_create_info{};
        queue_create_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queue_create_info.queueFamilyIndex = queue_family;
        queue_create_info.queueCount = 1;
        queue_create_info.pQueuePriorities = &queue_priority;
        queue_create_infos.push_back(queue_create_info);
    }

    VkDeviceCreateInfo create_info{};
    create_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;

    create_info.queueCreateInfoCount = static_cast<uint32_t>(queue_create_infos.size());
    create_info.pQueueCreateInfos = queue_create_infos.data();

    VkPhysicalDeviceFeatures supported_features{};
    vkGetPhysicalDeviceFeatures(physical_device_, &supported_features);

    VkPhysicalDeviceFeatures device_features{};
    device_features.samplerAnisotropy = VK_TRUE;
    // per-slot write masks of attachments a merged render graph pass does not write
    device_features.independentBlend = VK_TRUE;
    // DXC-compiled shaders (NRD) access storage images without format decorations; without these
    // features such reads are undefined (Adreno returns zeros) with no validation-layer diagnostic
    device_features.shaderStorageImageReadWithoutFormat = supported_features.shaderStorageImageReadWithoutFormat;
    device_features.shaderStorageImageWriteWithoutFormat = supported_features.shaderStorageImageWriteWithoutFormat;
    create_info.pEnabledFeatures = &device_features;

    create_info.enabledExtensionCount = static_cast<uint32_t>(device_extensions_.size());
    create_info.ppEnabledExtensionNames = device_extensions_.data();

    Log(Info, "enabled device extensions:");
    for (const auto &extension : device_extensions_)
    {
        Log(Info, "\t{}", extension);
    }

    VkPhysicalDeviceVulkan12Features enabled_vulkan12_features{};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR enabled_acceleration_structure_features{};
    VkPhysicalDeviceRayQueryFeaturesKHR enabled_ray_query_features{};
    VkPhysicalDeviceRobustness2FeaturesEXT enabled_robustness_features{};
    VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR enabled_local_read_features{};

    VkPhysicalDeviceVulkan13Features enabled_vulkan13_features{};
    enabled_vulkan13_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    enabled_vulkan13_features.dynamicRendering = VK_TRUE;
    enabled_vulkan13_features.synchronization2 = VK_TRUE;
    enabled_vulkan13_features.textureCompressionASTC_HDR = supports_astc_hdr_ ? VK_TRUE : VK_FALSE;
    ChainVkStructurePtr(create_info, enabled_vulkan13_features);

    if (supports_dynamic_rendering_local_read_)
    {
        enabled_local_read_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR;
        enabled_local_read_features.dynamicRenderingLocalRead = VK_TRUE;
        ChainVkStructurePtr(create_info, enabled_local_read_features);
    }

    if (rhi_->SupportsHardwareRayTracing())
    {
        enabled_vulkan12_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        enabled_vulkan12_features.bufferDeviceAddress = VK_TRUE;
        enabled_vulkan12_features.descriptorBindingPartiallyBound = VK_TRUE;
        enabled_vulkan12_features.runtimeDescriptorArray = VK_TRUE;
        enabled_vulkan12_features.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        enabled_vulkan12_features.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
        ChainVkStructurePtr(create_info, enabled_vulkan12_features);

        enabled_acceleration_structure_features.sType =
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
        enabled_acceleration_structure_features.accelerationStructure = VK_TRUE;
        enabled_acceleration_structure_features.descriptorBindingAccelerationStructureUpdateAfterBind = VK_TRUE;
        ChainVkStructurePtr(create_info, enabled_acceleration_structure_features);

        enabled_ray_query_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
        enabled_ray_query_features.rayQuery = VK_TRUE;
        ChainVkStructurePtr(create_info, enabled_ray_query_features);

        enabled_robustness_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
        enabled_robustness_features.nullDescriptor = VK_TRUE;
        ChainVkStructurePtr(create_info, enabled_robustness_features);
    }

    auto success = vkCreateDevice(physical_device_, &create_info, nullptr, &device_) == VK_SUCCESS;
    ASSERT(success);

    if (success)
    {
        VulkanFunctionLoader::LoadDevice(device_);

        vkGetDeviceQueue(device_, indices.graphicsFamily, 0, &graphics_queue_);
        vkGetDeviceQueue(device_, indices.presentFamily, 0, &present_queue_);
    }

    return success;
}

void VulkanContext::CreateCommandPool()
{
    QueueFamilyIndices const queue_family_indices = FindQueueFamilies(physical_device_, surface_);

    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.queueFamilyIndex = queue_family_indices.graphicsFamily;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;

    CHECK_VK_ERROR(vkCreateCommandPool(device_, &pool_info, nullptr, &command_pool_));
}

// extensions of the loader, the driver and the implicit layers
static bool IsInstanceExtensionAvailable(std::string_view name)
{
    uint32_t extension_count = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &extension_count, nullptr);
    std::vector<VkExtensionProperties> extensions(extension_count);
    vkEnumerateInstanceExtensionProperties(nullptr, &extension_count, extensions.data());

    return std::ranges::any_of(extensions, [name](const VkExtensionProperties &extension) {
        return std::string_view(extension.extensionName) == name;
    });
}

void VulkanContext::GetRequiredInstanceExtensions()
{
    std::vector<const char *> required_extensions;
    if (!rhi_->IsHeadless())
    {
        rhi_->GetHardwareInterface()->GetVulkanRequiredExtensions(required_extensions);
    }

    for (const auto *required_extension : required_extensions)
    {
        instance_extensions_.push_back(required_extension);
    }

    // labels and object names show up in captures and tools without validation too
    supports_debug_utils_ = enable_validation_ || IsInstanceExtensionAvailable(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    if (supports_debug_utils_)
    {
        instance_extensions_.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }

#if PLATFORM_MACOS
    // Required on macOS regardless of headless mode, since CreateInstance always
    // sets VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR.
    instance_extensions_.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);

    // Only add VK_EXT_layer_settings if the loader exposes it.
    if (IsInstanceExtensionAvailable(VK_EXT_LAYER_SETTINGS_EXTENSION_NAME))
    {
        instance_extensions_.push_back(VK_EXT_LAYER_SETTINGS_EXTENSION_NAME);
    }
#endif

    Log(Info, "enabled instance extensions:");
    for (const auto *instance_extension : instance_extensions_)
    {
        Log(Info, "\t{}", instance_extension);
    }
}

void VulkanContext::SetDebugInfo(uint64_t objectHandle, VkObjectType objectType, const char *name)
{
    if (!supports_debug_utils_)
    {
        return;
    }

    VkDebugUtilsObjectNameInfoEXT name_info = {};
    name_info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
    name_info.objectType = objectType;
    name_info.objectHandle = objectHandle;
    name_info.pObjectName = name;

    vkSetDebugUtilsObjectNameEXT(device_, &name_info);
}

void VulkanContext::RecreateSwapChain()
{
    if (rhi_->IsHeadless())
    {
        return;
    }

    // a surface can back only one swap chain at a time; the caller must destroy the old one first
    ASSERT(!swap_chain_);

    swap_chain_ = std::make_unique<VulkanSwapChain>();
}
} // namespace sparkle

#endif
