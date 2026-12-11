#include "application/TestCase.h"

#include "core/Logger.h"
#include "io/Image.h"
#include "renderer/resource/IblCookMath.h"
#include "renderer/resource/IblCookSource.h"
#include "renderer/resource/IblSettings.h"

namespace sparkle
{
// the mip chain the IBL environment cooks sample: per-texel clamp, box filter, trilinear lookup and upload layout,
// on a small synthetic cube. runs anywhere: no store, no cooker, no RHI
class IblCookSourceTest : public TestCase
{
public:
    Result OnTick(AppFramework & /*app*/) override
    {
        constexpr unsigned Size = 8;
        constexpr unsigned BrightX = 2;
        constexpr unsigned BrightY = 3;
        const Vector3 bright(100.f, 50.f, 20.f);

        Image2DCube environment(Size, Size, PixelFormat::RGBAFloat16, "ibl_cook_source_test");
        for (uint8_t face_id = 0; face_id < Image2DCube::FaceId::Count; face_id++)
        {
            for (unsigned y = 0; y < Size; y++)
            {
                for (unsigned x = 0; x < Size; x++)
                {
                    environment.GetFace(static_cast<Image2DCube::FaceId>(face_id))
                        .SetPixel(x, y,
                                  Vector3(0.1f * static_cast<float>(x), 0.2f * static_cast<float>(y),
                                          0.5f + 0.1f * static_cast<float>(face_id)));
                }
            }
        }
        environment.GetFace(Image2DCube::FaceId::PositiveZ).SetPixel(BrightX, BrightY, bright);

        const IblCookSource source(environment);
        bool success = Expect(source.GetSize() == Size && source.GetLevelCount() == 4, "full chain down to 1x1");

        const auto texel_direction = [](unsigned x, unsigned y, unsigned size) {
            return ibl_cook::GetDirectionFromCubeMapUV((static_cast<float>(x) + 0.5f) / static_cast<float>(size),
                                                       (static_cast<float>(y) + 0.5f) / static_cast<float>(size),
                                                       Image2DCube::FaceId::PositiveZ);
        };
        const auto level0 = [&](unsigned x, unsigned y) { return source.Sample(texel_direction(x, y, Size), 0.f); };

        const Vector3 clamped = level0(BrightX, BrightY);
        success &= Expect(clamped.norm() <= IblSettings::MaxEnvironmentBrightness * 1.001f &&
                              clamped.normalized().isApprox(bright.normalized(), 1e-2f),
                          "level 0 clamps a texel's length and keeps its hue");

        const Vector3 average = (level0(2, 2) + level0(3, 2) + level0(2, 3) + level0(3, 3)) * 0.25f;
        const Vector3 level1 = source.Sample(texel_direction(1, 1, Size / 2), 1.f);
        success &= Expect(level1.isApprox(average, 2e-3f), "level 1 box-filters the clamped level 0");

        const Vector3 midway = source.Sample(texel_direction(1, 1, Size / 2), 0.5f);
        const Vector3 level0_at_center = source.Sample(texel_direction(1, 1, Size / 2), 0.f);
        success &= Expect(midway.isApprox((level0_at_center + level1) * 0.5f, 1e-5f),
                          "a fractional lod blends the two levels around it");

        const Vector3 direction = texel_direction(5, 6, Size);
        success &= Expect(source.Sample(direction, 100.f) == source.Sample(direction, 3.f),
                          "lods past the chain read the last level");

        size_t expected_payload = 0;
        for (unsigned size = Size; size >= 1; size /= 2)
        {
            expected_payload +=
                Image2DCube::FaceId::Count * static_cast<size_t>(size) * size * GetPixelSize(PixelFormat::RGBAFloat16);
        }
        success &= Expect(source.GetPayload().size() * sizeof(Vector4h) == expected_payload,
                          "payload holds every level of every face");

        return success ? Result::Pass : Result::Fail;
    }

private:
    static bool Expect(bool condition, const char *description)
    {
        if (condition)
        {
            Log(Info, "IblCookSourceTest: PASS: {}", description);
        }
        else
        {
            Log(Error, "IblCookSourceTest: FAIL: {}", description);
        }
        return condition;
    }
};

static TestCaseRegistrar<IblCookSourceTest> ibl_cook_source_test_registrar("ibl_cook_source");
} // namespace sparkle
