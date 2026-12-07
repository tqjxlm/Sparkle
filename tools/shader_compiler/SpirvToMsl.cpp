#include "SpirvToMsl.h"

#include <spirv_cross/spirv_msl.hpp>

#include <cstring>
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <utility>
#include <vector>

namespace sparkle
{
std::optional<std::string> CrossCompileSpirvToMsl(const std::filesystem::path &spirv, MetalPlatform platform)
{
    std::ifstream input(spirv, std::ios::binary);
    const std::vector<char> bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (bytes.empty() || bytes.size() % sizeof(std::uint32_t) != 0)
    {
        std::cerr << spirv.string() << ": error: not a readable SPIR-V module\n";
        return std::nullopt;
    }
    std::vector<std::uint32_t> words(bytes.size() / sizeof(std::uint32_t));
    std::memcpy(words.data(), bytes.data(), bytes.size());

    try
    {
        spirv_cross::CompilerMSL compiler(std::move(words));

        // the options of `spirv-cross --msl --msl-version 30000 --flip-vert-y [--msl-ios] --msl-argument-buffer-tier 2
        // --msl-texture-buffer-native` that differ from the library defaults, so both emit the same MSL
        spirv_cross::CompilerMSL::Options msl_options = compiler.get_msl_options();
        msl_options.set_msl_version(3, 0, 0);
        if (platform == MetalPlatform::IOS)
        {
            msl_options.platform = spirv_cross::CompilerMSL::Options::iOS;
        }
        msl_options.argument_buffers_tier = spirv_cross::CompilerMSL::Options::ArgumentBuffersTier::Tier2;
        msl_options.texture_buffer_native = true;
        // the spirv-cross command line enables it on every platform
        msl_options.ios_support_base_vertex_instance = true;
        compiler.set_msl_options(msl_options);

        spirv_cross::CompilerGLSL::Options common_options = compiler.get_common_options();
        common_options.vertex.flip_vert_y = true;
        compiler.set_common_options(common_options);

        return compiler.compile();
    }
    catch (const std::exception &error)
    {
        std::cerr << spirv.string() << ": error: SPIRV-Cross: " << error.what() << '\n';
        return std::nullopt;
    }
}
} // namespace sparkle
