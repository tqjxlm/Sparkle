#pragma once

#include "io/Material.h"

#include <vector>

namespace sparkle
{
class MaterialRenderProxy;
class Scene;

class Material
{
public:
    enum Type : uint8_t
    {
        PBR,
        Dieletric,
        Num,
    };

    virtual ~Material();

    // main thread. a render proxy from a copy of the material, which the caller hands to the render thread
    [[nodiscard]] std::unique_ptr<MaterialRenderProxy> CreateRenderProxy();

    // main thread. each scene that uses the material holds a render proxy of its own and gets the parameter changes
    void AddScene(Scene *scene);

    void RemoveScene(Scene *scene);

    [[nodiscard]] bool IsInAnyScene() const
    {
        return !scenes_.empty();
    }

    [[nodiscard]] Type GetType() const
    {
        ASSERT(type_ != Type::Num);
        return type_;
    }

    [[nodiscard]] const MaterialResource &GetRawMaterial() const
    {
        return raw_material_;
    }

#pragma region Parameters

    // main thread. a parameter change reaches the render proxies with the next batch of render updates of the scenes
    // that use the material. textures and the type never change

    void SetBaseColor(const Vector3 &base_color);

    void SetEmissiveColor(const Vector3 &emissive_color);

    void SetMetallic(float metallic);

    void SetRoughness(float roughness);

    void SetEta(float eta);

#pragma endregion

protected:
    virtual std::unique_ptr<MaterialRenderProxy> CreateRenderProxyInternal() = 0;

    explicit Material(MaterialResource raw_material);

    MaterialResource raw_material_;

    Type type_ = Num;

private:
    void MarkParametersDirty();

    std::vector<Scene *> scenes_;
};
} // namespace sparkle
