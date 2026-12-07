#include "SlangCompiler.h"

#include <slang-com-ptr.h>

#include <algorithm>
#include <array>
#include <iostream>
#include <iterator>
#include <string_view>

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

    SlangOutput output;
    output.code.assign(static_cast<const char *>(code->getBufferPointer()), code->getBufferSize());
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
