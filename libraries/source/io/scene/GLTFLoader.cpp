#include "io/scene/GLTFLoader.h"

#include "core/FileManager.h"
#include "core/Logger.h"
#include "core/ThreadManager.h"
#include "io/ImageTypes.h"
#include "io/Material.h"
#include "io/Mesh.h"
#include "io/TextureCookJob.h"
#include "scene/component/primitive/MeshPrimitive.h"
#include "scene/material/MaterialManager.h"
#include "scene/material/PbrMaterial.h"

// use our own stb headers instead of the bundled version from gltf
#define TINYGLTF_NO_INCLUDE_STB_IMAGE
#define TINYGLTF_NO_INCLUDE_STB_IMAGE_WRITE
#include <stb_image.h>
#include <stb_image_write.h>

#define TINYGLTF_USE_CPP14

#if FRAMEWORK_ANDROID
#define TINYGLTF_ANDROID_LOAD_FROM_ASSETS
#endif

#define TINYGLTF_IMPLEMENTATION
#include <attic/tiny_gltf.h>

#include <algorithm>
#include <numeric>
#include <string_view>

namespace sparkle
{
/// Adapts an array of bytes to an array of T. Will advace of byte_stride each
/// elements.
template <typename T> struct ArrayAdapter
{
    const unsigned char *dataPtr;
    const size_t elemCount;
    const size_t stride;

    ArrayAdapter(const unsigned char *ptr, size_t count, size_t byte_stride)
        : dataPtr(ptr), elemCount(count), stride(byte_stride)
    {
    }

    /// Returns a *copy* of a single element. Can't be used to modify it.
    const T &operator[](size_t pos) const
    {
        ASSERT_F(pos < elemCount,
                 "Tried to access beyond the last element of an array adapter with count {} while getting elemnet "
                 "number {}",
                 std::to_string(elemCount).c_str(), std::to_string(pos).c_str());

        return *(reinterpret_cast<const T *>(dataPtr + pos * stride));
    }
};

/// Interface of any adapted array that returns ingeger data
struct IntArrayBase
{
    virtual ~IntArrayBase() = default;
    virtual unsigned int operator[](size_t) const = 0;
    [[nodiscard]] virtual size_t Size() const = 0;
};

/// An array that loads interger types, returns them as int
template <class T> struct IntArray : public IntArrayBase
{
    ArrayAdapter<T> adapter;

    explicit IntArray(const ArrayAdapter<T> &a) : adapter(a)
    {
    }

    unsigned int operator[](size_t position) const override
    {
        return static_cast<unsigned int>(adapter[position]);
    }

    [[nodiscard]] size_t Size() const override
    {
        return adapter.elemCount;
    }
};

template <typename T> struct VectorArray
{
    ArrayAdapter<T> adapter;

    explicit VectorArray(const ArrayAdapter<T> &a) : adapter(a)
    {
    }

    const T &operator[](size_t position) const
    {
        return adapter[position];
    }

    [[nodiscard]] size_t Size() const
    {
        return adapter.elemCount;
    }
};

template <typename SourceType, typename TargetType> static void ConvertVectorType(const SourceType &v, TargetType &vec)
{
    for (unsigned i = 0; i < std::min(static_cast<unsigned>(SourceType::SizeAtCompileTime),
                                      static_cast<unsigned>(TargetType::SizeAtCompileTime));
         i++)
    {
        vec[i] = static_cast<TargetType::Scalar>(v[i]);
    }
}

template <typename SourceType, typename TargetType>
static void LoadVaryingBufferToArray(std::vector<TargetType> &array, const unsigned char *data_ptr, size_t count,
                                     size_t byte_stride)
{
    const VectorArray<SourceType> buffer({data_ptr, count, byte_stride});
    array.resize(count);

    // For each triangle :
    for (size_t i = 0; i < count; ++i)
    {
        ConvertVectorType(buffer[i], array[i]);
    }
}

template <typename TargetType>
static void LoadVaryingBufferToArray(int type, int component_type, std::vector<TargetType> &array,
                                     const unsigned char *data_ptr, size_t count, size_t byte_stride)
{
    switch (type)
    {
    case TINYGLTF_TYPE_VEC4: {
        switch (component_type)
        {
        case TINYGLTF_COMPONENT_TYPE_FLOAT:
            LoadVaryingBufferToArray<Vector4>(array, data_ptr, count, byte_stride);
            break;
        case TINYGLTF_COMPONENT_TYPE_DOUBLE:
            LoadVaryingBufferToArray<Vector4d>(array, data_ptr, count, byte_stride);
            break;
        default:
            UnImplemented(component_type);
        }

        break;
    }
    case TINYGLTF_TYPE_VEC3: {
        switch (component_type)
        {
        case TINYGLTF_COMPONENT_TYPE_FLOAT:
            LoadVaryingBufferToArray<Vector3>(array, data_ptr, count, byte_stride);
            break;
        case TINYGLTF_COMPONENT_TYPE_DOUBLE:
            LoadVaryingBufferToArray<Vector3d>(array, data_ptr, count, byte_stride);
            break;
        default:
            UnImplemented(component_type);
        }

        break;
    }
    case TINYGLTF_TYPE_VEC2: {
        switch (component_type)
        {
        case TINYGLTF_COMPONENT_TYPE_FLOAT:
            LoadVaryingBufferToArray<Vector2>(array, data_ptr, count, byte_stride);
            break;
        case TINYGLTF_COMPONENT_TYPE_DOUBLE:
            LoadVaryingBufferToArray<Vector2d>(array, data_ptr, count, byte_stride);
            break;
        default:
            UnImplemented(component_type);
        }

        break;
    }
    default:
        UnImplemented(type);
    }
}

static void LoadPositionArray(Mesh &loaded_mesh, const tinygltf::Accessor &attrib_accessor,
                              const unsigned char *data_ptr, size_t count, size_t byte_stride)
{
    const Vector3 p_min = utilities::Vector2Vec3(attrib_accessor.minValues);
    const Vector3 p_max = utilities::Vector2Vec3(attrib_accessor.maxValues);

    loaded_mesh.center = (p_max + p_min) * 0.5f;
    loaded_mesh.extent = (p_max - p_min) * 0.5f;

    ASSERT_EQUAL(attrib_accessor.type, TINYGLTF_TYPE_VEC3);
    LoadVaryingBufferToArray(attrib_accessor.type, attrib_accessor.componentType, loaded_mesh.vertices, data_ptr, count,
                             byte_stride);
}

static std::shared_ptr<Image2D> CreateImage2D(const tinygltf::Image &image, bool is_linear)
{
    if (image.component != 4)
    {
        // gltf should have made sure it to be 4
        UnImplemented(image.component);
        return nullptr;
    }

    PixelFormat format = PixelFormat::Count;
    switch (image.pixel_type)
    {
    case TINYGLTF_COMPONENT_TYPE_BYTE:
    case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE:
        format = is_linear ? PixelFormat::R8G8B8A8Unorm : PixelFormat::R8G8B8A8Srgb;
        break;
    default:
        UnImplemented(image.pixel_type);
        return nullptr;
    }

    return std::make_shared<Image2D>(image.width, image.height, format, image.image);
}

static std::shared_ptr<Image2D> CreateTexture(const tinygltf::Model &model, uint32_t texture_index,
                                              TextureCompression::Profile profile, const std::string &model_dir,
                                              PathType path_type)
{
    if (texture_index == UINT_MAX)
    {
        return nullptr;
    }
    auto image_index = static_cast<unsigned>(model.textures[texture_index].source);
    auto image = model.images[image_index];

    // a file-backed image carries an authored path; data-URI and buffer-view images are
    // embedded and take a content identity below
    std::string identity;
    const bool has_authored_path = !image.uri.empty() && !image.uri.starts_with("data:");
    if (path_type == PathType::Resource && has_authored_path)
    {
        identity = MakeTextureIdentity(model_dir, image.uri);
    }

    // tinygltf keeps the image entry with no pixels when the external file is missing;
    // inside a stripped package the cooked artifact fully replaces the source, so
    // resolve by identity alone
    if (image.image.empty())
    {
        if (identity.empty())
        {
            Log(Error, "GLTFLoader: texture image has no data: {}", image.uri);
            return nullptr;
        }
        return ResolveMaterialTexture(nullptr, identity, profile);
    }

    const bool is_linear = profile != TextureCompression::Profile::Color;
    auto image2d = CreateImage2D(image, is_linear);

    // a packaged image with pixels but no authored path is embedded in the container; give it
    // a content identity so it cooks like a file-backed texture
    if (!has_authored_path && path_type == PathType::Resource && image2d && image2d->IsValid())
    {
        identity = MakeEmbeddedTextureIdentity(model_dir, image2d->GetContentHash());
    }

    if (identity.empty())
    {
        return image2d;
    }

    if (image2d)
    {
        image2d->SetName(identity);
    }

    return ResolveMaterialTexture(image2d, identity, profile);
}

static std::shared_ptr<Mesh> LoadPrimitive(const tinygltf::Model &model, const tinygltf::Primitive &primitive)
{
    auto loaded_mesh_ptr = std::make_shared<Mesh>();

    Mesh &loaded_mesh = *loaded_mesh_ptr;

    bool converted_to_triangle_list = false;
    std::unique_ptr<IntArrayBase> indices_array_ptr = nullptr;
    if (primitive.indices >= 0)
    {
        const auto &indices_accessor = model.accessors[static_cast<unsigned>(primitive.indices)];
        const auto &buffer_view = model.bufferViews[static_cast<unsigned>(indices_accessor.bufferView)];
        const auto &buffer = model.buffers[static_cast<unsigned>(buffer_view.buffer)];
        const auto *const data_ptr = buffer.data.data() + buffer_view.byteOffset + indices_accessor.byteOffset;
        const auto byte_stride = static_cast<unsigned>(indices_accessor.ByteStride(buffer_view));
        const auto count = indices_accessor.count;

        switch (indices_accessor.componentType)
        {
        case TINYGLTF_COMPONENT_TYPE_BYTE:
            indices_array_ptr = std::make_unique<IntArray<int8_t>>(ArrayAdapter<int8_t>(data_ptr, count, byte_stride));
            break;

        case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE:
            indices_array_ptr =
                std::make_unique<IntArray<uint8_t>>(ArrayAdapter<uint8_t>(data_ptr, count, byte_stride));
            break;

        case TINYGLTF_COMPONENT_TYPE_SHORT:
            indices_array_ptr =
                std::make_unique<IntArray<int16_t>>(ArrayAdapter<int16_t>(data_ptr, count, byte_stride));
            break;

        case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT:
            indices_array_ptr =
                std::make_unique<IntArray<uint16_t>>(ArrayAdapter<uint16_t>(data_ptr, count, byte_stride));
            break;

        case TINYGLTF_COMPONENT_TYPE_INT:
            indices_array_ptr =
                std::make_unique<IntArray<int32_t>>(ArrayAdapter<int32_t>(data_ptr, count, byte_stride));
            break;

        case TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT:
            indices_array_ptr =
                std::make_unique<IntArray<uint32_t>>(ArrayAdapter<uint32_t>(data_ptr, count, byte_stride));
            break;
        default:
            break;
        }
    }
    else if (const auto position = primitive.attributes.find("POSITION"); position != primitive.attributes.end())
    {
        // non-indexed geometry takes the vertices in order
        loaded_mesh.indices.resize(model.accessors[static_cast<unsigned>(position->second)].count);
        std::iota(loaded_mesh.indices.begin(), loaded_mesh.indices.end(), 0U);
    }

    if (indices_array_ptr)
    {
        loaded_mesh.indices.resize(indices_array_ptr->Size());
        for (size_t i(0); i < indices_array_ptr->Size(); ++i)
        {
            loaded_mesh.indices[i] = (*indices_array_ptr)[i];
        }
    }

    switch (primitive.mode)
    {
    case TINYGLTF_MODE_TRIANGLE_FAN:
        if (!converted_to_triangle_list)
        {
            converted_to_triangle_list = true;

            auto triangle_fan = std::move(loaded_mesh.indices);
            loaded_mesh.indices.resize((triangle_fan.size() - 2) * 3);

            for (size_t i{0}; i + 2 < triangle_fan.size(); ++i)
            {
                loaded_mesh.indices[i * 3 + 0] = triangle_fan[i + 1];
                loaded_mesh.indices[i * 3 + 1] = triangle_fan[i + 2];
                loaded_mesh.indices[i * 3 + 2] = triangle_fan[0];
            }
        }
        FMT_FALLTHROUGH;
    case TINYGLTF_MODE_TRIANGLE_STRIP:
        if (!converted_to_triangle_list)
        {
            converted_to_triangle_list = true;

            auto triangle_strip = std::move(loaded_mesh.indices);
            loaded_mesh.indices.resize((triangle_strip.size() - 2) * 3);

            // odd triangles swap their last two vertices to keep a consistent winding
            for (size_t i{0}; i + 2 < triangle_strip.size(); ++i)
            {
                loaded_mesh.indices[i * 3 + 0] = triangle_strip[i];
                loaded_mesh.indices[i * 3 + 1] = triangle_strip[i + 1 + i % 2];
                loaded_mesh.indices[i * 3 + 2] = triangle_strip[i + 2 - i % 2];
            }
        }
        FMT_FALLTHROUGH;
    case TINYGLTF_MODE_TRIANGLES: {
        for (const auto &attribute : primitive.attributes)
        {
            const auto attrib_accessor = model.accessors[static_cast<unsigned>(attribute.second)];
            const auto &buffer_view = model.bufferViews[static_cast<unsigned>(attrib_accessor.bufferView)];
            const auto &buffer = model.buffers[static_cast<unsigned>(buffer_view.buffer)];
            const auto *const data_ptr = buffer.data.data() + buffer_view.byteOffset + attrib_accessor.byteOffset;
            const auto byte_stride = static_cast<unsigned>(attrib_accessor.ByteStride(buffer_view));
            const auto count = attrib_accessor.count;

            if (attribute.first == "POSITION")
            {
                LoadPositionArray(loaded_mesh, attrib_accessor, data_ptr, count, byte_stride);
            }
            else if (attribute.first == "NORMAL")
            {
                ASSERT_EQUAL(attrib_accessor.type, TINYGLTF_TYPE_VEC3);
                LoadVaryingBufferToArray(attrib_accessor.type, attrib_accessor.componentType, loaded_mesh.normals,
                                         data_ptr, count, byte_stride);
            }
            else if (attribute.first == "TANGENT")
            {
                ASSERT_EQUAL(attrib_accessor.type, TINYGLTF_TYPE_VEC4);
                LoadVaryingBufferToArray(attrib_accessor.type, attrib_accessor.componentType, loaded_mesh.tangents,
                                         data_ptr, count, byte_stride);
            }
            else if (attribute.first == "TEXCOORD_0")
            {
                ASSERT_EQUAL(attrib_accessor.type, TINYGLTF_TYPE_VEC2);
                LoadVaryingBufferToArray(attrib_accessor.type, attrib_accessor.componentType, loaded_mesh.uvs, data_ptr,
                                         count, byte_stride);
            }
        }

        break;
    }

    case TINYGLTF_MODE_POINTS:
    case TINYGLTF_MODE_LINE:
    case TINYGLTF_MODE_LINE_LOOP:
        Log(Error, "primitive is not triangle based, ignoring");
        break;
    default:
        UnImplemented(primitive.mode);
        break;
    }

    return loaded_mesh_ptr;
}

static std::vector<std::shared_ptr<Material>> LoadMaterials(const tinygltf::Model &model, const std::string &model_dir,
                                                            PathType path_type)
{
    auto &material_manager = MaterialManager::Instance();

    std::vector<std::shared_ptr<Material>> material_resources;
    for (const auto &material : model.materials)
    {
        MaterialResource raw_material;

        // factors always apply, and a texture multiplies its factor
        raw_material.base_color = utilities::Vector2Vec3(material.pbrMetallicRoughness.baseColorFactor);
        raw_material.metallic = static_cast<float>(material.pbrMetallicRoughness.metallicFactor);
        raw_material.roughness = static_cast<float>(material.pbrMetallicRoughness.roughnessFactor);
        raw_material.emissive_color = utilities::Vector2Vec3(material.emissiveFactor);

        if (material.pbrMetallicRoughness.baseColorTexture.index >= 0)
        {
            auto base_color_texture =
                CreateTexture(model, static_cast<unsigned>(material.pbrMetallicRoughness.baseColorTexture.index),
                              TextureCompression::Profile::Color, model_dir, path_type);
            raw_material.base_color_texture = base_color_texture;
        }

        if (material.normalTexture.index >= 0)
        {
            auto normal_map = CreateTexture(model, static_cast<unsigned>(material.normalTexture.index),
                                            TextureCompression::Profile::Normal, model_dir, path_type);
            raw_material.normal_texture = normal_map;
        }

        if (material.pbrMetallicRoughness.metallicRoughnessTexture.index >= 0)
        {
            auto metallic_roughness_texture = CreateTexture(
                model, static_cast<unsigned>(material.pbrMetallicRoughness.metallicRoughnessTexture.index),
                TextureCompression::Profile::Data, model_dir, path_type);
            raw_material.metallic_roughness_texture = metallic_roughness_texture;
        }

        if (material.emissiveTexture.index >= 0)
        {
            auto emissive_texture = CreateTexture(model, static_cast<unsigned>(material.emissiveTexture.index),
                                                  TextureCompression::Profile::Color, model_dir, path_type);
            raw_material.emissive_texture = emissive_texture;
        }

        raw_material.name = material.name;

        auto material_resource = material_manager.CreateMaterial<PbrMaterial>(raw_material);
        material_resources.emplace_back(material_resource);
    }

    return material_resources;
}

// the node's authored local transform, rotated by axis_conversion in its parent's space
static void SetLocalTransform(SceneNode &scene_node, const tinygltf::Node &node, const Rotation &axis_conversion)
{
    if (node.matrix.size() == 16)
    {
        // glTF matrices are column-major
        Mat4x4 matrix;
        for (int i = 0; i < 16; i++)
        {
            matrix(i % 4, i / 4) = static_cast<Scalar>(node.matrix[static_cast<size_t>(i)]);
        }

        Mat4x4 conversion = Mat4x4::Identity();
        conversion.topLeftCorner<3, 3>() = axis_conversion.toRotationMatrix();
        const Mat4x4 local_matrix = conversion * matrix;
        scene_node.SetTransform(local_matrix);
        return;
    }

    const Rotation rotation = node.rotation.empty()
                                  ? Rotation::Identity()
                                  : utilities::Vector4AsQuaternion(utilities::Vector2Vec4(node.rotation));
    const Vector3 translation = node.translation.empty() ? Zeros : utilities::Vector2Vec3(node.translation);
    const Vector3 scale = node.scale.empty() ? Ones : utilities::Vector2Vec3(node.scale);

    scene_node.SetTransform(axis_conversion * translation, (axis_conversion * rotation).normalized(), scale);
}

struct GLTFLoaderContext
{
    const tinygltf::Model &model;
    const std::vector<std::shared_ptr<Material>> &materials;
    Scene *scene;
    // the loaded primitives of each glTF mesh, filled when a node first uses the mesh
    std::vector<std::vector<std::shared_ptr<Mesh>>> meshes;
};

// nodes that use the same glTF mesh share its loaded primitives
static const std::vector<std::shared_ptr<Mesh>> &GetMeshResources(GLTFLoaderContext &ctx, size_t mesh_id)
{
    auto &mesh_resources = ctx.meshes[mesh_id];
    if (!mesh_resources.empty())
    {
        return mesh_resources;
    }

    const auto &mesh = ctx.model.meshes[mesh_id];
    for (auto primitive_id = 0u; primitive_id < mesh.primitives.size(); ++primitive_id)
    {
        auto mesh_resource = LoadPrimitive(ctx.model, mesh.primitives[primitive_id]);
        mesh_resource->name = std::format("{}_{}", mesh.name, primitive_id);
        mesh_resources.emplace_back(mesh_resource);
    }

    return mesh_resources;
}

static std::shared_ptr<SceneNode> ProcessNode(GLTFLoaderContext &ctx, unsigned node_id, const Rotation &axis_conversion)
{
    const auto &node = ctx.model.nodes[node_id];

    std::shared_ptr<SceneNode> scene_node = std::make_shared<SceneNode>(ctx.scene, node.name);
    SetLocalTransform(*scene_node, node, axis_conversion);

    if (node.mesh > -1)
    {
        const auto mesh_id = static_cast<size_t>(node.mesh);
        const auto &primitives = ctx.model.meshes[mesh_id].primitives;
        const auto &mesh_resources = GetMeshResources(ctx, mesh_id);

        // every primitive corresponds to a mesh component
        for (size_t primitive_id = 0; primitive_id < primitives.size(); ++primitive_id)
        {
            const auto material_id = primitives[primitive_id].material;

            auto mesh_component = std::make_shared<MeshPrimitive>(mesh_resources[primitive_id]);
            mesh_component->SetMaterial(material_id >= 0 ? ctx.materials[static_cast<size_t>(material_id)]
                                                         : MaterialManager::Instance().GetDefaultMaterial());

            scene_node->AddComponent(mesh_component);
        }
    }

    if (!node.children.empty())
    {
        // has children, keep traversing
        for (auto i : node.children)
        {
            scene_node->AddChild(ProcessNode(ctx, static_cast<unsigned>(i), Rotation::Identity()));
        }
    }

    return scene_node;
}

std::shared_ptr<SceneNode> GLTFLoader::Load(Scene *scene)
{
    auto path_string = asset_root_.path.string();

    Log(Debug, "GLTFLoader: begin loading model {} in thread {}", path_string,
        Enum2Str(ThreadManager::CurrentThread()));

    tinygltf::Model model;
    std::string err;
    std::string warn;

    auto *file_manager = FileManager::GetNativeFileManager();

    const auto &data = file_manager->Read(asset_root_);
    if (data.empty())
    {
        Log(Error, "failed to find model {}", path_string);
        return nullptr;
    }

    auto parent_path = asset_root_.path.parent_path().string();

    ASSERT(data.size() < std::numeric_limits<int>::max());
    const auto size = static_cast<unsigned int>(data.size());

    // a binary glTF (.glb) starts with the magic "glTF"
    const bool is_binary = std::string_view(data.data(), data.size()).starts_with("glTF");
    const bool ret = is_binary ? loader_->LoadBinaryFromMemory(&model, &err, &warn,
                                                               reinterpret_cast<const unsigned char *>(data.data()),
                                                               size, parent_path)
                               : loader_->LoadASCIIFromString(&model, &err, &warn, data.data(), size, parent_path);

    if (!ret)
    {
        Log(Error, "failed to load model from {}. parent path {}", path_string, parent_path);
        Log(Error, "{}", err);
        return nullptr;
    }

    if (!warn.empty())
    {
        Log(Warn, "loading model with warning: {}", path_string);
        Log(Warn, "{}", warn);
    }

    auto loaded_root = std::make_shared<SceneNode>(scene, asset_root_.path.string());

    std::vector<int> *nodes_to_traverse_ref;
    std::vector<int> nodes_to_traverse;

    if (model.scenes.empty())
    {
        // this is unusual, try to parse every node that is no other node's child as a root
        std::vector<bool> is_child(model.nodes.size(), false);
        for (const auto &node : model.nodes)
        {
            for (auto child : node.children)
            {
                is_child[static_cast<size_t>(child)] = true;
            }
        }
        for (unsigned i = 0; i < model.nodes.size(); i++)
        {
            if (!is_child[i])
            {
                nodes_to_traverse.push_back(static_cast<int>(i));
            }
        }
        nodes_to_traverse_ref = &nodes_to_traverse;
    }
    else
    {
        auto scene_to_display = model.defaultScene > -1 ? static_cast<unsigned>(model.defaultScene) : 0;
        nodes_to_traverse_ref = &model.scenes[scene_to_display].nodes;
    }

    auto materials = LoadMaterials(model, asset_root_.path.parent_path().generic_string(), asset_root_.type);

    GLTFLoaderContext ctx{
        .model = model,
        .materials = materials,
        .scene = scene,
        .meshes = std::vector<std::vector<std::shared_ptr<Mesh>>>(model.meshes.size()),
    };

    // glTF is y-up and the engine is z-up. callers place the loaded root, so its children convert.
    const Rotation y_up_to_z_up(Eigen::AngleAxis<Scalar>(utilities::ToRadian(90.0f), Right));
    for (auto i : *nodes_to_traverse_ref)
    {
        loaded_root->AddChild(ProcessNode(ctx, static_cast<unsigned>(i), y_up_to_z_up));
    }

    return loaded_root;
}

GLTFLoader::GLTFLoader(Path asset_root) : SceneLoader(std::move(asset_root))
{
    auto *file_manager = FileManager::GetNativeFileManager();

    tinygltf::FsCallbacks file_callback;
    file_callback.user_data = &asset_root_;

    file_callback.ExpandFilePath = [](const std::string &filepath, void *) { return filepath; };

    file_callback.ReadWholeFile = [file_manager](std::vector<unsigned char> *out, std::string *,
                                                 const std::string &filepath, void *user_data) {
        const auto &root_path = *reinterpret_cast<const Path *>(user_data);
        const auto &path_object = Path(filepath, root_path.type);

        auto data = file_manager->Read(path_object);
        if (data.empty())
        {
            return false;
        }
        out->resize(data.size());
        std::ranges::copy(data, out->begin());
        return true;
    };

    file_callback.WriteWholeFile = [file_manager](std::string *, const std::string &filepath,
                                                  const std::vector<unsigned char> &contents, void *) {
        auto write_out_path = file_manager->Write(Path::Internal(filepath),
                                                  reinterpret_cast<const char *>(contents.data()), contents.size());
        return !write_out_path.empty();
    };

    file_callback.FileExists = [file_manager](const std::string &filepath, void *user_data) {
        const auto &root_path = *reinterpret_cast<const Path *>(user_data);
        const auto &path_object = Path(filepath, root_path.type);

        return file_manager->Exists(path_object);
    };

    file_callback.GetFileSizeInBytes = [file_manager](size_t *filesize_out, std::string *err,
                                                      const std::string &filepath, void *user_data) {
        const auto &root_path = *reinterpret_cast<const Path *>(user_data);
        const auto &path_object = Path(filepath, root_path.type);

        size_t size = file_manager->GetSize(path_object);
        if (size == std::numeric_limits<size_t>::max())
        {
            *err = std::format("file not exists! {}", filepath);
            return false;
        }

        *filesize_out = size;
        return true;
    };

    loader_ = std::make_shared<tinygltf::TinyGLTF>();
    loader_->SetFsCallbacks(file_callback);
}

GLTFLoader::~GLTFLoader() = default;

} // namespace sparkle
