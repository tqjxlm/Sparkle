#include "application/TestCase.h"

#include "application/AppFramework.h"
#include "core/FileManager.h"
#include "core/task/TaskManager.h"
#include "io/Material.h"
#include "io/Mesh.h"
#include "scene/Scene.h"
#include "scene/SceneManager.h"
#include "scene/component/primitive/MeshPrimitive.h"
#include "scene/material/Material.h"

#include <array>
#include <cstring>
#include <format>
#include <string>
#include <string_view>

namespace sparkle
{
// loads one scene from a .gltf with an embedded buffer and from a .glb, and checks the glTF semantics of both
class GltfSemanticsTest : public TestCase
{
public:
    Result OnTick(AppFramework &app) override
    {
        auto *scene = app.GetScene();

        switch (stage_)
        {
        case Stage::InsertRenderBarrier:
            render_barrier_ = TaskManager::RunInRenderThread([] {});
            stage_ = Stage::WaitForRenderBarrier;
            return Result::Pending;

        case Stage::WaitForRenderBarrier:
            if (!render_barrier_->IsReady())
            {
                return Result::Pending;
            }
            if (!WriteFixtures())
            {
                CleanupFixtures();
                return Result::Fail;
            }
            load_task_ = SceneManager::LoadScene(scene, TextScenePath, false, false);
            stage_ = Stage::WaitForTextScene;
            return Result::Pending;

        case Stage::WaitForTextScene:
            if (!load_task_->IsReady() || scene->HasPendingAsyncTasks())
            {
                return Result::Pending;
            }
            Expect(load_task_->Get(), "loaded the .gltf scene");
            VerifyScene(scene, ".gltf");
            load_task_ = SceneManager::LoadScene(scene, BinaryScenePath, false, false);
            stage_ = Stage::WaitForBinaryScene;
            return Result::Pending;

        case Stage::WaitForBinaryScene:
            if (!load_task_->IsReady() || scene->HasPendingAsyncTasks())
            {
                return Result::Pending;
            }
            CleanupFixtures();
            Expect(load_task_->Get(), "loaded the .glb scene");
            VerifyScene(scene, ".glb");
            return HasFailed() ? Result::Fail : Result::Pass;

        default:
            return Result::Fail;
        }
    }

private:
    enum class Stage : uint8_t
    {
        InsertRenderBarrier,
        WaitForRenderBarrier,
        WaitForTextScene,
        WaitForBinaryScene,
    };

    // one triangle in the z = 0 plane: v0 (0,0) v1 (1,0) v2 (0,1)
    static constexpr std::array<float, 9> Positions = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    static constexpr std::array<float, 9> Normals = {0, 0, 1, 0, 0, 1, 0, 0, 1};
    static constexpr std::array<float, 12> Tangents = {1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1};

    static constexpr size_t BufferSize = sizeof(Positions) + sizeof(Normals) + sizeof(Tangents);
    static_assert(BufferSize == 120, "byte offsets in SceneJson and EmbeddedBuffer follow this layout");

    // Positions, Normals and Tangents as little-endian bytes in base64
    static constexpr std::string_view EmbeddedBuffer =
        R"({"uri": "data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AACAPwAAAAAAAAAAAACAPwAAgD8AAAAAAAAAAAAAgD8AAIA/AAAAAAAAAAAAAIA/", "byteLength": 120})";
    static constexpr std::string_view BinaryChunkBuffer = R"({"byteLength": 120})";

