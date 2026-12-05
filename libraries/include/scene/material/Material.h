#pragma once

#include "io/Material.h"

#include <utility>

namespace sparkle
{
class MaterialRenderProxy;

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

    // main thread. gives up the render proxy, which the caller removes on the render thread
    [[nodiscard]] MaterialRenderProxy *ReleaseRenderProxy()
    {
        return std::exchange(render_proxy_, nullptr);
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

    // the render proxy the render thread holds, or will once the render commands queued so far ran. the main thread
    // passes it to render commands and never dereferences it
    [[nodiscard]] MaterialRenderProxy *GetRenderProxy()
    {
        return render_proxy_;
    }

protected:
    virtual std::unique_ptr<MaterialRenderProxy> CreateRenderProxyInternal() = 0;

    explicit Material(MaterialResource raw_material);

    MaterialResource raw_material_;

    Type type_ = Num;

private:
    MaterialRenderProxy *render_proxy_ = nullptr;
};
} // namespace sparkle
