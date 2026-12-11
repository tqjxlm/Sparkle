#include "renderer/resource/IblCookSource.h"

#include "core/task/TaskManager.h"
#include "io/Image.h"
#include "io/TextureCompression.h"
#include "renderer/resource/IblCookMath.h"
#include "renderer/resource/IblSettings.h"

#include <algorithm>

namespace sparkle
{
namespace
{
unsigned LevelSize(unsigned size, unsigned level)
{
    return std::max(size >> level, 1u);
}

size_t LevelTexelCount(unsigned size, unsigned level)
{
    const auto level_size = static_cast<size_t>(LevelSize(size, level));
    return Image2DCube::FaceId::Count * level_size * level_size;
}
} // namespace

IblCookSource::IblCookSource(const Image2DCube &environment) : size_(environment.GetWidth())
{
    size_t texel_count = 0;
    for (unsigned level = 0; level == 0 || LevelSize(size_, level - 1) > 1; level++)
    {
        level_offsets_.push_back(texel_count);
        texel_count += LevelTexelCount(size_, level);
    }
    texels_.resize(texel_count);

    // a block-compressed face decodes into a temporary, so the sky keeps no decoded copy
    TaskManager::ParallelFor(
        0u, static_cast<unsigned>(Image2DCube::FaceId::Count),
        [this, &environment](unsigned face_id) {
            const Image2D &face = environment.GetFace(static_cast<Image2DCube::FaceId>(face_id));
            const Image2D decoded = IsCompressedFormat(face.GetFormat()) ? TextureCompression::Decode(face) : Image2D();
            const Image2D &texels = IsCompressedFormat(face.GetFormat()) ? decoded : face;
            Vector4h *out = texels_.data() + static_cast<size_t>(face_id) * size_ * size_;
            for (unsigned y = 0; y < size_; y++)
            {
                for (unsigned x = 0; x < size_; x++)
                {
                    const Vector3 clamped = ibl_cook::ClampToLength(texels.AccessPixel(x, y).head<3>(),
                                                                    IblSettings::MaxEnvironmentBrightness);
                    out[static_cast<size_t>(y) * size_ + x] =
                        Vector4(clamped.x(), clamped.y(), clamped.z(), 1.f).cast<Half>();
                }
            }
        })
        .wait();

    for (unsigned level = 1; level < GetLevelCount(); level++)
    {
        const unsigned source_size = LevelSize(size_, level - 1);
        const unsigned level_size = LevelSize(size_, level);
        const Vector4h *source = texels_.data() + level_offsets_[level - 1];
        Vector4h *out = texels_.data() + level_offsets_[level];
        TaskManager::ParallelFor(0u, Image2DCube::FaceId::Count * level_size, [=](unsigned row) {
            const unsigned face_id = row / level_size;
            const unsigned y = row % level_size;
            const Vector4h *source_face = source + static_cast<size_t>(face_id) * source_size * source_size;
            const auto source_texel = [=](unsigned source_x, unsigned source_y) {
                return source_face[static_cast<size_t>(source_y) * source_size + source_x].cast<float>();
            };
            const unsigned y0 = 2 * y;
            const unsigned y1 = std::min(y0 + 1, source_size - 1);
            for (unsigned x = 0; x < level_size; x++)
            {
                const unsigned x0 = 2 * x;
                const unsigned x1 = std::min(x0 + 1, source_size - 1);
                const Vector4 sum =
                    source_texel(x0, y0) + source_texel(x1, y0) + source_texel(x0, y1) + source_texel(x1, y1);
                out[(static_cast<size_t>(face_id) * level_size + y) * level_size + x] = (sum * 0.25f).cast<Half>();
            }
        }).wait();
    }
}

IblCookSource::Level IblCookSource::GetLevel(unsigned level) const
{
    return {texels_.data() + level_offsets_[level], LevelSize(size_, level)};
}

Vector3 IblCookSource::Sample(const Vector3 &direction, float lod) const
{
    const float clamped_lod = std::clamp(lod, 0.f, static_cast<float>(GetLevelCount() - 1));
    const auto lower = static_cast<unsigned>(clamped_lod);
    const float weight = clamped_lod - static_cast<float>(lower);

    Vector3 lower_sample = ibl_cook::SampleCubeHardware(GetLevel(lower), direction);
    if (weight == 0.f)
    {
        return lower_sample;
    }
    const Vector3 upper_sample = ibl_cook::SampleCubeHardware(GetLevel(lower + 1), direction);
    return lower_sample * (1.f - weight) + upper_sample * weight;
}
} // namespace sparkle
