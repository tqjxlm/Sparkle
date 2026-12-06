#pragma once

#include "core/RenderProxy.h"

#include <unordered_set>
#include <vector>

namespace sparkle
{
class CameraRenderProxy;
class PrimitiveRenderProxy;
class MaterialRenderProxy;
class Scene;
class TLAS;
class Ray;
class Intersection;
class SkyRenderProxy;
class DirectionalLightRenderProxy;
class BindlessManager;
struct MaterialResource;

class SceneRenderProxy : public RenderProxy
{
public:
    enum class PrimitiveChangeType : uint8_t
    {
        New,
        Remove,
        Move,
        Update,
    };

    struct PrimitiveChange
    {
        PrimitiveChangeType type;
        PrimitiveRenderProxy *primitive;
        uint32_t from_id = std::numeric_limits<uint32_t>::max();
        uint32_t to_id = std::numeric_limits<uint32_t>::max();
    };

    SceneRenderProxy();

    ~SceneRenderProxy() override;

#pragma region SceneComponents

    [[nodiscard]] auto *GetPrimitive(uint32_t id) const
    {
        return id < primitives_.size() ? primitives_[id] : nullptr;
    }

    [[nodiscard]] const auto &GetPrimitives() const
    {
        return primitives_;
    }

    // the primitive changes of this frame in the order they happened, valid until EndUpdate. an index names a slot as
    // it was at the time of its change: a later change of the frame may move or remove the primitive again, so a
    // consumer replays the list in order or reads the primitive's current index. a removed primitive stays alive until
    // EndUpdate with UINT_MAX as its index, and one added and removed in the same frame has no render resources.
    [[nodiscard]] const auto &GetPrimitiveChangeList() const
    {
        return primitive_changes_;
    }

    [[nodiscard]] const auto &GetMaterialProxies() const
    {
        return materials_;
    }

    [[nodiscard]] const auto &GetNewMaterialProxiesThisFrame() const
    {
        return new_materials_;
    }

    // the materials whose parameters changed this frame, without the new ones, which start from their changed
    // parameters
    [[nodiscard]] const auto &GetUpdatedMaterialProxiesThisFrame() const
    {
        return updated_materials_;
    }

    // whether a material changed its emission this frame
    [[nodiscard]] bool HasEmissionChangedThisFrame() const
    {
        return emission_changed_;
    }

    // whether the active sky light or its parameters changed this frame
    [[nodiscard]] bool HasSkyChangedThisFrame() const
    {
        return sky_changed_;
    }

    RenderProxy *AddRenderProxy(std::unique_ptr<RenderProxy> &&proxy);

    void RemoveRenderProxy(RenderProxy *proxy);

    // removes old_proxy and adds proxy in the camera, sky or directional light role old_proxy had
    RenderProxy *ReplaceRenderProxy(RenderProxy *old_proxy, std::unique_ptr<RenderProxy> &&proxy);

    MaterialRenderProxy *AddMaterial(std::unique_ptr<MaterialRenderProxy> &&material);

    void RemoveMaterial(MaterialRenderProxy *material);

    // the material takes the parameters of material_resource
    void UpdateMaterial(MaterialRenderProxy *material, const MaterialResource &material_resource);

    void SetCamera(CameraRenderProxy *camera);

    [[nodiscard]] CameraRenderProxy *GetCamera() const
    {
        return camera_;
    }

    void SetSkyLight(SkyRenderProxy *sky_proxy)
    {
        if (sky_proxy_ == sky_proxy)
        {
            return;
        }

        sky_proxy_ = sky_proxy;
        sky_changed_ = true;
    }

    [[nodiscard]] SkyRenderProxy *GetSkyLight() const
    {
        return sky_proxy_;
    }

    [[nodiscard]] BindlessManager *GetBindlessManager() const
    {
        return bindless_manager_.get();
    }

    void SetDirectionalLight(DirectionalLightRenderProxy *directional_light)
    {
        directional_light_ = directional_light;
    }

    [[nodiscard]] DirectionalLightRenderProxy *GetDirectionalLight() const
    {
        return directional_light_;
    }

#pragma endregion

#pragma region BVH

    template <bool AnyHit> void Intersect(const Ray &ray, Intersection &intersection) const;

    void UpdateBVH();

#pragma endregion

#pragma region RenderProxy interface

    void Update(RHIContext *rhi, const CameraRenderProxy &camera, const RenderConfig &config) override;

    void InitRenderResources(RHIContext *rhi, const RenderConfig &config) override;

#pragma endregion

    void EndUpdate(RHIContext *rhi);

private:
    void RegisterPrimitive(PrimitiveRenderProxy *primitive);

    void UnregisterPrimitive(PrimitiveRenderProxy *primitive);

    CameraRenderProxy *camera_ = nullptr;
    SkyRenderProxy *sky_proxy_ = nullptr;
    DirectionalLightRenderProxy *directional_light_ = nullptr;

    std::unique_ptr<BindlessManager> bindless_manager_;

    std::vector<std::unique_ptr<RenderProxy>> proxies_;
    std::vector<std::unique_ptr<RenderProxy>> deleted_proxies_;

    std::vector<PrimitiveRenderProxy *> primitives_;
    std::vector<PrimitiveChange> primitive_changes_;

    std::vector<std::unique_ptr<MaterialRenderProxy>> materials_;
    std::unordered_set<MaterialRenderProxy *> new_materials_;
    std::unordered_set<MaterialRenderProxy *> updated_materials_;
    std::vector<std::unique_ptr<MaterialRenderProxy>> deleted_materials_;
    std::unordered_set<uint32_t> free_material_ids_;

    std::unique_ptr<TLAS> tlas_;

    bool need_bvh_ = false;
    bool need_bvh_update_ = true;
    bool emission_changed_ = false;
    bool sky_changed_ = false;
};

extern template void SceneRenderProxy::Intersect<true>(const Ray &ray, Intersection &intersection) const;
extern template void SceneRenderProxy::Intersect<false>(const Ray &ray, Intersection &intersection) const;
} // namespace sparkle
