#pragma once

#include "core/math/Types.h"

#include <vector>

namespace sparkle
{
class Image2DCube;

// the environment the IBL environment cooks integrate: the sky with every texel clamped to
// IblSettings::MaxEnvironmentBrightness, box-filtered into a full mip chain of RGBAFloat16 cubes. each sample reads
// the level whose texels span the solid angle the sample stands for (filtered importance sampling), so a sample
// sequence shared by every output texel does not alias on small bright features. the CPU jobs sample it directly and
// the GPU passes upload it (IBLPass::CreateCookSource), so both read the same texels.
class IblCookSource
{
public:
    explicit IblCookSource(const Image2DCube &environment);

    // face size of level 0
    [[nodiscard]] unsigned GetSize() const
    {
        return size_;
    }

    [[nodiscard]] unsigned GetLevelCount() const
    {
        return static_cast<unsigned>(level_offsets_.size());
    }

    // trilinear lookup, as SampleLevel through IBLPass::CookSourceSampler
    [[nodiscard]] Vector3 Sample(const Vector3 &direction, float lod) const;

    // every level in order, the six faces inside each: the layout RHIImage::Upload takes
    [[nodiscard]] const std::vector<Vector4h> &GetPayload() const
    {
        return texels_;
    }

private:
    class Level
    {
    public:
        Level(const Vector4h *texels, unsigned size) : texels_(texels), size_(size)
        {
        }

        [[nodiscard]] unsigned GetSize() const
        {
            return size_;
        }

        [[nodiscard]] Vector4 GetTexel(uint32_t face_id, unsigned x, unsigned y) const
        {
            return texels_[(static_cast<size_t>(face_id) * size_ + y) * size_ + x].cast<float>();
        }

    private:
        const Vector4h *texels_;
        unsigned size_;
    };

    [[nodiscard]] Level GetLevel(unsigned level) const;

    unsigned size_;
    std::vector<size_t> level_offsets_;
    std::vector<Vector4h> texels_;
};
} // namespace sparkle
