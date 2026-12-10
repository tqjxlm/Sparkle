#include "application/TestCase.h"

#include "application/AppFramework.h"
#include "core/task/TaskManager.h"
#include "rhi/RHI.h"

#include <array>
#include <atomic>
#include <numeric>

namespace sparkle
{
namespace
{
class SparseBindingsComputeShader : public RHIShaderInfo
{
    REGISTGER_SHADER(SparseBindingsComputeShader, RHIShaderStage::Compute, "shaders/utilities/sparse_bindings.cs.slang")

    BEGIN_SHADER_RESOURCE_TABLE(RHIShaderResourceTable)

    USE_SHADER_RESOURCE(unusedBuffer, RHIShaderResourceReflection::ResourceType::StorageBuffer)
    USE_SHADER_RESOURCE(inputBuffer, RHIShaderResourceReflection::ResourceType::StorageBuffer)
    USE_SHADER_RESOURCE(outputBuffer, RHIShaderResourceReflection::ResourceType::StorageBuffer)
    USE_SHADER_RESOURCE(ubo, RHIShaderResourceReflection::ResourceType::UniformBuffer)
    // the shader does not declare it at all
    USE_SHADER_RESOURCE(cppOnlyBuffer, RHIShaderResourceReflection::ResourceType::StorageBuffer)

    END_SHADER_RESOURCE_TABLE

public:
    struct UniformBufferData
    {
        uint32_t addend;
        uint32_t element_count;
    };
};
} // namespace

// dispatches a shader whose bindings leave gaps in a set's binding numbers and an empty set, and whose resource table
// declares a resource the compiler removed and one the shader lacks: both bindings are inactive and take no resource
class ShaderBindingManifestTest : public TestCase
{
public:
    Result OnTick(AppFramework &app) override
    {
        if (task_pending_.load(std::memory_order_acquire))
        {
            return Result::Pending;
        }

        if (HasFailed())
        {
            return Result::Fail;
        }

        if (done_)
        {
            return Result::Pass;
        }

        auto *rhi = app.GetRHI();
        task_pending_.store(true, std::memory_order_release);
        TaskManager::RunInRenderThread([this, rhi] {
            Dispatch(rhi);
            done_ = true;
            task_pending_.store(false, std::memory_order_release);
        });
        return Result::Pending;
    }

private:
    static constexpr uint32_t ElementCount = 100;
    static constexpr uint32_t Addend = 7;

    static RHIResourceRef<RHIBuffer> CreateStorageBuffer(RHIContext *rhi, const std::string &name)
    {
        return rhi->CreateBuffer({.size = ElementCount * sizeof(uint32_t),
                                  .usages = RHIBuffer::BufferUsage::StorageBuffer,
                                  .mem_properties = RHIMemoryProperty::HostVisible | RHIMemoryProperty::HostCoherent,
                                  .is_dynamic = false},
                                 name);
    }

    void Dispatch(RHIContext *rhi)
    {
        auto pipeline = rhi->CreatePipelineState(RHIPipelineState::PipelineType::Compute, "SparseBindingsPipeline");
        pipeline->SetShader<RHIShaderStage::Compute>(rhi->CreateShader<SparseBindingsComputeShader>());
        pipeline->Compile();

        auto *resources = pipeline->GetShaderResource<SparseBindingsComputeShader>();
        Expect(resources->inputBuffer().IsActive() && resources->outputBuffer().IsActive() &&
                   resources->ubo().IsActive(),
               "the bindings the shader reads are active");
        Expect(!resources->unusedBuffer().IsActive(), "a binding the compiler removed is inactive");
        Expect(!resources->cppOnlyBuffer().IsActive(), "a binding the shader does not declare is inactive");

        std::array<uint32_t, ElementCount> input{};
        std::iota(input.begin(), input.end(), 0u);
        auto input_buffer = CreateStorageBuffer(rhi, "SparseBindingsInput");
        input_buffer->UploadImmediate(input.data());
        auto output_buffer = CreateStorageBuffer(rhi, "SparseBindingsOutput");

        auto uniform_buffer =
            rhi->CreateBuffer({.size = sizeof(SparseBindingsComputeShader::UniformBufferData),
                               .usages = RHIBuffer::BufferUsage::UniformBuffer,
                               .mem_properties = RHIMemoryProperty::HostVisible | RHIMemoryProperty::HostCoherent,
                               .is_dynamic = false},
                              "SparseBindingsUniform");
        const SparseBindingsComputeShader::UniformBufferData ubo{.addend = Addend, .element_count = ElementCount};
        uniform_buffer->UploadImmediate(&ubo);

        resources->unusedBuffer().BindResource(input_buffer);
        resources->cppOnlyBuffer().BindResource(input_buffer);
        Expect(resources->unusedBuffer().GetResource() == nullptr &&
                   resources->cppOnlyBuffer().GetResource() == nullptr,
               "binding a resource to an inactive binding does nothing");

        resources->inputBuffer().BindResource(input_buffer);
        resources->outputBuffer().BindResource(output_buffer);
        resources->ubo().BindResource(uniform_buffer);

        auto pass = rhi->CreateComputePass("SparseBindingsPass", false);
        auto &command_context = rhi->BeginCommandBuffer();
        command_context.BeginComputePass(pass);
        command_context.DispatchCompute(pipeline, {ElementCount, 1u, 1u}, {64u, 1u, 1u});
        command_context.EndComputePass(pass);
        command_context.Barrier({.from = {.access = RHIAccess::StorageWrite, .stages = RHIShaderStageMask::Compute},
                                 .to = {.access = RHIAccess::HostRead}});
        rhi->SubmitCommandBuffer();
        rhi->WaitForDeviceIdle();

        const auto *output = static_cast<const uint32_t *>(output_buffer->Lock());
        bool matches = true;
        for (auto index = 0u; index < ElementCount; index++)
        {
            matches = matches && output[index] == input[index] + Addend;
        }
        output_buffer->UnLock();
        Expect(matches, "the dispatch reads and writes through the sparse bindings");
    }

    std::atomic<bool> task_pending_{false};
    bool done_ = false;
};

static TestCaseRegistrar<ShaderBindingManifestTest> shader_binding_manifest_test_registrar("shader_binding_manifest");
} // namespace sparkle
