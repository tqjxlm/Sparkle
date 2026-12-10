#include "io/scene/USDExporter.h"

#include "core/FileManager.h"
#include "core/Logger.h"
#include "io/Mesh.h"
#include "scene/Scene.h"
#include "scene/SceneNode.h"
#include "scene/component/camera/CameraComponent.h"
#include "scene/component/light/DirectionalLight.h"
#include "scene/component/light/SkyLight.h"
#include "scene/component/primitive/MeshPrimitive.h"
#include "scene/material/Material.h"

#include <array>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <layer/layer.hh>
#include <map>
#include <span>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <writer/usda-writer.hh>
#include <writer/usdc-writer.hh>
#include <writer/usdz-writer.hh>

namespace sparkle
{
namespace
{
constexpr const char *MaterialRootPrimName = "_materials";
constexpr const char *TextureDirName = "textures";

// USD prim names must match [A-Za-z_][A-Za-z0-9_]*. the original name is kept as displayName metadata.
std::string MakeValidPrimName(const std::string &name)
{
    if (name.empty())
    {
        return "prim";
    }

    std::string valid_name = name;
    for (auto &c : valid_name)
    {
        if ((isalnum(static_cast<unsigned char>(c)) == 0) && c != '_')
        {
            c = '_';
        }
    }

    if (isdigit(static_cast<unsigned char>(valid_name[0])) != 0)
    {
        valid_name.insert(valid_name.begin(), '_');
    }

    return valid_name;
}

lightusd::Value MatrixCast(const Mat4x4 &eigen_matrix)
{
    std::array<double, 16> usd_matrix{};
    for (auto i = 0; i < 4; i++)
    {
        for (auto j = 0; j < 4; j++)
        {
            // the inverse of USDLoader::MatrixCast
            usd_matrix[static_cast<size_t>(i) * 4 + static_cast<size_t>(j)] = static_cast<double>(eigen_matrix(j, i));
        }
    }

    return lightusd::Value::MakeMatrix4d(usd_matrix.data());
}

lightusd::Value ColorCast(const Vector3 &v)
{
    return lightusd::Value::MakeColor3f(v.x(), v.y(), v.z());
}

struct ExportContext
{
    // parent directory of the output file. all relative asset references are resolved against it.
    Path output_dir;

    // .usdz output: assets go into the package, keyed by their relative path, instead of beside the file
    bool package = false;
    std::map<std::string, std::vector<uint8_t>> package_assets;

    lightusd::Layer layer;

    // prim path -> names of its authored children
    std::unordered_map<std::string, std::unordered_set<std::string>> child_names;

    // material pointer -> authored prim path
    std::unordered_map<Material *, std::string> material_prim_paths;

    // texture pointer -> file path relative to output_dir
    std::unordered_map<const Image2D *, std::string> exported_textures;

    unsigned num_meshes = 0;
    unsigned num_textures = 0;

