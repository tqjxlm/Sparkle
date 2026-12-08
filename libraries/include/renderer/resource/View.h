#pragma once

#include "core/math/Types.h"

namespace sparkle
{
// the raster view of a frame. view_projection_matrix and projection_matrix carry the frame's jitter, the inverse
// matrices invert them; motion vectors come from the unjittered view-projections
struct ViewUBO
{
#if PLATFORM_WINDOWS
// minwindef.h defines these names...
#undef near
#undef far
#endif
    Mat4 view_projection_matrix;
    Mat4 view_matrix;
    Mat4 projection_matrix;
    Mat4 inv_view_matrix;
    Mat4 inv_projection_matrix;
    Mat4 unjittered_view_projection_matrix;
    Mat4 prev_view_projection_matrix;
    float near;
    float far;
};
} // namespace sparkle
