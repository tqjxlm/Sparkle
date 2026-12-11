#pragma once

#include "core/math/Types.h"
#include "io/Image.h"

#include <algorithm>
#include <cmath>
#include <numbers>

// verbatim ports of shaders/include/{math,random,sampler,cubemap}.h.slang used by the
// IBL cook shaders. the CPU cook jobs must produce the same artifacts as the GPU passes
// (enforced by the ibl_parity test case), so any change on either side must be mirrored
// and the affected artifact versions bumped.
namespace sparkle::ibl_cook
{
constexpr float ShaderPi = std::numbers::pi_v<float>;
constexpr float ShaderEps = 1e-6f;
constexpr float ShaderInvPi = std::numbers::inv_pi_v<float>;
constexpr float ShaderInvSqrt3 = std::numbers::inv_sqrt3_v<float>;

inline float RadicalInverseVdC(uint32_t bits)
{
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return static_cast<float>(bits) * 2.3283064365386963e-10f;
}

inline Eigen::Vector2f Hammersley(uint32_t index, uint32_t total)
{
    return {(static_cast<float>(index) + 0.5f) / static_cast<float>(total), RadicalInverseVdC(index)};
}

inline Eigen::Vector2f UnitDisk(float u1, float u2)
{
    const float theta = u2 * 2.0f * ShaderPi;
    const float r = std::sqrt(u1);
    return {r * std::cos(theta), r * std::sin(theta)};
}

inline float SaturateDot(const Vector3 &a, const Vector3 &b)
{
    return std::clamp(a.dot(b), 0.f, 1.f);
}

inline Vector3 Reflect(const Vector3 &i, const Vector3 &n)
{
    return i - 2.f * i.dot(n) * n;
}

inline Vector3 ClampToLength(const Vector3 &v, float max_length)
{
    const float length_v = v.norm();
    return (length_v > max_length) ? Vector3(v * (max_length / length_v)) : v;
}

inline float GeometrySchlickGGX(float cos_theta, float roughness)
{
    float a = roughness * roughness;
    float a2 = a * a;

    float tan2_v = (1.f - cos_theta * cos_theta) / (cos_theta * cos_theta + ShaderEps);
    return 2.f / (1.f + std::sqrt(1.f + a2 * tan2_v));
}

inline float SmithGGX(float cos_o, float cos_i, float roughness)
{
    float a = roughness * roughness;
    float a2 = a * a;

    float ggx_i = cos_o * std::sqrt((-cos_i * a2 + cos_i) * cos_i + a2 + ShaderEps);
    float ggx_o = cos_i * std::sqrt((-cos_o * a2 + cos_o) * cos_o + a2 + ShaderEps);
    return 2.f * cos_o * cos_i / (ggx_o + ggx_i + ShaderEps);
}

inline float Ndf(float cos_theta, float roughness)
{
    float a = roughness * roughness;
    float a2 = a * a;

    float d = (a2 - 1.f) * cos_theta * cos_theta + 1.f;

    if (a2 < ShaderEps)
    {
        return 1.0f / (ShaderPi * ShaderEps);
    }

    return a2 / (ShaderPi * d * d + ShaderEps);
}

inline float ReflectionPdf(float roughness, const Vector3 &w_o, const Vector3 &w_m)
{
    float o_dot_m = SaturateDot(w_o, w_m);
    float microfacet_pdf =
        GeometrySchlickGGX(w_o.z(), roughness) * Ndf(w_m.z(), roughness) * o_dot_m / (w_o.z() + ShaderEps);
    return microfacet_pdf / (4.f * o_dot_m + ShaderEps);
}

inline float FilteredSampleLod(float pdf, uint32_t sample_count, uint32_t source_size)
{
    float texel_solid_angle =
        4.f * ShaderPi / (6.f * static_cast<float>(source_size) * static_cast<float>(source_size));
    float sample_solid_angle = 1.f / (static_cast<float>(sample_count) * pdf + ShaderEps);
    return std::max(0.5f * std::log2(sample_solid_angle / texel_solid_angle) + 1.f, 0.f);
}

inline Vector3 SampleMicroFacetNormal(float u1, float u2, const Vector3 &w_o, float roughness)
{
    float a = roughness * roughness;

    if (a < ShaderEps)
    {
        return {0.f, 0.f, 1.f};
    }

    Vector3 v = Vector3(w_o.x() * a, w_o.y() * a, w_o.z()).normalized();

    Vector3 t1 = (v.z() < 0.999f) ? Vector3(Vector3(0.f, 0.f, 1.f).cross(v)).normalized() : Vector3(1.f, 0.f, 0.f);
    Vector3 t2 = v.cross(t1);

    float r = std::sqrt(u1);
    float phi = 2.f * ShaderPi * u2;
    float p1 = r * std::cos(phi);
    float p2 = r * std::sin(phi);
    float s = 0.5f * (1.f + v.z());
    p2 = (1.f - s) * std::sqrt(1.f - p1 * p1) + s * p2;

    Vector3 n = p1 * t1 + p2 * t2 + std::sqrt(std::max(0.f, 1.f - p1 * p1 - p2 * p2)) * v;

    return Vector3(a * n.x(), a * n.y(), std::max(0.f, n.z())).normalized();
}

inline Vector3 CosineWeightedHemisphereSample(float u1, float u2)
{
    Eigen::Vector2f unit_disk = UnitDisk(u1, u2);

    float z = std::sqrt(std::max(0.0f, 1.0f - unit_disk.dot(unit_disk)));

    return Vector3(unit_disk.x(), unit_disk.y(), z).normalized();
}

inline Vector3 GetPossibleMajorAxis(const Vector3 &normal)
{
    if (std::abs(normal.x()) < ShaderInvSqrt3)
    {
        return {1.f, 0.f, 0.f};
    }
    if (std::abs(normal.y()) < ShaderInvSqrt3)
    {
        return {0.f, 1.f, 0.f};
    }

    return {0.f, 0.f, 1.f};
}

inline void GetLocalAxisFromNormal(const Vector3 &normal, Vector3 &u, Vector3 &v, Vector3 &w)
{
    const Vector3 major_axis = GetPossibleMajorAxis(normal);

    u = normal.cross(major_axis).normalized();
    v = normal.cross(u);
    w = normal;
}

inline Vector3 TransformBasisToWorld(const Vector3 &dir, const Vector3 &u, const Vector3 &v, const Vector3 &w)
{
    return u * dir.x() + v * dir.y() + w * dir.z();
}

inline Vector3 GetDirectionFromCubeMapUV(float u_norm, float v_norm, uint32_t face_id)
{
    float u = u_norm * 2.f - 1.f;
    float v = v_norm * 2.f - 1.f;

    Vector3 direction;
    switch (face_id)
    {
    case 0:
        direction = {1.f, -v, -u};
        break;
    case 1:
        direction = {-1.f, -v, u};
        break;
    case 2:
        direction = {u, 1.f, v};
        break;
    case 3:
        direction = {u, -1.f, -v};
        break;
    case 4:
        direction = {u, -v, 1.f};
        break;
    case 5:
        direction = {-u, -v, -1.f};
        break;
    default:
        return {0.f, 0.f, 0.f};
    }

    return direction.normalized();
}

// Cube: square faces of GetSize() texels, read through GetTexel(face_id, x, y)
template <class Cube> Vector4 CubeTexelSeamless(const Cube &cube, uint32_t face_id, int x, int y)
{
    const int size = static_cast<int>(cube.GetSize());

    if (x >= 0 && x < size && y >= 0 && y < size)
    {
        return cube.GetTexel(face_id, static_cast<unsigned>(x), static_cast<unsigned>(y));
    }

    // out-of-face tap: resolve it geometrically through the tap's direction, which is what
    // seamless hardware cube filtering effectively does at face edges
    const Vector3 tap_direction =
        GetDirectionFromCubeMapUV((static_cast<float>(x) + 0.5f) / static_cast<float>(size),
                                  (static_cast<float>(y) + 0.5f) / static_cast<float>(size), face_id);

    Vector2 uv;
    Image2DCube::FaceId adjacent_face_id;
    Image2DCube::DirectionToTextureCoordinate(tap_direction, uv, adjacent_face_id);

    const auto adjacent_x =
        std::clamp(static_cast<int>(std::lround(uv.x() * static_cast<float>(size) - 0.5f)), 0, size - 1);
    const auto adjacent_y =
        std::clamp(static_cast<int>(std::lround(uv.y() * static_cast<float>(size) - 0.5f)), 0, size - 1);

    return cube.GetTexel(adjacent_face_id, static_cast<unsigned>(adjacent_x), static_cast<unsigned>(adjacent_y));
}

// hardware texel-center convention (uv * size - 0.5) with seamless edge taps, unlike
// Image2D::Sample's (size - 1) face-local mapping: the specular mirror mip is a direct
// env lookup, so both differences show up at high-contrast and border texels
template <class Cube> Vector3 SampleCubeHardware(const Cube &cube, const Vector3 &direction)
{
    Vector2 uv;
    Image2DCube::FaceId face_id;
    Image2DCube::DirectionToTextureCoordinate(direction, uv, face_id);

    const auto size = static_cast<float>(cube.GetSize());
    const float x = uv.x() * size - 0.5f;
    const float y = uv.y() * size - 0.5f;

    const auto x0 = static_cast<int>(std::floor(x));
    const auto y0 = static_cast<int>(std::floor(y));
    const float fx = x - static_cast<float>(x0);
    const float fy = y - static_cast<float>(y0);

    const Vector4 lerped =
        (CubeTexelSeamless(cube, face_id, x0, y0) * (1.f - fx) + CubeTexelSeamless(cube, face_id, x0 + 1, y0) * fx) *
            (1.f - fy) +
        (CubeTexelSeamless(cube, face_id, x0, y0 + 1) * (1.f - fx) +
         CubeTexelSeamless(cube, face_id, x0 + 1, y0 + 1) * fx) *
            fy;

    return lerped.head<3>();
}
} // namespace sparkle::ibl_cook
