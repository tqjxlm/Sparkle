#include "SlangCompiler.h"

#include <slang-com-ptr.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <iterator>
#include <regex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace sparkle
{
namespace
{
constexpr const char *EntryPointName = "shader_main";

void PrintDiagnostics(slang::IBlob *diagnostics)
{
    if (diagnostics)
    {
        std::cerr << std::string_view(static_cast<const char *>(diagnostics->getBufferPointer()),
                                      diagnostics->getBufferSize());
    }
}

// prints the diagnostics of a step, warnings included, and tells whether it succeeded. diagnostics is read only here,
// after the step wrote it: function arguments are evaluated in no fixed order.
bool Succeeded(SlangResult result, const Slang::ComPtr<slang::IBlob> &diagnostics)
{
    PrintDiagnostics(diagnostics.get());
    return SLANG_SUCCEEDED(result);
}

// the target comes first, so that target-specific options among the forwarded ones attach to it. matrices are
// column-major like slangc lays them out (the API defaults to row-major), unless a forwarded option says otherwise.
std::vector<const char *> CommandLine(ShaderFormat format, std::span<const char *const> slang_options)
{
    std::vector<const char *> arguments;
    if (format == ShaderFormat::Spirv)
    {
        arguments = {"-target", "spirv", "-profile", "spirv_1_3"};
    }
    else
    {
        arguments = {"-target", "metal"};
    }
    arguments.push_back("-matrix-layout-column-major");
    arguments.insert(arguments.end(), slang_options.begin(), slang_options.end());
    return arguments;
}

// the manifest kind of a parameter type, or nullopt for a type that is no resource. throws for a resource type that no
// kind describes
std::optional<ResourceKind> ResourceKindOf(slang::TypeLayoutReflection *type_layout, const std::string &name)
{
    // reflection reports RaytracingAccelerationStructure as a struct, with a resource shape of its own
    if (type_layout->getResourceShape() == SLANG_ACCELERATION_STRUCTURE)
    {
        return ResourceKind::AccelerationStructure;
    }

    switch (type_layout->getKind())
    {
    case slang::TypeReflection::Kind::ConstantBuffer:
        return ResourceKind::ConstantBuffer;
    case slang::TypeReflection::Kind::SamplerState:
        return ResourceKind::Sampler;
    case slang::TypeReflection::Kind::Resource:
        break;
    default:
        return std::nullopt;
    }

    // a combined texture sampler keeps its flag and matches no case
    switch (type_layout->getResourceShape() & (SLANG_RESOURCE_BASE_SHAPE_MASK | SLANG_TEXTURE_COMBINED_FLAG))
    {
    case SLANG_STRUCTURED_BUFFER:
    case SLANG_BYTE_ADDRESS_BUFFER:
        return ResourceKind::StorageBuffer;
    case SLANG_TEXTURE_SUBPASS:
        return ResourceKind::InputAttachment;
    case SLANG_TEXTURE_1D:
    case SLANG_TEXTURE_2D:
    case SLANG_TEXTURE_3D:
    case SLANG_TEXTURE_CUBE:
        return type_layout->getResourceAccess() == SLANG_RESOURCE_ACCESS_READ ? ResourceKind::Texture
                                                                              : ResourceKind::StorageTexture;
    default:
        throw std::runtime_error("resource `" + name + "` has a type that no binding manifest kind describes");
    }
}

// the category whose slots locate a resource of the kind in the target's binding model: Vulkan descriptor bindings, or
// Metal's per-kind argument tables and color attachments
slang::ParameterCategory BindingCategory(ShaderFormat format, ResourceKind kind)
{
    if (format == ShaderFormat::Spirv)
    {
        return slang::ParameterCategory::DescriptorTableSlot;
    }
    switch (kind)
    {
    case ResourceKind::ConstantBuffer:
    case ResourceKind::StorageBuffer:
    case ResourceKind::AccelerationStructure:
        return slang::ParameterCategory::MetalBuffer;
    case ResourceKind::Texture:
    case ResourceKind::StorageTexture:
        return slang::ParameterCategory::MetalTexture;
    case ResourceKind::Sampler:
        return slang::ParameterCategory::SamplerState;
    case ResourceKind::InputAttachment:
        return slang::ParameterCategory::InputAttachmentIndex;
    }
    return slang::ParameterCategory::None;
}

bool HasCategory(slang::VariableLayoutReflection *parameter, slang::ParameterCategory category)
{
    for (unsigned index = 0; index < parameter->getCategoryCount(); ++index)
    {
        if (parameter->getCategoryByIndex(index) == category)
        {
            return true;
        }
    }
    return false;
}

// whether a parameter takes bindings or uniform bytes from the host: a resource, a struct holding resources, or a
// uniform outside a cbuffer, but not a varying input or output
bool TakesHostBinding(slang::VariableLayoutReflection *parameter)
{
    for (unsigned index = 0; index < parameter->getCategoryCount(); ++index)
    {
        switch (parameter->getCategoryByIndex(index))
        {
        case slang::ParameterCategory::Uniform:
        case slang::ParameterCategory::ConstantBuffer:
        case slang::ParameterCategory::ShaderResource:
        case slang::ParameterCategory::UnorderedAccess:
        case slang::ParameterCategory::SamplerState:
        case slang::ParameterCategory::DescriptorTableSlot:
        case slang::ParameterCategory::PushConstantBuffer:
        case slang::ParameterCategory::RegisterSpace:
        case slang::ParameterCategory::SubElementRegisterSpace:
        case slang::ParameterCategory::InputAttachmentIndex:
            return true;
        default:
            break;
        }
    }
    return false;
}

// Slang lowers a SubpassInput that Metal code reads to a fragment argument `<name>_<n> [[color(<index>)]]` and drops an
// unread one, while its metadata does not track input attachment indices
bool ReadsColorAttachment(const std::string &msl, const std::string &name, std::size_t index)
{
    const std::regex argument(R"((^|[^A-Za-z0-9_]))" + name + R"(_?[0-9]+ \[\[color\()" + std::to_string(index) +
                              R"(\)\]\])");
    return std::regex_search(msl.begin(), msl.end(), argument);
}

// the resource a top-level parameter of a scope declares, if the compiled entry point uses it. offsets and spaces are
// relative to the scope, so the scope's own add up with the parameter's
std::optional<ManifestResource> UsedResource(slang::VariableLayoutReflection *scope,
                                             slang::VariableLayoutReflection *parameter, slang::IMetadata *metadata,
                                             ShaderFormat format, const std::string &code)
{
    ManifestResource resource;
    resource.name = parameter->getName();

    slang::TypeLayoutReflection *type_layout = parameter->getTypeLayout();
    const bool is_array = type_layout->getKind() == slang::TypeReflection::Kind::Array;
    const std::optional<ResourceKind> kind =
        ResourceKindOf(is_array ? type_layout->getElementTypeLayout() : type_layout, resource.name);
    if (!kind)
    {
        if (TakesHostBinding(parameter))
        {
            throw std::runtime_error("parameter `" + resource.name +
                                     "` takes bindings but no binding manifest kind describes it: declare one "
                                     "resource or unsized resource array per variable, and uniforms in a cbuffer");
        }
        return std::nullopt;
    }
    resource.kind = *kind;

    if (is_array)
    {
        // slang.h documents SLANG_UNBOUNDED_SIZE for an unsized array, but the 2026.19 reflection returns 0
        const size_t element_count = type_layout->getElementCount();
        if (element_count != 0 && element_count != SLANG_UNBOUNDED_SIZE)
        {
            throw std::runtime_error("resource array `" + resource.name +
                                     "` has a size: declare single resources or an unsized array");
        }
        if (format == ShaderFormat::Msl)
        {
            throw std::runtime_error("unsized resource array `" + resource.name +
                                     "` compiles to Metal only through SPIR-V and SPIRV-Cross");
        }
        resource.count = 0;
    }

    const slang::ParameterCategory category = BindingCategory(format, resource.kind);
    if (!HasCategory(parameter, category))
    {
        throw std::runtime_error("Slang laid out resource `" + resource.name + "` without a binding of its kind");
    }
    const std::size_t space = scope->getBindingSpace(category) + parameter->getBindingSpace(category);
    const std::size_t index = scope->getOffset(category) + parameter->getOffset(category);

    bool used = false;
    if (format == ShaderFormat::Msl && resource.kind == ResourceKind::InputAttachment)
    {
        used = ReadsColorAttachment(code, resource.name, index);
    }
    else if (SLANG_FAILED(
                 metadata->isParameterLocationUsed(static_cast<SlangParameterCategory>(category), space, index, used)))
    {
        throw std::runtime_error("Slang reports no usage of resource `" + resource.name + "`");
    }
    if (!used)
    {
        return std::nullopt;
    }

    resource.set = static_cast<std::uint32_t>(space);
    resource.binding = static_cast<std::uint32_t>(index);
    return resource;
}

// the name of the module's entry point, which Slang renames to main for SPIR-V unless an option keeps the source's
std::string SpirvEntryPointName(const std::string &spirv)
{
    constexpr std::uint32_t OpEntryPoint = 15;
    constexpr std::size_t WordSize = sizeof(std::uint32_t);
    // the module header precedes the first instruction, and an OpEntryPoint's execution model and function precede its
    // name
    constexpr std::size_t HeaderWordCount = 5;
    constexpr std::size_t EntryPointNameWord = 3;

    std::vector<std::uint32_t> words(spirv.size() / WordSize);
    std::memcpy(words.data(), spirv.data(), words.size() * WordSize);
    for (std::size_t index = HeaderWordCount; index < words.size();)
    {
        const std::uint32_t word_count = words[index] >> 16;
        if (word_count == 0 || index + word_count > words.size())
        {
            break;
        }
        if ((words[index] & 0xffff) == OpEntryPoint && word_count > EntryPointNameWord)
        {
            // a nul-terminated string padded to whole words
            const std::string name =
                spirv.substr((index + EntryPointNameWord) * WordSize, (word_count - EntryPointNameWord) * WordSize);
            return name.substr(0, name.find('\0'));
        }
        index += word_count;
    }
    throw std::runtime_error("the emitted SPIR-V has no entry point");
}

// the entry point as the compiled code names it, and the resources it uses: every top-level parameter of the global
// scope and of the entry point's, which the metadata of the compiled code reports used
BindingManifest Manifest(slang::ProgramLayout *layout, slang::IMetadata *metadata, ShaderFormat format,
                         const std::string &code)
{
    BindingManifest manifest;
    // Slang's MSL keeps the source's name, which is not the reserved main
    manifest.entry_point = format == ShaderFormat::Spirv ? SpirvEntryPointName(code) : EntryPointName;

    for (slang::VariableLayoutReflection *scope :
         {layout->getGlobalParamsVarLayout(), layout->getEntryPointByIndex(0)->getVarLayout()})
    {
        // a scope is a struct of its parameters, which Slang wraps in a constant buffer to hold uniforms outside a
        // cbuffer
        slang::TypeLayoutReflection *scope_type = scope->getTypeLayout();
        if (scope_type->getKind() != slang::TypeReflection::Kind::Struct)
        {
            if (TakesHostBinding(scope))
            {
                throw std::runtime_error("uniforms outside a cbuffer have no binding manifest kind");
            }
            continue;
        }
        for (unsigned index = 0; index < scope_type->getFieldCount(); ++index)
        {
            if (std::optional<ManifestResource> resource =
                    UsedResource(scope, scope_type->getFieldByIndex(index), metadata, format, code))
            {
                manifest.resources.push_back(std::move(*resource));
            }
        }
    }
    return manifest;
}
} // namespace

std::optional<SlangOutput> CompileSlang(const std::filesystem::path &source, SlangStage stage, ShaderFormat format,
                                        std::span<const char *const> slang_options)
{
    // the global session slangc creates
    SlangGlobalSessionDesc global_session_desc;
    global_session_desc.enableGLSL = true;
    Slang::ComPtr<slang::IGlobalSession> global_session;
    if (SLANG_FAILED(slang::createGlobalSession(&global_session_desc, global_session.writeRef())))
    {
        std::cerr << "error: cannot create the Slang global session\n";
        return std::nullopt;
    }

    const std::vector<const char *> arguments = CommandLine(format, slang_options);
    slang::SessionDesc session_desc;
    // owns the data session_desc points to
    Slang::ComPtr<ISlangUnknown> session_desc_allocation;
    const SlangResult parsed = global_session->parseCommandLineArguments(
        static_cast<int>(arguments.size()), arguments.data(), &session_desc, session_desc_allocation.writeRef());
    // the parser reports no diagnostics and adds the target last, so a rejected option shows only as a missing target
    if (SLANG_FAILED(parsed) || session_desc.targetCount != 1)
    {
        std::cerr << "error: Slang rejected these options (slangc with the same options names the problem):";
        for (const char *option : slang_options)
        {
            std::cerr << ' ' << option;
        }
        std::cerr << '\n';
        return std::nullopt;
    }

    // with no entry point on the command line, the parser binds the target's output to the whole program, while this
    // compiles a single entry point
    slang::TargetDesc target = session_desc.targets[0];
    std::vector<slang::CompilerOptionEntry> target_options;
    std::ranges::copy_if(std::span(target.compilerOptionEntries, target.compilerOptionEntryCount),
                         std::back_inserter(target_options), [](const slang::CompilerOptionEntry &entry) {
                             return entry.name != slang::CompilerOptionName::GenerateWholeProgram;
                         });
    target.compilerOptionEntries = target_options.data();
    target.compilerOptionEntryCount = static_cast<std::uint32_t>(target_options.size());
    session_desc.targets = &target;

    Slang::ComPtr<slang::ISession> session;
    if (SLANG_FAILED(global_session->createSession(session_desc, session.writeRef())))
    {
        std::cerr << "error: cannot create the Slang session\n";
        return std::nullopt;
    }

    // named like slangc names a source's module, and loaded from its path so that diagnostics carry it
    Slang::ComPtr<slang::IBlob> diagnostics;
    slang::IModule *slang_module = session->loadModuleFromSource(
        source.stem().string().c_str(), source.string().c_str(), nullptr, diagnostics.writeRef());
    PrintDiagnostics(diagnostics);
    if (!slang_module)
    {
        return std::nullopt;
    }

    // by name and stage: not every entry point carries a [shader(...)] attribute
    Slang::ComPtr<slang::IEntryPoint> entry_point;
    if (!Succeeded(
            slang_module->findAndCheckEntryPoint(EntryPointName, stage, entry_point.writeRef(), diagnostics.writeRef()),
            diagnostics))
    {
        return std::nullopt;
    }

    const std::array<slang::IComponentType *, 2> components{slang_module, entry_point.get()};
    Slang::ComPtr<slang::IComponentType> program;
    if (!Succeeded(session->createCompositeComponentType(components.data(), static_cast<SlangInt>(components.size()),
                                                         program.writeRef(), diagnostics.writeRef()),
                   diagnostics))
    {
        return std::nullopt;
    }

    Slang::ComPtr<slang::IComponentType> linked_program;
    if (!Succeeded(program->link(linked_program.writeRef(), diagnostics.writeRef()), diagnostics))
    {
        return std::nullopt;
    }

    Slang::ComPtr<slang::IBlob> code;
    if (!Succeeded(linked_program->getEntryPointCode(0, 0, code.writeRef(), diagnostics.writeRef()), diagnostics))
    {
        return std::nullopt;
    }

    Slang::ComPtr<slang::IMetadata> metadata;
    if (!Succeeded(linked_program->getEntryPointMetadata(0, 0, metadata.writeRef(), diagnostics.writeRef()),
                   diagnostics))
    {
        return std::nullopt;
    }
    slang::ProgramLayout *layout = linked_program->getLayout(0, diagnostics.writeRef());
    PrintDiagnostics(diagnostics);
    if (!layout)
    {
        return std::nullopt;
    }

    SlangOutput output;
    output.code.assign(static_cast<const char *>(code->getBufferPointer()), code->getBufferSize());
    try
    {
        output.manifest = Manifest(layout, metadata.get(), format, output.code);
    }
    catch (const std::runtime_error &error)
    {
        std::cerr << source.string() << ": error: " << error.what() << '\n';
        return std::nullopt;
    }
    const SlangInt32 dependency_count = slang_module->getDependencyFileCount();
    for (SlangInt32 index = 0; index < dependency_count; ++index)
    {
        if (const char *dependency = slang_module->getDependencyFilePath(index))
        {
            output.dependencies.emplace_back(dependency);
        }
    }
    return output;
}
} // namespace sparkle
