#include "io/scene/USDLoader.h"

#include "core/Enum.h"
#include "core/Exception.h"
#include "core/FileManager.h"
#include "core/Logger.h"
#include "io/Mesh.h"
#include "io/TextureCookJob.h"
#include "scene/SceneNode.h"
#include "scene/component/camera/OrbitCameraComponent.h"
#include "scene/component/light/DirectionalLight.h"
#include "scene/component/light/SkyLight.h"
#include "scene/component/primitive/MeshPrimitive.h"
#include "scene/material/DieletricMaterial.h"
#include "scene/material/MaterialManager.h"
#include "scene/material/PbrMaterial.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <load-usd.hh>
#include <reader/usdz-reader.hh>
#include <span>
#include <stage/stage.hh>
#include <tydra/render-converter.hh>
#include <unordered_map>
#include <utility>

namespace sparkle
{
namespace tydra = lightusd::tydra;

static Mat4x4 MatrixCast(const tydra::Matrix4 &v)
{
    Mat4x4 eigen_matrix;
    for (auto i = 0; i < 4; i++)
    {
        for (auto j = 0; j < 4; j++)
        {
            eigen_matrix(j, i) = static_cast<Scalar>(v(i, j));
        }
    }

    return eigen_matrix;
}

static Vector3 MatrixCast(const tydra::Float3 &v)
{
    return {v.x, v.y, v.z};
}

static Vector3 MatrixCast(const tydra::Float4 &v)
{
    return {v.x, v.y, v.z};
}

struct USDLoaderContext
{
    Scene *scene;
    const Path &asset_root;
    const lightusd::Stage &stage;
    const tydra::RenderScene &render_scene;
    // the .usdz package the scene was read from, null for a plain USD file
    const lightusd::USDZReader *package;
    // decoded once per tydra image, keyed by image id
    std::unordered_map<int32_t, std::shared_ptr<const Image2D>> &decoded_images;
    // created once per tydra material, keyed by material id
    std::unordered_map<int32_t, std::shared_ptr<Material>> &materials;
};

// the original scene object name, kept by USDExporter as displayName metadata
static std::string GetDisplayName(const USDLoaderContext &ctx, const std::string &prim_path,
                                  const std::string &prim_name)
{
    const auto prim = ctx.stage.GetPrimAtPath(prim_path);
    if (prim.IsValid() && !prim.GetMeta().displayName().empty())
    {
        return prim.GetMeta().displayName();
    }

    return prim_name;
}

// returns the element of a tydra array indexed by node.data_id, or nullptr when the node has none
template <typename T> static const T *GetNodeData(const tydra::SceneNode &node, const std::vector<T> &data)
{
    if (node.data_id < 0 || static_cast<size_t>(node.data_id) >= data.size())
    {
        Log(Warn, "USDLoader: {} has no converted data. node: {}", Enum2Str(node.type), node.prim_path);
        return nullptr;
    }

    return &data[static_cast<size_t>(node.data_id)];
}

static std::shared_ptr<CameraComponent> LoadCamera(const tydra::SceneNode &node, const USDLoaderContext &ctx)
{
    const auto *render_camera = GetNodeData(node, ctx.render_scene.cameras);
    if (!render_camera)
    {
        return nullptr;
    }

    if (render_camera->type != tydra::CameraType::Perspective)
    {
        ASSERT_F(false, "USDLoader: only perspective camera is supported for now. node: {}.", node.prim_path);
        return nullptr;
    }

    CameraComponent::Attribute attribute;

    // USD lens attributes are in millimeters, ours are in meters
    attribute.focal_length = render_camera->focal_length * 0.001f;
    attribute.sensor_height = render_camera->vertical_aperture * 0.001f;

    // 0 means no depth of field. fall back to our default.
    if (render_camera->fstop > 0.f)
    {
        attribute.aperture = render_camera->fstop;
    }

    // the schema fallback is 0, which means no focus distance. fall back to our default.
    if (render_camera->focus_distance > 0.f)
    {
        attribute.focus_distance = render_camera->focus_distance * ctx.render_scene.meters_per_unit;
    }

    return std::make_shared<OrbitCameraComponent>(attribute);
}

static std::shared_ptr<Image2D> CopyImage(const Image2D &source, PixelFormat format)
{
    const auto *pixels = source.GetRawData();
    auto copy = std::make_shared<Image2D>(source.GetWidth(), source.GetHeight(), format,
                                          std::vector<uint8_t>(pixels, pixels + source.GetStorageSize()));
    copy->SetName(source.GetName());
    return copy;
}

// the content of the package entry asset_path names. empty if there is no such entry.
static std::span<const char> FindPackageEntry(const lightusd::USDZReader &package, const std::string &asset_path)
{
    const auto name = std::filesystem::path(asset_path).lexically_normal().generic_string();
    for (size_t i = 0; i < package.NumEntries(); i++)
    {
        if (package.EntryName(i) == name)
        {
            return {reinterpret_cast<const char *>(package.EntryData(i)), package.EntrySize(i)};
        }
    }
    return {};
}

// a package's assets are named as if they were files under the package file, e.g. "scene.usdz/textures/a.png"
static std::filesystem::path GetAssetParent(const USDLoaderContext &ctx)
{
    return ctx.package ? ctx.asset_root.path : ctx.asset_root.path.parent_path();
}

// package_entry is the image's content for a package, empty otherwise
static std::shared_ptr<const Image2D> DecodeImage(const USDLoaderContext &ctx, int32_t image_id, const Path &file_path,
                                                  std::span<const char> package_entry)
{
    if (auto it = ctx.decoded_images.find(image_id); it != ctx.decoded_images.end())
    {
        return it->second;
    }

    std::shared_ptr<Image2D> decoded = std::make_shared<Image2D>();
    const bool loaded = ctx.package ? decoded->LoadFromMemory(package_entry, file_path.path.string())
                                    : decoded->LoadFromFile(file_path);
    if (!loaded)
    {
        decoded = nullptr;
    }
    // tydra resolves the authored sourceColorSpace, "auto" included. only sRGB gamma-decodes.
    else if (ctx.render_scene.images[static_cast<size_t>(image_id)].color_space == tydra::ColorSpace::sRGB &&
             decoded->GetFormat() == PixelFormat::R8G8B8A8Unorm)
    {
        decoded = CopyImage(*decoded, PixelFormat::R8G8B8A8Srgb);
    }

    ctx.decoded_images.emplace(image_id, decoded);
    return decoded;
}

static std::shared_ptr<Image2D> CreateTexture(const USDLoaderContext &ctx, size_t texture_id,
                                              TextureCompression::Profile profile)
{
    const auto image_id = ctx.render_scene.textures[texture_id].image_id;
    if (image_id < 0)
    {
        Log(Error, "USDLoader: texture has no image. texture id: {}", texture_id);
        return nullptr;
    }

    const auto &image = ctx.render_scene.images[static_cast<size_t>(image_id)];

    // asset paths are relative to the USD file, in the same storage domain as the file itself.
    // path-join and normalize: archive-backed storage (e.g. Android assets) needs ".." resolved for literal lookups.
    const auto asset_parent = GetAssetParent(ctx);
    const Path file_path((asset_parent / image.asset_identifier).lexically_normal(), ctx.asset_root.type);

    // artifact identities exist only for packaged content: exported or external scenes load their textures raw
    const std::string identity =
        ctx.asset_root.type == PathType::Resource ? MakeTextureIdentity(asset_parent, image.asset_identifier) : "";

    const auto package_entry =
        ctx.package ? FindPackageEntry(*ctx.package, image.asset_identifier) : std::span<const char>{};
    const bool found = ctx.package ? !package_entry.empty() : FileManager::GetNativeFileManager()->Exists(file_path);
    if (!found)
    {
        // inside a stripped package the cooked artifact fully replaces the source, so resolve by identity alone
        if (!identity.empty())
        {
            return ResolveMaterialTexture(nullptr, identity, profile);
        }

        Log(Error, "USDLoader: texture file not found: {}", image.asset_identifier);
        return nullptr;
    }

    const auto decoded = DecodeImage(ctx, image_id, file_path, package_entry);
    if (!decoded)
    {
        return nullptr;
    }

    auto texture = CopyImage(*decoded, decoded->GetFormat());

    if (identity.empty())
    {
        return texture;
    }
    texture->SetName(identity);

    return ResolveMaterialTexture(texture, identity, profile);
}

static bool IsPerPoint(tydra::Interpolation interpolation)
{
    return interpolation == tydra::Interpolation::Vertex || interpolation == tydra::Interpolation::Varying;
}

static bool CanShareVertices(tydra::Interpolation interpolation)
{
    return IsPerPoint(interpolation) || interpolation == tydra::Interpolation::Constant;
}

static void UpdateBounds(Mesh &mesh)
{
    Vector3 p_min = mesh.vertices[0];
    Vector3 p_max = mesh.vertices[0];
    for (const auto &v : mesh.vertices)
    {
        p_min = p_min.cwiseMin(v);
        p_max = p_max.cwiseMax(v);
    }

    mesh.center = (p_max + p_min) * 0.5f;
    mesh.extent = (p_max - p_min) * 0.5f;
}

// tydra keeps every attribute in its authored interpolation and triangulates the topology. per-point and
// constant attributes share the points' vertices; any uniform or face-varying attribute expands the mesh to
// one vertex per triangle corner.
static std::shared_ptr<Mesh> LoadMeshData(const tydra::SceneNode &node, const tydra::RenderMesh &render_mesh)
{
    if (!render_mesh.is_triangulated || render_mesh.triangulated_indices.empty() ||
        render_mesh.triangulated_face_vertex_indices.size() != render_mesh.triangulated_indices.size())
    {
        Log(Warn, "USDLoader: Mesh {} is not triangulated. Skipped.", node.prim_path);
        return nullptr;
    }

    ASSERT(render_mesh.has_normals());

    const bool has_uvs = render_mesh.has_texcoords();
    const bool has_tangents = render_mesh.has_tangents();
    const bool shared_vertices = CanShareVertices(render_mesh.normals_interp) &&
                                 (!has_uvs || CanShareVertices(render_mesh.texcoords_0_interp)) &&
                                 (!has_tangents || CanShareVertices(render_mesh.tangents_interp));

    const size_t corner_count = render_mesh.triangulated_indices.size();
    const size_t vertex_count = shared_vertices ? render_mesh.point_count() : corner_count;

    // uniform attributes are indexed by authored face; triangulation records each face's triangle range
    std::vector<uint32_t> triangle_faces;
    if (!shared_vertices)
    {
        const auto &offsets = render_mesh.face_triangle_offsets;
        if (offsets.empty() || static_cast<size_t>(offsets.back()) * 3 != corner_count)
        {
            Log(Warn, "USDLoader: Mesh {} has no triangle-to-face mapping. Skipped.", node.prim_path);
            return nullptr;
        }

        triangle_faces.resize(corner_count / 3);
        for (uint32_t face = 0; face + 1 < offsets.size(); face++)
        {
            std::fill(triangle_faces.begin() + offsets[face], triangle_faces.begin() + offsets[face + 1], face);
        }
    }

    auto mesh = std::make_shared<Mesh>();
    mesh->name = node.name;
    mesh->vertices.resize(vertex_count);
    mesh->normals.resize(vertex_count);
    mesh->uvs.resize(has_uvs ? vertex_count : 0);
    mesh->tangents.resize(has_tangents ? vertex_count : 0);
    mesh->indices.resize(corner_count);

    for (size_t c = 0; c < corner_count; c++)
    {
        mesh->indices[c] = shared_vertices ? render_mesh.triangulated_indices[c] : static_cast<unsigned>(c);
    }

    for (size_t v = 0; v < vertex_count; v++)
    {
        const size_t point = shared_vertices ? v : render_mesh.triangulated_indices[v];
        const auto element = [&](tydra::Interpolation interpolation) -> size_t {
            switch (interpolation)
            {
            case tydra::Interpolation::Constant:
                return 0;
            case tydra::Interpolation::Uniform:
                return triangle_faces[v / 3];
            case tydra::Interpolation::FaceVarying:
                return render_mesh.triangulated_face_vertex_indices[v];
            default:
                return point;
            }
        };

        std::array<float, 4> value{};

        render_mesh.points.read3(point * 3, value.data());
        mesh->vertices[v] = {value[0], value[1], value[2]};

        render_mesh.normals.read3(element(render_mesh.normals_interp) * 3, value.data());
        mesh->normals[v] = {value[0], value[1], value[2]};

        if (has_uvs)
        {
            render_mesh.texcoords_0.read2(element(render_mesh.texcoords_0_interp) * 2, value.data());
            mesh->uvs[v] = {value[0], value[1]};
        }

        if (has_tangents)
        {
            render_mesh.tangents.read_n<4>(element(render_mesh.tangents_interp) * 4, value.data());
            mesh->tangents[v] = {value[0], value[1], value[2], value[3]};
        }
    }

    UpdateBounds(*mesh);

    if (mesh->tangents.empty())
    {
        mesh->tangents.reserve(mesh->vertices.size());
        for (size_t i = 0; i < mesh->vertices.size(); i++)
        {
            const Vector3 major_axis = utilities::GetPossibleMajorAxis(mesh->normals[i]);
            mesh->tangents.emplace_back(
                utilities::ConcatVector(mesh->normals[i].cross(major_axis).cross(mesh->normals[i]), 1.0f));
        }
    }

    ASSERT(mesh->Validate());

    return mesh;
}

static std::shared_ptr<Material> LoadMaterial(const tydra::RenderMaterial &render_material, const USDLoaderContext &ctx)
{
    auto &material_manager = MaterialManager::Instance();

    MaterialResource material_resource;

    bool is_dieletric = false;

    if (render_material.preview_surface)
    {
        const auto &surface_shader = *render_material.preview_surface;

        // a transmissive UsdPreviewSurface maps to our dieletric material (see USDExporter)
        is_dieletric = !surface_shader.opacity.is_texture() && surface_shader.opacity.as_float() < 1.f;

        if (surface_shader.diffuse_color.is_texture())
        {
            material_resource.base_color_texture = CreateTexture(
                ctx, static_cast<size_t>(surface_shader.diffuse_color.texture_id), TextureCompression::Profile::Color);
        }
        else
        {
            material_resource.base_color = MatrixCast(surface_shader.diffuse_color.value);
        }

        if (surface_shader.emissive_color.is_texture())
        {
            material_resource.emissive_texture = CreateTexture(
                ctx, static_cast<size_t>(surface_shader.emissive_color.texture_id), TextureCompression::Profile::Color);

            // the texture is multiplied by emissive_color, whose default of Zeros would erase it
            material_resource.emissive_color = Ones;
        }
        else
        {
            material_resource.emissive_color = MatrixCast(surface_shader.emissive_color.value);
        }

        if (surface_shader.normal.is_texture())
        {
            material_resource.normal_texture = CreateTexture(ctx, static_cast<size_t>(surface_shader.normal.texture_id),
                                                             TextureCompression::Profile::Normal);
        }

        if (surface_shader.metallic.is_texture())
        {
            // Curretly we assume metallic and roughness are packed into a single texture.
            // the b/g channel connections may get distinct tydra texture entries, but must share one image.
            ASSERT(surface_shader.roughness.is_texture());

            const auto &textures = ctx.render_scene.textures;
            ASSERT_EQUAL(textures[static_cast<size_t>(surface_shader.metallic.texture_id)].image_id,
                         textures[static_cast<size_t>(surface_shader.roughness.texture_id)].image_id);

            material_resource.metallic_roughness_texture = CreateTexture(
                ctx, static_cast<size_t>(surface_shader.metallic.texture_id), TextureCompression::Profile::Data);
        }
        else
        {
            material_resource.metallic = surface_shader.metallic.as_float();
            material_resource.roughness = surface_shader.roughness.as_float();
        }
    }

    material_resource.name = GetDisplayName(ctx, render_material.prim_path, render_material.name);

    if (is_dieletric)
    {
        material_resource.eta = render_material.preview_surface->ior.as_float();
        return material_manager.CreateMaterial<DieletricMaterial>(material_resource);
    }

    material_resource.eta = 0;
    return material_manager.CreateMaterial<PbrMaterial>(material_resource);
}

// meshes bound to the same USD material share one material. an unbound mesh gets the default material.
static std::shared_ptr<Material> GetMaterial(int32_t material_id, const USDLoaderContext &ctx)
{
    if (material_id < 0)
    {
        return MaterialManager::Instance().GetDefaultMaterial();
    }

    if (auto it = ctx.materials.find(material_id); it != ctx.materials.end())
    {
        return it->second;
    }

    auto material = LoadMaterial(ctx.render_scene.materials[static_cast<size_t>(material_id)], ctx);
    ctx.materials.emplace(material_id, material);
    return material;
}

// the triangles of mesh whose group is the given one, with only the vertices they use. null if there are none.
static std::shared_ptr<Mesh> ExtractTriangles(const Mesh &mesh, const std::vector<int32_t> &triangle_groups,
                                              int32_t group, std::string name)
{
    auto group_mesh = std::make_shared<Mesh>();
    group_mesh->name = std::move(name);

    constexpr auto Unused = std::numeric_limits<unsigned>::max();
    std::vector<unsigned> vertex_remap(mesh.vertices.size(), Unused);
    for (size_t triangle = 0; triangle < triangle_groups.size(); triangle++)
    {
        if (triangle_groups[triangle] != group)
        {
            continue;
        }

        for (size_t corner = triangle * 3; corner < triangle * 3 + 3; corner++)
        {
            const auto vertex = mesh.indices[corner];
            if (vertex_remap[vertex] == Unused)
            {
                vertex_remap[vertex] = group_mesh->GetNumVertices();
                group_mesh->vertices.push_back(mesh.vertices[vertex]);
                group_mesh->normals.push_back(mesh.normals[vertex]);
                group_mesh->tangents.push_back(mesh.tangents[vertex]);
                if (!mesh.uvs.empty())
                {
                    group_mesh->uvs.push_back(mesh.uvs[vertex]);
                }
            }
            group_mesh->indices.push_back(vertex_remap[vertex]);
        }
    }

    if (group_mesh->indices.empty())
    {
        return nullptr;
    }

    UpdateBounds(*group_mesh);
    return group_mesh;
}

static std::shared_ptr<MeshPrimitive> CreateMeshPrimitive(std::shared_ptr<Mesh> mesh, int32_t material_id,
                                                          const USDLoaderContext &ctx)
{
    auto mesh_primitive = std::make_shared<MeshPrimitive>(std::move(mesh));
    mesh_primitive->SetMaterial(GetMaterial(material_id, ctx));
    return mesh_primitive;
}

// a mesh with GeomSubset material bindings splits into one primitive per subset, plus one with the mesh's own
// binding for the triangles no subset holds
static std::vector<std::shared_ptr<MeshPrimitive>> LoadMesh(const tydra::SceneNode &node, const USDLoaderContext &ctx)
{
    const auto *render_mesh = GetNodeData(node, ctx.render_scene.meshes);
    if (!render_mesh)
    {
        return {};
    }

    auto mesh = LoadMeshData(node, *render_mesh);
    if (!mesh)
    {
        return {};
    }

    const auto &subsets = render_mesh->material_subsets;
    if (subsets.empty())
    {
        return {CreateMeshPrimitive(mesh, render_mesh->material_id, ctx)};
    }

    // subset ranges count triangles. a subset may span several ranges that share its name; the first range stands
    // for the subset, and a triangle in several subsets belongs to the first.
    constexpr int32_t NoSubset = -1;
    std::vector<int32_t> triangle_groups(mesh->GetNumFaces(), NoSubset);
    std::vector<int32_t> groups{NoSubset};
    for (size_t i = 0; i < subsets.size(); i++)
    {
        const auto first = std::ranges::find(subsets, subsets[i].name, &tydra::RenderMesh::MaterialSubset::name);
        const auto group = static_cast<int32_t>(first - subsets.begin());
        if (std::cmp_equal(group, i))
        {
            groups.push_back(group);
        }

        const size_t end = std::min<size_t>(subsets[i].face_start + subsets[i].face_count, triangle_groups.size());
        for (size_t triangle = subsets[i].face_start; triangle < end; triangle++)
        {
            if (triangle_groups[triangle] == NoSubset)
            {
                triangle_groups[triangle] = group;
            }
        }
    }

    std::vector<std::shared_ptr<MeshPrimitive>> primitives;
    for (const auto group : groups)
    {
        std::string name = mesh->name;
        int32_t material_id = render_mesh->material_id;
        if (group != NoSubset)
        {
            const auto &subset = subsets[static_cast<size_t>(group)];
            name = std::format("{}_{}", mesh->name, subset.name);
            material_id = subset.material_id;
        }

        if (auto group_mesh = ExtractTriangles(*mesh, triangle_groups, group, std::move(name)))
        {
            primitives.emplace_back(CreateMeshPrimitive(std::move(group_mesh), material_id, ctx));
        }
    }

    return primitives;
}

static const tydra::RenderLight *GetRenderLight(const tydra::SceneNode &node, const USDLoaderContext &ctx,
                                                tydra::LightType expected_type)
{
    const auto *render_light = GetNodeData(node, ctx.render_scene.lights);
    if (render_light && render_light->type != expected_type)
    {
        Log(Warn, "USDLoader: {} has incompatible converted light data. node: {}", Enum2Str(node.type), node.prim_path);
        return nullptr;
    }

    return render_light;
}

static Vector3 GetLightColor(const tydra::RenderLight &light)
{
    return MatrixCast(light.color) * (light.intensity * std::exp2(light.exposure));
}

static std::shared_ptr<DirectionalLight> LoadDirectionalLight(const tydra::SceneNode &node, const USDLoaderContext &ctx)
{
    const auto *render_light = GetRenderLight(node, ctx, tydra::LightType::Directional);
    if (!render_light)
    {
        return nullptr;
    }

    auto light = std::make_shared<DirectionalLight>();
    light->SetColor(GetLightColor(*render_light));
    return light;
}

static std::shared_ptr<SkyLight> LoadSkyLight(const tydra::SceneNode &node, const USDLoaderContext &ctx)
{
    const auto *render_light = GetRenderLight(node, ctx, tydra::LightType::Dome);
    if (!render_light)
    {
        return nullptr;
    }

    auto light = std::make_shared<SkyLight>();
    light->SetColor(GetLightColor(*render_light));

    const auto texture_id = render_light->params.dome.texture_id;
    if (texture_id < 0 || static_cast<size_t>(texture_id) >= ctx.render_scene.images.size())
    {
        return light;
    }

    // the texture path is relative to the USD file
    const auto &sky_map = ctx.render_scene.images[static_cast<size_t>(texture_id)];
    auto sky_map_path = (GetAssetParent(ctx) / sky_map.asset_identifier).lexically_normal().string();

    if (!ctx.package)
    {
        light->SetSkyMap(sky_map_path);
        return light;
    }

    const auto entry = FindPackageEntry(*ctx.package, sky_map.asset_identifier);
    if (entry.empty())
    {
        Log(Error, "USDLoader: sky map not found in package: {}", sky_map.asset_identifier);
        return light;
    }
    // the sky light cooks asynchronously, after the package buffer is gone
    light->SetSkyMap(sky_map_path, std::make_shared<const std::vector<char>>(entry.begin(), entry.end()));

    return light;
}

static bool IsGroupPrim(const USDLoaderContext &ctx, const tydra::SceneNode &node)
{
    const auto prim = ctx.stage.GetPrimAtPath(node.prim_path);
    if (!prim.IsValid())
    {
        return false;
    }

    const auto &type_name = prim.GetTypeName();
    return type_name.empty() || type_name == "Xform" || type_name == "Scope";
}

// a Mesh prim with its own transform gets a child node that carries it. USDExporter writes meshes without one, which
// attach to their parent node.
static void AttachMesh(SceneNode &parent, const tydra::SceneNode &node, const USDLoaderContext &ctx)
{
    const auto primitives = LoadMesh(node, ctx);
    const Mat4x4 transform = MatrixCast(node.local_transform);

    std::shared_ptr<SceneNode> mesh_node;
    if (!primitives.empty() && transform != Mat4x4::Identity())
    {
        mesh_node = std::make_shared<SceneNode>(ctx.scene, GetDisplayName(ctx, node.prim_path, node.name));
        mesh_node->SetTransform(transform);
    }

    auto &owner = mesh_node ? *mesh_node : parent;
    for (const auto &primitive : primitives)
    {
        owner.AddComponent(primitive);
    }

    if (mesh_node)
    {
        parent.AddChild(mesh_node);
    }
}

static std::shared_ptr<SceneNode> LoadNode(const tydra::SceneNode &node, const USDLoaderContext &ctx)
{
    auto scene_node = std::make_shared<SceneNode>(ctx.scene, GetDisplayName(ctx, node.prim_path, node.name));

    scene_node->SetTransform(MatrixCast(node.local_transform));

    for (const auto child_id : node.children)
    {
        const auto &child = ctx.render_scene.nodes[static_cast<size_t>(child_id)];

        std::shared_ptr<Component> component;

        switch (child.type)
        {
        case tydra::NodeType::Xform:
            // tydra also reports prims of unknown types (materials, shaders) as Xform nodes
            if (!IsGroupPrim(ctx, child))
            {
                continue;
            }
            if (auto child_node = LoadNode(child, ctx))
            {
                scene_node->AddChild(child_node);
            }
            continue;
        case tydra::NodeType::Mesh:
            AttachMesh(*scene_node, child, ctx);
            continue;
        case tydra::NodeType::Camera:
            component = LoadCamera(child, ctx);
            break;
        case tydra::NodeType::DirectionalLight:
            component = LoadDirectionalLight(child, ctx);
            break;
        case tydra::NodeType::DomeLight:
            component = LoadSkyLight(child, ctx);
            break;
        default:
            Log(Warn, "USDLoader: Skipped unsupported node type {}. node: {}", Enum2Str(child.type), child.prim_path);
            continue;
        }

        if (component)
        {
            scene_node->AddComponent(component);
        }
    }

    return scene_node;
}

// the engine is z-up in meters, a stage declares its own up axis and unit
static void ConvertStageConventions(SceneNode &root, const tydra::RenderScene &render_scene)
{
    const bool is_y_up = render_scene.up_axis == tydra::RenderScene::UpAxis::Y;
    if (!is_y_up && utilities::NearlyEqual(render_scene.meters_per_unit, 1.f))
    {
        return;
    }

    Mat4x4 conversion = Mat4x4::Identity();
    if (is_y_up)
    {
        conversion.topLeftCorner<3, 3>() =
            Eigen::AngleAxis<Scalar>(utilities::ToRadian(90.0f), Right).toRotationMatrix();
    }
    conversion.topLeftCorner<3, 3>() *= render_scene.meters_per_unit;

    const Mat4x4 root_transform = conversion * root.GetLocalTransform().GetMatrix();
    root.SetTransform(root_transform);
}

static std::shared_ptr<SceneNode> LoadScene(const Path &asset_root, const lightusd::Stage &stage,
                                            const lightusd::USDZReader *package, Scene *scene)
{
    // texture pixels are decoded by CreateTexture through the file manager, so tydra only records the asset paths
    tydra::ConverterConfig config;
    config.material.load_textures = false;

    tydra::RenderSceneConverter converter(config);
    const auto result = converter.Convert(stage);
    for (const auto &warning : result.warnings)
    {
        Log(Warn, "USDLoader: ConvertToRenderScene WARN: {}", warning);
    }

    if (!result.success)
    {
        Log(Error, "USDLoader: Failed to convert USD Stage to render data: {}", result.error);
        return nullptr;
    }

    const auto &render_scene = result.scene;

    int32_t root_id = -1;
    if (auto it = render_scene.node_by_path.find("/" + render_scene.default_prim);
        !render_scene.default_prim.empty() && it != render_scene.node_by_path.end())
    {
        root_id = it->second;
    }
    else if (!render_scene.root_nodes.empty())
    {
        root_id = render_scene.root_nodes.front();
    }

    if (root_id < 0)
    {
        Log(Error, "USDLoader: no root prim in {}", asset_root.path.string());
        return nullptr;
    }

    std::unordered_map<int32_t, std::shared_ptr<const Image2D>> decoded_images;
    std::unordered_map<int32_t, std::shared_ptr<Material>> materials;
    USDLoaderContext ctx{
        .scene = scene,
        .asset_root = asset_root,
        .stage = stage,
        .render_scene = render_scene,
        .package = package,
        .decoded_images = decoded_images,
        .materials = materials,
    };

    auto root_node = LoadNode(render_scene.nodes[static_cast<size_t>(root_id)], ctx);
    ConvertStageConventions(*root_node, render_scene);

    return root_node;
}

std::shared_ptr<SceneNode> USDLoader::Load(Scene *scene)
{
    auto path_string = asset_root_.path.string();

    auto data = FileManager::GetNativeFileManager()->Read(asset_root_);

    if (data.empty())
    {
        Log(Error, "USDLoader: failed to load file {}", path_string);
        return nullptr;
    }

    lightusd::Stage stage;
    std::string warn;
    std::string err;

    // Auto detect USDA/USDC/USDZ
    bool ret =
        lightusd::LoadUSDFromMemory(reinterpret_cast<const uint8_t *>(data.data()), data.size(), &stage, &warn, &err);

    if (!warn.empty())
    {
        Log(Warn, "USDLoader: loading file {} with warning {}", path_string, warn);
    }

    if (!ret)
    {
        Log(Error, "USDLoader: loading file {} failed. {}", path_string, err);
        return nullptr;
    }

    Log(Debug, "USDLoader: loading file {} ok", path_string);

    // textures and the sky map of a .usdz are its entries. the reader borrows data, which outlives the load.
    lightusd::USDZReader package;
    const bool is_package = asset_root_.path.extension() == ".usdz";
    if (is_package && !package.Open(reinterpret_cast<const uint8_t *>(data.data()), data.size()))
    {
        Log(Error, "USDLoader: failed to read package {}. {}", path_string, package.Error());
        return nullptr;
    }

    auto root_node = LoadScene(asset_root_, stage, is_package ? &package : nullptr, scene);
    if (root_node)
    {
        root_node->SetName(asset_root_.path.string());
    }

    return root_node;
}
} // namespace sparkle