    bool success = true;
};

// returns a path under parent_path whose name is not taken by a sibling
std::string MakeChildPath(ExportContext &ctx, const std::string &parent_path, const std::string &name)
{
    auto &siblings = ctx.child_names[parent_path];

    std::string unique_name = name;
    for (unsigned suffix = 1; siblings.contains(unique_name); suffix++)
    {
        unique_name = std::format("{}_{}", name, suffix);
    }
    siblings.insert(unique_name);

    return parent_path + "/" + unique_name;
}

// defines a prim and returns it for authoring. the returned spec is only valid until the next prim is defined:
// the layer stores prims contiguously.
lightusd::PrimSpec *DefinePrim(ExportContext &ctx, const std::string &path, const char *type_name)
{
    const auto index = ctx.layer.define_prim_at_path(path, type_name);
    if (index == UINT32_MAX)
    {
        Log(Error, "USDExporter: failed to define prim {}", path);
        ctx.success = false;
        return nullptr;
    }

    return ctx.layer.prim_mutable(index);
}

void SetAttribute(lightusd::PrimSpec &prim, const std::string &name, lightusd::Value value, const char *type_name,
                  bool uniform = false)
{
    prim.upsert_property(name, std::move(value), uniform ? lightusd::PropSlot::kFlagUniform : 0);
    prim.set_property_type_name(name, type_name);
}

// authors an attribute without a value, e.g. a shader output
void DeclareAttribute(lightusd::PrimSpec &prim, const std::string &name, lightusd::TypeId type, const char *type_name)
{
    const auto name_id = lightusd::GetPropNameTable().intern(name);
    if (!prim.property(name_id))
    {
        prim.add_property_slot(name_id, type, 0);
    }
    prim.set_property_type_name(name, type_name);
}

void ConnectAttribute(lightusd::PrimSpec &prim, const std::string &name, lightusd::TypeId type, const char *type_name,
                      const std::string &target)
{
    DeclareAttribute(prim, name, type, type_name);
    prim.set_connection_targets(name, {lightusd::Path(target)});

    auto &edit = prim.ensure_connection_edit(name);
    edit = lightusd::ArcListOp();
    edit.authored = true;
    edit.is_explicit = true;
}

void SetInterpolation(lightusd::PrimSpec &prim, const std::string &name, const char *interpolation)
{
    auto &meta = prim.ensure_property_meta(name);
    meta.interpolation = interpolation;
    meta.authored |= lightusd::PropMeta::kInterpolation;
}

void SetDisplayName(lightusd::PrimSpec &prim, const std::string &name)
{
    prim.meta().displayName() = name;
    prim.meta().setDisplayNameAuthored();
}

// writes an asset file at relative_path: beside the output file, or into the package
bool WriteAsset(ExportContext &ctx, const std::string &relative_path, std::span<const char> data)
{
    if (ctx.package)
    {
        ctx.package_assets[relative_path].assign(data.begin(), data.end());
        return true;
    }

    const Path file_path(ctx.output_dir.path / relative_path, ctx.output_dir.type);
    if (FileManager::GetNativeFileManager()->Write(file_path, data.data(), data.size()).empty())
    {
        Log(Error, "USDExporter: failed to write {}", file_path.path.string());
        return false;
    }
    return true;
}

// writes the texture image as an asset and returns its path relative to output_dir.
std::string ExportTexture(ExportContext &ctx, const Image2D &image)
{
    if (auto it = ctx.exported_textures.find(&image); it != ctx.exported_textures.end())
    {
        return it->second;
    }

    const bool is_float = image.GetFormat() == PixelFormat::RGBAFloat || image.GetFormat() == PixelFormat::RGBAFloat16;

    // the extension must match what Image2D::WriteToFile encodes for this pixel format.
    // the index prefix avoids name collisions between textures that share a name.
    std::string file_name =
        std::format("{}_{}{}", ctx.num_textures, MakeValidPrimName(image.GetName()), is_float ? ".hdr" : ".png");
    ctx.num_textures++;

    std::string relative_path = std::string(TextureDirName) + "/" + file_name;

    const auto data = image.Encode();
    if (data.empty() || !WriteAsset(ctx, relative_path, data))
    {
        Log(Error, "USDExporter: failed to export texture {}", relative_path);
        ctx.success = false;
    }

    ctx.exported_textures.emplace(&image, relative_path);

    return relative_path;
}

// output channels of a UsdUVTexture shader. metallic-roughness textures follow the glTF
// packing the loaders and shaders assume: G is roughness, B is metallic
constexpr const char *TextureOutputRgb = "outputs:rgb";
constexpr const char *TextureOutputRoughness = "outputs:g";
constexpr const char *TextureOutputMetallic = "outputs:b";

// authors a UsdUVTexture shader prim that reads primvars:st through the material's UsdPrimvarReader_float2.
// returns the texture prim path for connection.
std::string AddTextureShader(ExportContext &ctx, const std::string &material_path, const std::string &shader_name,
                             const Image2D &image, std::initializer_list<const char *> outputs)
{
    const std::string texture_file = ExportTexture(ctx, image);
    const std::string texture_path = material_path + "/" + shader_name;

    auto *shader = DefinePrim(ctx, texture_path, "Shader");
    if (!shader)
    {
        return texture_path;
    }

    SetAttribute(*shader, "info:id", lightusd::Value::MakeToken("UsdUVTexture"), "token", true);
    SetAttribute(*shader, "inputs:file", lightusd::Value::MakeAssetPath(texture_file), "asset");
    SetAttribute(*shader, "inputs:sourceColorSpace",
                 lightusd::Value::MakeToken(IsSRGBFormat(image.GetFormat()) ? "sRGB" : "raw"), "token");
    SetAttribute(*shader, "inputs:wrapS", lightusd::Value::MakeToken("repeat"), "token");
    SetAttribute(*shader, "inputs:wrapT", lightusd::Value::MakeToken("repeat"), "token");
    ConnectAttribute(*shader, "inputs:st", lightusd::TypeId::Float2, "float2",
                     material_path + "/st_reader.outputs:result");

    for (const auto *output : outputs)
    {
        if (std::string_view(output) == TextureOutputRgb)
        {
            DeclareAttribute(*shader, output, lightusd::TypeId::Float3, "float3");
        }
        else
        {
            DeclareAttribute(*shader, output, lightusd::TypeId::Float, "float");
        }
    }

    return texture_path;
}

// authors a Material prim with a UsdPreviewSurface network equivalent to the given material.
// returns the material prim path for binding.
std::string ExportMaterial(ExportContext &ctx, Material *material)
{
    if (auto it = ctx.material_prim_paths.find(material); it != ctx.material_prim_paths.end())
    {
        return it->second;
    }

    const std::string material_root_path = std::string("/") + MaterialRootPrimName;
    if (ctx.material_prim_paths.empty())
    {
        DefinePrim(ctx, material_root_path, "Scope");
    }

    const MaterialResource &resource = material->GetRawMaterial();

    // materials may share a display name. suffix with an index to keep prim paths unique.
    const std::string material_path =
        MakeChildPath(ctx, material_root_path,
                      std::format("{}_{}", MakeValidPrimName(resource.name), ctx.material_prim_paths.size()));
    ctx.material_prim_paths.emplace(material, material_path);

    const std::string surface_path = material_path + "/surface";

    if (auto *usd_material = DefinePrim(ctx, material_path, "Material"))
    {
        SetDisplayName(*usd_material, resource.name);
        ConnectAttribute(*usd_material, "outputs:surface", lightusd::TypeId::Token, "token",
                         surface_path + ".outputs:surface");
    }

    // uv reader shared by all textures of this material
    if (auto *reader = DefinePrim(ctx, material_path + "/st_reader", "Shader"))
    {
        SetAttribute(*reader, "info:id", lightusd::Value::MakeToken("UsdPrimvarReader_float2"), "token", true);
        SetAttribute(*reader, "inputs:varname", lightusd::Value(std::string("st")), "string");
        DeclareAttribute(*reader, "outputs:result", lightusd::TypeId::Float2, "float2");
    }

    std::string base_color_texture;
    if (resource.base_color_texture)
    {
        base_color_texture =
            AddTextureShader(ctx, material_path, "base_color_tex", *resource.base_color_texture, {TextureOutputRgb});
    }

    std::string emissive_texture;
    if (resource.emissive_texture)
    {
        emissive_texture =
            AddTextureShader(ctx, material_path, "emissive_tex", *resource.emissive_texture, {TextureOutputRgb});
    }

    std::string normal_texture;
    if (resource.normal_texture)
    {
        normal_texture =
            AddTextureShader(ctx, material_path, "normal_tex", *resource.normal_texture, {TextureOutputRgb});
    }

    // metallic and roughness share one texture, read from different channels
    std::string metallic_roughness_texture;
    if (resource.metallic_roughness_texture)
    {
        metallic_roughness_texture =
            AddTextureShader(ctx, material_path, "metallic_roughness_tex", *resource.metallic_roughness_texture,
                             {TextureOutputMetallic, TextureOutputRoughness});
    }

    auto *surface = DefinePrim(ctx, surface_path, "Shader");
    if (!surface)
    {
        return material_path;
    }

    SetAttribute(*surface, "info:id", lightusd::Value::MakeToken("UsdPreviewSurface"), "token", true);
    SetAttribute(*surface, "inputs:useSpecularWorkflow", lightusd::Value(int32_t{0}), "int");
    DeclareAttribute(*surface, "outputs:surface", lightusd::TypeId::Token, "token");

    if (!base_color_texture.empty())
    {
        ConnectAttribute(*surface, "inputs:diffuseColor", lightusd::TypeId::Color3f, "color3f",
                         base_color_texture + "." + TextureOutputRgb);
    }
    else
    {
        SetAttribute(*surface, "inputs:diffuseColor", ColorCast(resource.base_color), "color3f");
    }

    if (!emissive_texture.empty())
    {
        ConnectAttribute(*surface, "inputs:emissiveColor", lightusd::TypeId::Color3f, "color3f",
                         emissive_texture + "." + TextureOutputRgb);
    }
    else
    {
        SetAttribute(*surface, "inputs:emissiveColor", ColorCast(resource.emissive_color), "color3f");
    }

    if (!normal_texture.empty())
    {
        ConnectAttribute(*surface, "inputs:normal", lightusd::TypeId::Normal3f, "normal3f",
                         normal_texture + "." + TextureOutputRgb);
    }

    if (!metallic_roughness_texture.empty())
    {
        ConnectAttribute(*surface, "inputs:metallic", lightusd::TypeId::Float, "float",
                         metallic_roughness_texture + "." + TextureOutputMetallic);
        ConnectAttribute(*surface, "inputs:roughness", lightusd::TypeId::Float, "float",
                         metallic_roughness_texture + "." + TextureOutputRoughness);
    }
    else
    {
        SetAttribute(*surface, "inputs:metallic", lightusd::Value(resource.metallic), "float");
        SetAttribute(*surface, "inputs:roughness", lightusd::Value(resource.roughness), "float");
    }

    if (material->GetType() == Material::Dieletric)
    {
        // transmissive material. USDLoader maps opacity < 1 back to DieletricMaterial.
        SetAttribute(*surface, "inputs:opacity", lightusd::Value(0.f), "float");
        SetAttribute(*surface, "inputs:ior", lightusd::Value(resource.eta), "float");
    }

    return material_path;
}

void ExportMesh(ExportContext &ctx, const std::string &parent_path, const MeshPrimitive &primitive)
{
    const auto &mesh = primitive.GetMeshResource();
    if (!mesh || !mesh->Validate())
    {
        Log(Warn, "USDExporter: skipped mesh with invalid data");
        return;
    }

    if (!primitive.GetMaterial())
    {
        Log(Warn, "USDExporter: skipped mesh without material: {}", mesh->name);
        return;
    }

    // the material network is defined first: defining it would move an already defined mesh prim
    const std::string material_path = ExportMaterial(ctx, primitive.GetMaterial());

    const std::string mesh_path = MakeChildPath(
        ctx, parent_path,
        std::format("{}_{}", MakeValidPrimName(mesh->name.empty() ? "mesh" : mesh->name), ctx.num_meshes));
    ctx.num_meshes++;

    auto *geom_mesh = DefinePrim(ctx, mesh_path, "Mesh");
    if (!geom_mesh)
    {
        return;
    }

    {
        std::vector<float> points;
        points.reserve(mesh->vertices.size() * 3);
        for (const auto &v : mesh->vertices)
        {
            points.insert(points.end(), {v.x(), v.y(), v.z()});
        }
        SetAttribute(*geom_mesh, "points", lightusd::Value::MakeFloatCompArray(points, lightusd::TypeId::Point3f, 3),
                     "point3f[]");
    }

    {
        std::vector<float> normals;
        normals.reserve(mesh->normals.size() * 3);
        for (const auto &n : mesh->normals)
        {
            normals.insert(normals.end(), {n.x(), n.y(), n.z()});
        }
        SetAttribute(*geom_mesh, "normals", lightusd::Value::MakeFloatCompArray(normals, lightusd::TypeId::Normal3f, 3),
                     "normal3f[]");
        SetInterpolation(*geom_mesh, "normals", "vertex");
    }

    {
        SetAttribute(*geom_mesh, "faceVertexCounts",
                     lightusd::Value::MakeIntArray(std::vector<int32_t>(mesh->GetNumFaces(), 3)), "int[]");

        std::vector<int32_t> indices(mesh->indices.size());
        for (size_t i = 0; i < mesh->indices.size(); i++)
        {
            indices[i] = static_cast<int32_t>(mesh->indices[i]);
        }
        SetAttribute(*geom_mesh, "faceVertexIndices", lightusd::Value::MakeIntArray(indices), "int[]");
        // the schema fallback is catmullClark, which makes other USD viewers subdivide and ignore our normals
        SetAttribute(*geom_mesh, "subdivisionScheme", lightusd::Value::MakeToken("none"), "token", true);
    }

    if (!mesh->uvs.empty())
    {
        std::vector<float> uvs;
        uvs.reserve(mesh->uvs.size() * 2);
        for (const auto &uv : mesh->uvs)
        {
            uvs.insert(uvs.end(), {uv.x(), uv.y()});
        }
        SetAttribute(*geom_mesh, "primvars:st",
                     lightusd::Value::MakeFloatCompArray(uvs, lightusd::TypeId::Texcoord2f, 2), "texCoord2f[]");
        SetInterpolation(*geom_mesh, "primvars:st", "vertex");
    }

    if (!mesh->tangents.empty())
    {
        std::vector<float> tangents;
        tangents.reserve(mesh->tangents.size() * 4);
        for (const auto &t : mesh->tangents)
        {
            tangents.insert(tangents.end(), {t.x(), t.y(), t.z(), t.w()});
        }
        SetAttribute(*geom_mesh, "primvars:tangents",
                     lightusd::Value::MakeFloatCompArray(tangents, lightusd::TypeId::Float4, 4), "float4[]");
        SetInterpolation(*geom_mesh, "primvars:tangents", "vertex");
    }

    geom_mesh->meta().apiSchemas().emplace_back("MaterialBindingAPI");
    geom_mesh->meta().apiSchemasQualifier() = "prepend";
    geom_mesh->meta().setApiSchemasAuthored();
    geom_mesh->set_relationship_targets("material:binding", {lightusd::Path(material_path)});
}

void ExportCamera(ExportContext &ctx, const std::string &parent_path, const CameraComponent &camera)
{
    auto *geom_camera = DefinePrim(ctx, MakeChildPath(ctx, parent_path, "camera"), "Camera");
    if (!geom_camera)
    {
        return;
    }

    const auto &attribute = camera.GetAttribute();

    SetAttribute(*geom_camera, "projection", lightusd::Value::MakeToken("perspective"), "token");
    // USD lens attributes are in millimeters, ours are in meters
    SetAttribute(*geom_camera, "focalLength", lightusd::Value(attribute.focal_length * 1000.f), "float");
    SetAttribute(*geom_camera, "verticalAperture", lightusd::Value(attribute.sensor_height * 1000.f), "float");
    SetAttribute(*geom_camera, "fStop", lightusd::Value(attribute.aperture), "float");
    SetAttribute(*geom_camera, "focusDistance", lightusd::Value(attribute.focus_distance), "float");
}

void ExportDirectionalLight(ExportContext &ctx, const std::string &parent_path, const DirectionalLight &light)
{
    auto *distant_light = DefinePrim(ctx, MakeChildPath(ctx, parent_path, "light"), "DistantLight");
    if (!distant_light)
    {
        return;
    }

    // our light color carries intensity. direction comes from the parent Xform.
    SetAttribute(*distant_light, "inputs:color", ColorCast(light.GetColor()), "color3f");
    SetAttribute(*distant_light, "inputs:intensity", lightusd::Value(1.f), "float");
}

void ExportSkyLight(ExportContext &ctx, const std::string &parent_path, const SkyLight &light)
{
    const auto &sky_map_path = light.GetSkyMapPath();

    std::string relative_path;
    if (!sky_map_path.empty())
    {
        // copy the sky map file as an asset so the exported scene is self-contained.
        // sky maps can be found either in resources or in generated files (see Image2D::LoadFromFile).
        std::vector<char> data;
        if (light.GetSkyMapData())
        {
            data = *light.GetSkyMapData();
        }
        else
        {
            auto *file_manager = FileManager::GetNativeFileManager();
            data = file_manager->Read(Path::Resource(sky_map_path));
            if (data.empty())
            {
                data = file_manager->Read(Path::Internal(sky_map_path));
            }
        }

        if (data.empty())
        {
            Log(Error, "USDExporter: failed to read sky map {}", sky_map_path);
            ctx.success = false;
            return;
        }

        relative_path = std::string(TextureDirName) + "/" + std::filesystem::path(sky_map_path).filename().string();

        if (!WriteAsset(ctx, relative_path, data))
        {
            ctx.success = false;
            return;
        }
    }

    auto *dome_light = DefinePrim(ctx, MakeChildPath(ctx, parent_path, "sky"), "DomeLight");
    if (!dome_light)
    {
        return;
    }

    if (relative_path.empty())
    {
        // procedural sky: color only
        SetAttribute(*dome_light, "inputs:color", ColorCast(light.GetColor()), "color3f");
    }
    else
    {
        SetAttribute(*dome_light, "inputs:texture:file", lightusd::Value::MakeAssetPath(relative_path), "asset");
    }
    SetAttribute(*dome_light, "inputs:intensity", lightusd::Value(1.f), "float");
}

// returns the authored prim path
std::string ExportNode(ExportContext &ctx, const std::string &parent_path, SceneNode *node)
{
    const std::string path = MakeChildPath(ctx, parent_path, MakeValidPrimName(std::string(node->GetName())));

    if (auto *xform = DefinePrim(ctx, path, "Xform"))
    {
        SetDisplayName(*xform, std::string(node->GetName()));
        SetAttribute(*xform, "xformOp:transform", MatrixCast(node->GetLocalTransform().GetTransformData().matrix()),
                     "matrix4d");
        SetAttribute(*xform, "xformOpOrder", lightusd::Value::MakeTokenArray({"xformOp:transform"}), "token[]", true);
    }

    for (const auto &component : node->GetComponents())
    {
        if (auto *mesh = dynamic_cast<MeshPrimitive *>(component.get()))
        {
            ExportMesh(ctx, path, *mesh);
        }
        else if (auto *camera = dynamic_cast<CameraComponent *>(component.get()))
        {
            ExportCamera(ctx, path, *camera);
        }
        else if (auto *directional_light = dynamic_cast<DirectionalLight *>(component.get()))
        {
            ExportDirectionalLight(ctx, path, *directional_light);
        }
        else if (auto *sky_light = dynamic_cast<SkyLight *>(component.get()))
        {
            ExportSkyLight(ctx, path, *sky_light);
        }
        else
        {
            Log(Warn, "USDExporter: skipped unsupported component on node {}", node->GetName());
        }
    }

    for (const auto &child : node->GetChildren())
    {
        ExportNode(ctx, path, child.get());
    }

    return path;
}

bool SerializeLayer(const lightusd::Layer &layer, bool binary, std::vector<char> *data, std::string *err)
{
    if (binary)
    {
        std::vector<uint8_t> buffer;
        const auto result = lightusd::WriteLayerToUSDCMemory(buffer, layer);
        if (!result.success)
        {
            *err = result.error;
            return false;
        }
        data->assign(buffer.begin(), buffer.end());
        return true;
    }

    std::ostringstream stream;
    const auto result = lightusd::WriteLayer(stream, layer);
    if (!result.success)
    {
        *err = result.error;
        return false;
    }
    const auto text = std::move(stream).str();
    data->assign(text.begin(), text.end());
    return true;
}
} // namespace

bool USDExporter::Export(Scene *scene, const Path &output_file)
{
    ASSERT(scene);

    if (output_file.type == PathType::Resource || !output_file.IsValid())
    {
        Log(Error, "USDExporter: output path must be writable: {}", output_file.path.string());
        return false;
    }

    const auto extension = output_file.path.extension();
    if (extension != ".usda" && extension != ".usdc" && extension != ".usdz")
    {
        Log(Error, "USDExporter: output must be .usda, .usdc or .usdz: {}", output_file.path.string());
        return false;
    }

    ExportContext ctx;
    ctx.output_dir = Path(output_file.path.parent_path(), output_file.type);
    ctx.package = extension == ".usdz";

    auto *file_manager = FileManager::GetNativeFileManager();
    if (!ctx.package &&
        !file_manager->TryCreateDirectory(Path(ctx.output_dir.path / TextureDirName, ctx.output_dir.type)))
    {
        Log(Error, "USDExporter: failed to create output directory {}", ctx.output_dir.path.string());
        return false;
    }

    const std::string root_path = ExportNode(ctx, "", scene->GetRootNode());

    auto &meta = ctx.layer.meta();
    meta.defaultPrim = root_path.substr(1);
    meta.defaultPrim_set = true;
    meta.upAxis = "Z";
    meta.upAxis_set = true;
    meta.metersPerUnit = 1.0;
    meta.metersPerUnit_set = true;

    ctx.layer.finalize();

    std::vector<char> data;
    std::string err;
    if (!SerializeLayer(ctx.layer, extension != ".usda", &data, &err))
    {
        Log(Error, "USDExporter: failed to save {}: {}", output_file.path.string(), err);
        return false;
    }

    if (ctx.package)
    {
        std::vector<uint8_t> package;
        const auto result = lightusd::WriteUSDZFromUSDCAndAssetsToMemory(
            package, reinterpret_cast<const uint8_t *>(data.data()), data.size(), ctx.package_assets);
        if (!result.success)
        {
            Log(Error, "USDExporter: failed to package {}: {}", output_file.path.string(), result.error);
            return false;
        }
        data.assign(package.begin(), package.end());
    }

    if (file_manager->Write(output_file, data).empty())
    {
        Log(Error, "USDExporter: failed to write {}", output_file.path.string());
        return false;
    }

    if (!ctx.success)
    {
        Log(Error, "USDExporter: export finished with errors: {}", output_file.path.string());
        return false;
    }

    Log(Info, "USDExporter: exported scene to {}", output_file.Resolved().string());

    return true;
}
} // namespace sparkle
