#pragma once

#include "core/Path.h"

namespace sparkle
{
class Scene;

// Exports a scene graph to a USD file that USDLoader can load back.
// See docs/USD.md for the mapping between scene objects and USD prims.
class USDExporter
{
public:
    // Writes the whole scene (nodes, meshes, materials, lights, camera) to output_file.
    // Its extension selects the format: ".usda" (text), ".usdc" (binary) or ".usdz" (a package holding a
    // .usdc layer and its assets). Textures and other binary assets go into the package for ".usdz", and
    // into a "textures" directory next to output_file otherwise.
    // output_file must be writable (PathType::Internal or PathType::External).
    static bool Export(Scene *scene, const Path &output_file);
};
} // namespace sparkle
