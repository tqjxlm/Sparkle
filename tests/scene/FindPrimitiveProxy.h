#pragma once

#include "renderer/proxy/PrimitiveRenderProxy.h"
#include "renderer/proxy/SceneRenderProxy.h"

#include <algorithm>
#include <string_view>

namespace sparkle
{
// the render thread's primitive proxy of the node with this name, or null. call on the render thread
inline const PrimitiveRenderProxy *FindPrimitiveProxy(const SceneRenderProxy &scene_proxy, std::string_view name)
{
    const auto &primitives = scene_proxy.GetPrimitives();
    const auto it = std::ranges::find_if(
        primitives, [name](const PrimitiveRenderProxy *primitive) { return primitive->GetName() == name; });
    return it == primitives.end() ? nullptr : *it;
}
} // namespace sparkle
