// Compiles one shader for the build: a Slang source to SPIR-V or MSL, or (on Apple hosts) a SPIR-V module to MSL, and
// writes its binding manifest next to it. See docs/ShaderCompiler.md.

#include "BindingManifest.h"
#include "SlangCompiler.h"
#include "SpirvToMsl.h"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sparkle
{
namespace
{
constexpr int ExitCompileFailure = 1;
constexpr int ExitUsageError = 2;

constexpr std::string_view Usage = "usage: sparkle_shader_compiler <source> --format <spirv|msl> --output <file> "
                                   "[--depfile <file>] [--platform <macos|ios>] [slang options...]";

class UsageError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

struct Job
{
    std::filesystem::path source;
    // the stage of a Slang source, SLANG_STAGE_NONE for a SPIR-V one
    SlangStage stage = SLANG_STAGE_NONE;
    ShaderFormat format = ShaderFormat::Spirv;
    std::filesystem::path output;
    // empty for no depfile
    std::filesystem::path depfile;
    MetalPlatform platform = MetalPlatform::MacOS;
    std::vector<const char *> slang_options;
};

// the stage named by the second dot-separated part of a <name>.<vs|ps|cs>.slang file name
SlangStage StageFromFileName(const std::filesystem::path &source)
{
    const std::string name = source.filename().string();
    const std::size_t first_dot = name.find('.');
    const std::size_t second_dot = name.find('.', first_dot + 1);
    const std::string_view type = std::string_view(name).substr(first_dot + 1, second_dot - first_dot - 1);
    if (type == "vs")
    {
        return SLANG_STAGE_VERTEX;
    }
    if (type == "ps")
    {
        return SLANG_STAGE_FRAGMENT;
    }
    if (type == "cs")
    {
        return SLANG_STAGE_COMPUTE;
    }
    throw UsageError("invalid shader file name, please provide a valid shader type (vs, ps, cs): " + source.string());
}

Job ParseCommandLine(std::span<char *const> arguments)
{
    if (arguments.size() < 2)
    {
        throw UsageError("missing <source>");
    }

    Job job;
    job.source = arguments[1];
    std::string_view format;
    std::string_view platform;
    for (std::size_t index = 2; index < arguments.size(); ++index)
    {
        const std::string_view argument = arguments[index];
        const auto value = [&] {
            ++index;
            if (index == arguments.size())
            {
                throw UsageError(std::string(argument) + " needs a value");
            }
            return std::string_view(arguments[index]);
        };
        if (argument == "--format")
        {
            format = value();
        }
        else if (argument == "--output")
        {
            job.output = value();
        }
        else if (argument == "--depfile")
        {
            job.depfile = value();
        }
        else if (argument == "--platform")
        {
            platform = value();
        }
        else
        {
            job.slang_options.push_back(arguments[index]);
        }
    }

    if (job.output.empty())
    {
        throw UsageError("missing --output");
    }

    if (format == "spirv")
    {
        job.format = ShaderFormat::Spirv;
    }
    else if (format == "msl")
    {
        job.format = ShaderFormat::Msl;
    }
    else
    {
        throw UsageError("--format must be spirv or msl");
    }

    if (!platform.empty())
    {
        if (job.format != ShaderFormat::Msl)
        {
            throw UsageError("--platform applies to --format msl only");
        }
        if (platform == "ios")
        {
            job.platform = MetalPlatform::IOS;
        }
        else if (platform != "macos")
        {
            throw UsageError("--platform must be macos or ios");
        }
    }

    if (job.source.extension() == ".spv")
    {
        if (job.format != ShaderFormat::Msl)
        {
            throw UsageError("a SPIR-V source compiles to --format msl only");
        }
        if (!job.slang_options.empty())
        {
            throw UsageError("a SPIR-V source takes no slang options");
        }
    }
    else if (job.source.extension() == ".slang")
    {
        job.stage = StageFromFileName(job.source);
    }
    else
    {
        throw UsageError("<source> must be a .slang or .spv file");
    }
    return job;
}

// writes each <path>.tmp, then renames them over their paths, so that an interrupted build never leaves a truncated
// file, and a failed write replaces none of the files
void WriteFilesAtomically(std::span<const std::pair<std::filesystem::path, std::string>> files)
{
    for (const auto &[path, content] : files)
    {
        if (path.has_parent_path())
        {
            std::filesystem::create_directories(path.parent_path());
        }

        std::filesystem::path temporary = path;
        temporary += ".tmp";
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.write(content.data(), static_cast<std::streamsize>(content.size()));
        file.close();
        if (!file)
        {
            throw std::runtime_error("cannot write " + temporary.string());
        }
    }
    for (const auto &[path, content] : files)
    {
        std::filesystem::path temporary = path;
        temporary += ".tmp";
        std::filesystem::rename(temporary, path);
    }
}

// a path as a Make-style depfile spells it: absolute, with forward slashes and escaped spaces
std::string DepfilePath(const std::filesystem::path &path)
{
    std::string escaped;
    for (const char character : std::filesystem::absolute(path).lexically_normal().generic_string())
    {
        if (character == ' ')
        {
            escaped += '\\';
        }
        escaped += character;
    }
    return escaped;
}

std::string Depfile(const std::filesystem::path &output, std::span<const std::filesystem::path> dependencies)
{
    std::vector<std::string> paths;
    for (const auto &dependency : dependencies)
    {
        std::string path = DepfilePath(dependency);
        if (std::ranges::find(paths, path) == paths.end())
        {
            paths.push_back(std::move(path));
        }
    }

    std::string content = DepfilePath(output) + ":";
    for (const auto &path : paths)
    {
        content += ' ';
        content += path;
    }
    content += '\n';
    return content;
}

int Run(const Job &job)
{
    std::vector<std::filesystem::path> dependencies{job.source};
    std::optional<std::string> code;
    BindingManifest manifest;
    if (job.stage != SLANG_STAGE_NONE)
    {
        std::optional<SlangOutput> slang_output = CompileSlang(job.source, job.stage, job.format, job.slang_options);
        if (slang_output)
        {
            code = std::move(slang_output->code);
            manifest = std::move(slang_output->manifest);
            dependencies.insert(dependencies.end(), slang_output->dependencies.begin(),
                                slang_output->dependencies.end());
        }
    }
    else
    {
#ifdef ENABLE_SPIRV_CROSS
        std::optional<MslOutput> msl_output = CrossCompileSpirvToMsl(job.source, job.platform);
        if (msl_output)
        {
            code = std::move(msl_output->code);
            manifest = std::move(msl_output->manifest);
        }
#else
        throw UsageError("compiling SPIR-V to MSL needs a macOS host");
#endif
    }
    if (!code)
    {
        return ExitCompileFailure;
    }

    std::filesystem::path manifest_path = job.output;
    manifest_path += ".json";
    std::vector<std::pair<std::filesystem::path, std::string>> files{{manifest_path, ToJson(std::move(manifest))},
                                                                     {job.output, std::move(*code)}};
    if (!job.depfile.empty())
    {
        files.emplace_back(job.depfile, Depfile(job.output, dependencies));
    }
    WriteFilesAtomically(files);
    return 0;
}
} // namespace
} // namespace sparkle

int main(int argc, char **argv)
{
    try
    {
        return sparkle::Run(sparkle::ParseCommandLine(std::span<char *const>(argv, static_cast<std::size_t>(argc))));
    }
    catch (const sparkle::UsageError &error)
    {
        std::cerr << "error: " << error.what() << '\n' << sparkle::Usage << '\n';
        return sparkle::ExitUsageError;
    }
    catch (const std::exception &error)
    {
        std::cerr << "error: " << error.what() << '\n';
        return sparkle::ExitCompileFailure;
    }
}
