#if ENABLE_VULKAN

#include "VulkanShader.h"

#include "VulkanCommon.h"
#include "VulkanContext.h"
#include "core/FileManager.h"
#include "core/math/Utilities.h"

#define VULKAN_SHADER_DEBUG 1

namespace sparkle
{
void VulkanShader::Load()
{
    if (IsValid())
    {
        return;
    }

    LoadManifest(".spv");

    auto spv_path = GetCompiledPath() + ".spv";
    LoadShaderModule(spv_path.c_str());

    loaded_ = true;

    context->SetDebugInfo(reinterpret_cast<uint64_t>(shader_module_), VK_OBJECT_TYPE_SHADER_MODULE, GetName().c_str());
}

void VulkanShader::LoadShaderModule(const char *file_path)
{
    auto shader_code = FileManager::GetNativeFileManager()->Read(Path::Resource(file_path));

    VkShaderModuleCreateInfo create_info = {};
    create_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    create_info.pNext = nullptr;

    create_info.codeSize = ARRAY_SIZE(shader_code);
    create_info.pCode = reinterpret_cast<uint32_t *>(shader_code.data());

    CHECK_VK_ERROR(vkCreateShaderModule(context->GetDevice(), &create_info, nullptr, &shader_module_));
}

void VulkanShader::ReleaseShaderModule()
{
    vkDestroyShaderModule(context->GetDevice(), shader_module_, nullptr);
}
} // namespace sparkle

#endif