    // Parent translates by (1, 2, 3), rotates 90 degrees around y and scales by 2. Child, 1 along x in Parent,
    // and MatrixNode, translated by (0, 0, 5) and scaled by 3 in a matrix, share one mesh. BUFFER stands for the
    // buffer entry.
    static constexpr std::string_view SceneJson = R"GLTF({
    "asset": {"version": "2.0"},
    "scene": 0,
    "scenes": [{"nodes": [0, 2]}],
    "nodes": [
        {"name": "Parent", "translation": [1, 2, 3], "rotation": [0, 0.70710678, 0, 0.70710678], "scale": [2, 2, 2], "children": [1]},
        {"name": "Child", "translation": [1, 0, 0], "mesh": 0},
        {"name": "MatrixNode", "matrix": [3, 0, 0, 0, 0, 3, 0, 0, 0, 0, 3, 0, 0, 0, 5, 1], "mesh": 0}
    ],
    "meshes": [
        {"name": "Triangle", "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TANGENT": 2}, "mode": 4, "material": 0}]}
    ],
    "materials": [
        {"name": "FactorOnly", "pbrMetallicRoughness": {"baseColorFactor": [0.25, 0.5, 0.75, 1], "metallicFactor": 0.25, "roughnessFactor": 0.75}, "emissiveFactor": [1, 0.5, 0.25]}
    ],
    "buffers": [BUFFER],
    "bufferViews": [
        {"buffer": 0, "byteOffset": 0, "byteLength": 36},
        {"buffer": 0, "byteOffset": 36, "byteLength": 36},
        {"buffer": 0, "byteOffset": 72, "byteLength": 48}
    ],
    "accessors": [
        {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
        {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC3"},
        {"bufferView": 2, "componentType": 5126, "count": 3, "type": "VEC4"}
    ]
})GLTF";

    static constexpr std::string_view BufferPlaceholder = "BUFFER";

    // glb chunk types, "JSON" and "BIN\0" read as little-endian integers
    static constexpr uint32_t JsonChunkType = 0x4E4F534A;
    static constexpr uint32_t BinaryChunkType = 0x004E4942;

    static std::string MakeSceneJson(std::string_view buffer)
    {
        std::string json(SceneJson);
        json.replace(json.find(BufferPlaceholder), BufferPlaceholder.size(), buffer);
        return json;
    }

    template <typename T, size_t N> static void Append(std::vector<char> &bytes, const std::array<T, N> &values)
    {
        const auto *begin = reinterpret_cast<const char *>(values.data());
        bytes.insert(bytes.end(), begin, begin + sizeof(values));
    }

    // glb fields are little-endian, like every host the engine runs on
    static void AppendUint32(std::vector<char> &bytes, uint32_t value)
    {
        std::array<char, sizeof(value)> encoded{};
        std::memcpy(encoded.data(), &value, sizeof(value));
        bytes.insert(bytes.end(), encoded.begin(), encoded.end());
    }

    // a 12-byte header, then a JSON chunk padded with spaces and a binary chunk, each behind its length and type
    static std::vector<char> MakeGlb()
    {
        std::string json = MakeSceneJson(BinaryChunkBuffer);
        json.resize((json.size() + 3) / 4 * 4, ' ');

        std::vector<char> buffer;
        buffer.reserve(BufferSize);
        Append(buffer, Positions);
        Append(buffer, Normals);
        Append(buffer, Tangents);

        std::vector<char> glb = {'g', 'l', 'T', 'F'};
        AppendUint32(glb, 2);
        AppendUint32(glb, static_cast<uint32_t>(12 + 8 + json.size() + 8 + buffer.size()));
        AppendUint32(glb, static_cast<uint32_t>(json.size()));
        AppendUint32(glb, JsonChunkType);
        glb.insert(glb.end(), json.begin(), json.end());
        AppendUint32(glb, static_cast<uint32_t>(buffer.size()));
        AppendUint32(glb, BinaryChunkType);
        glb.insert(glb.end(), buffer.begin(), buffer.end());
        return glb;
    }

    static bool WriteFixtures()
    {
        CleanupFixtures();

        const std::string json = MakeSceneJson(EmbeddedBuffer);

        auto *file_manager = FileManager::GetNativeFileManager();
        bool success = !file_manager->Write(TextScenePath, json.data(), json.size()).empty();
        success &= !file_manager->Write(BinaryScenePath, MakeGlb()).empty();
        return success;
    }

    static void CleanupFixtures()
    {
        auto *file_manager = FileManager::GetNativeFileManager();
        for (const auto &path : {TextScenePath, BinaryScenePath})
        {
            if (file_manager->Exists(path))
            {
                file_manager->Remove(path);
            }
        }
    }

    // the mesh primitive on the node with this name, or null
    static MeshPrimitive *FindNodePrimitive(Scene *scene, std::string_view node_name)
    {
        MeshPrimitive *result = nullptr;
        scene->GetRootNode()->Traverse([node_name, &result](SceneNode *node) {
            if (node->GetName() != node_name)
            {
                return;
            }
            for (const auto &component : node->GetComponents())
            {
                if (auto *primitive = dynamic_cast<MeshPrimitive *>(component.get()))
                {
                    result = primitive;
                }
            }
        });
        return result;
    }

    // the factors of FactorOnly in SceneJson
    static bool KeepsFactors(const MaterialResource &material)
    {
        return material.base_color.isApprox(Vector3(0.25f, 0.5f, 0.75f)) &&
               utilities::NearlyEqual(material.metallic, 0.25f) && utilities::NearlyEqual(material.roughness, 0.75f) &&
               material.emissive_color.isApprox(Vector3(1.f, 0.5f, 0.25f)) && !material.base_color_texture &&
               !material.metallic_roughness_texture && !material.emissive_texture;
    }

    void ExpectWorldVertices(const MeshPrimitive &primitive, const std::array<Vector3, 3> &expected,
                             const std::string &what)
    {
        const auto &transform = primitive.GetTransform();
        const auto &vertices = primitive.GetMeshResource()->vertices;
        bool matches = vertices.size() == expected.size();
        for (size_t i = 0; matches && i < expected.size(); i++)
        {
            matches = transform.TransformPoint(vertices[i]).isApprox(expected[i], 1e-4f);
        }
        Expect(matches, what);
    }

    // glTF is y-up, so every expected position is rotated by +90 degrees around x: (x, y, z) -> (x, -z, y)
    void VerifyScene(Scene *scene, std::string_view format)
    {
        const auto *child = FindNodePrimitive(scene, "Child");
        const auto *matrix_node = FindNodePrimitive(scene, "MatrixNode");
        Expect(child != nullptr && matrix_node != nullptr, std::format("{}: both nodes carry the mesh", format));
        if (!child || !matrix_node)
        {
            return;
        }

        Expect(child->GetMeshResource() == matrix_node->GetMeshResource(),
               std::format("{}: nodes that use one mesh share it", format));

        const auto *material = child->GetMaterial();
        Expect(material != nullptr && KeepsFactors(material->GetRawMaterial()),
               std::format("{}: a material without textures keeps its factors", format));

        ExpectWorldVertices(*child, {Vector3(1.f, -1.f, 2.f), Vector3(1.f, 1.f, 2.f), Vector3(1.f, -1.f, 4.f)},
                            std::format("{}: a child inherits its parent's translation, rotation and scale", format));
        ExpectWorldVertices(*matrix_node, {Vector3(0.f, -5.f, 0.f), Vector3(3.f, -5.f, 0.f), Vector3(0.f, -5.f, 3.f)},
                            std::format("{}: a node matrix places its mesh", format));

        const auto bounds = child->GetWorldBoundingBox();
        Expect(bounds.Min().isApprox(Vector3(1.f, -1.f, 2.f), 1e-4f) &&
                   bounds.Max().isApprox(Vector3(1.f, 1.f, 4.f), 1e-4f),
               std::format("{}: a child's world bounds follow its world transform", format));
    }

    static inline const Path TextScenePath = Path::Internal("tests/gltf_semantics/scene.gltf");
    static inline const Path BinaryScenePath = Path::Internal("tests/gltf_semantics/scene.glb");

    Stage stage_ = Stage::InsertRenderBarrier;
    std::shared_ptr<TaskFuture<>> render_barrier_;
    std::shared_ptr<TaskFuture<bool>> load_task_;
};

static TestCaseRegistrar<GltfSemanticsTest> gltf_semantics_test_registrar("gltf_semantics");
} // namespace sparkle
