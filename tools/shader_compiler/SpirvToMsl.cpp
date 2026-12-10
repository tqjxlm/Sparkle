#include "SpirvToMsl.h"

#include <spirv_cross/spirv_msl.hpp>

#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace sparkle
{
namespace
{
// a resource the entry point uses, as the SPIR-V declares it. its binding is known once compile() has assigned the MSL
// indices
struct ActiveResource
{
    spirv_cross::VariableID id;
    ManifestResource resource;
};

// the resources the entry point uses, named by their OpName before compile() renames identifiers that MSL reserves
std::vector<ActiveResource> ActiveResources(const spirv_cross::CompilerMSL &compiler)
{
    const spirv_cross::ShaderResources resources =
        compiler.get_shader_resources(compiler.get_active_interface_variables());

    const std::vector<const spirv_cross::SmallVector<spirv_cross::Resource> *> unsupported{
        &resources.sampled_images,        &resources.subpass_inputs,        &resources.atomic_counters,
        &resources.push_constant_buffers, &resources.shader_record_buffers, &resources.gl_plain_uniforms};
    for (const auto *list : unsupported)
    {
        if (!list->empty())
        {
            throw std::runtime_error("resource `" + compiler.get_name(list->front().id) +
                                     "` has a type that no binding manifest kind describes");
        }
    }

    std::vector<ActiveResource> active;
    const auto add = [&](const spirv_cross::SmallVector<spirv_cross::Resource> &list, ResourceKind kind) {
        for (const spirv_cross::Resource &resource : list)
        {
            ActiveResource &entry = active.emplace_back();
            entry.id = resource.id;
            // the variable's, where Resource::name of a buffer is its block's
            entry.resource.name = compiler.get_name(resource.id);
            entry.resource.kind = kind;
            const spirv_cross::SPIRType &type = compiler.get_type(resource.type_id);
            if (!type.array.empty())
            {
                // a runtime array is the only one SPIR-V sizes 0
                if (type.array.size() != 1 || !type.array_size_literal[0] || type.array[0] != 0)
                {
                    throw std::runtime_error("resource array `" + entry.resource.name +
                                             "` has a size: declare single resources or an unsized array");
                }
                entry.resource.count = 0;
            }
        }
    };
    add(resources.uniform_buffers, ResourceKind::ConstantBuffer);
    add(resources.storage_buffers, ResourceKind::StorageBuffer);
    add(resources.separate_images, ResourceKind::Texture);
    add(resources.storage_images, ResourceKind::StorageTexture);
    add(resources.separate_samplers, ResourceKind::Sampler);
    add(resources.acceleration_structures, ResourceKind::AccelerationStructure);
    return active;
}

// the manifest of the compiled MSL. compile() assigns each resource the next index of its kind's argument table; an
// unsized array is a buffer of descriptors (spvDescriptorSet<set>Binding<binding>) and takes a buffer index
BindingManifest Manifest(const spirv_cross::CompilerMSL &compiler, std::vector<ActiveResource> active)
{
    const spirv_cross::SmallVector<spirv_cross::EntryPoint> entry_points = compiler.get_entry_points_and_stages();
    if (entry_points.size() != 1)
    {
        throw std::runtime_error("the module has " + std::to_string(entry_points.size()) +
                                 " entry points instead of one");
    }

    BindingManifest manifest;
    manifest.entry_point =
        compiler.get_cleansed_entry_point_name(entry_points.front().name, entry_points.front().execution_model);
    for (ActiveResource &entry : active)
    {
        entry.resource.binding = compiler.get_automatic_msl_resource_binding(entry.id);
        if (entry.resource.binding == ~0U)
        {
            throw std::runtime_error("SPIRV-Cross assigned resource `" + entry.resource.name + "` no index");
        }
        manifest.resources.push_back(std::move(entry.resource));
    }
    return manifest;
}
} // namespace

std::optional<MslOutput> CrossCompileSpirvToMsl(const std::filesystem::path &spirv, MetalPlatform platform)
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

        std::vector<ActiveResource> active = ActiveResources(compiler);
        MslOutput output;
        output.code = compiler.compile();
        output.manifest = Manifest(compiler, std::move(active));
        return output;
    }
    catch (const spirv_cross::CompilerError &error)
    {
        std::cerr << spirv.string() << ": error: SPIRV-Cross: " << error.what() << '\n';
        return std::nullopt;
    }
    catch (const std::runtime_error &error)
    {
        std::cerr << spirv.string() << ": error: " << error.what() << '\n';
        return std::nullopt;
    }
}
} // namespace sparkle
