#include "application/TestCase.h"

#include "core/Logger.h"
#include "renderer/denoiser/Reconstruction.h"

#include <set>
#include <utility>
#include <vector>

namespace sparkle
{
// How the denoiser and upscaler settings pair into the providers the gpu path tracer tries, the jitter sequence a
// split upscaler reconstructs from, and the jittered projection of the raster view. Runs anywhere: pure logic, no RHI.
class ReconstructionPlanTest : public TestCase
{
    Result OnTick(AppFramework & /*app*/) override
    {
        bool success = VerifyPairing();
        success &= VerifyJitter();
        success &= VerifyJitteredProjection();
        return success ? Result::Pass : Result::Fail;
    }

    static bool VerifyPairing()
    {
        using D = DenoiserProvider;
        using U = UpscalerProvider;

        struct Case
        {
            D denoiser;
            U upscaler;
            ReconstructionPlan expected;
            const char *description;
        };

        const std::vector<Case> cases = {
            {D::Off, U::Off, {false, D::Off, U::Off}, "off stays off"},
            {D::Auto, U::Off, {true, D::Nrd, U::Off}, "auto denoising prefers the integrated provider, then nrd"},
            {D::Nrd, U::Off, {false, D::Nrd, U::Off}, "an explicit split denoiser skips the integrated provider"},
            {D::MetalFx, U::Off, {true, D::Nrd, U::Off}, "the integrated denoiser falls back to nrd"},
            {D::Auto, U::Auto, {true, D::Nrd, U::Fsr}, "auto on both sides prefers the integrated provider"},
            {D::Auto, U::Fsr, {false, D::Nrd, U::Fsr}, "an explicit split upscaler pairs with a split denoiser"},
            {D::Nrd, U::Auto, {false, D::Nrd, U::Fsr}, "an explicit split denoiser pairs with a split upscaler"},
            {D::Nrd, U::MetalFx, {true, D::Nrd, U::Fsr}, "an integrated upscaler forces the integrated denoiser"},
            {D::MetalFx, U::Fsr, {true, D::Nrd, U::Fsr}, "an integrated denoiser forces the integrated upscaler"},
            {D::Off, U::Auto, {false, D::Off, U::Fsr}, "upscaling without denoising uses the split upscaler"},
            {D::Off, U::MetalFx, {true, D::Off, U::Fsr}, "the integrated upscaler also denoises"},
        };

        bool success = true;
        for (const auto &[denoiser, upscaler, expected, description] : cases)
        {
            success &= Expect(PlanReconstruction(denoiser, upscaler) == expected, description);
        }
        return success;
    }

    static bool VerifyJitter()
    {
        const Vector2UInt input{640, 360};
        const Vector2UInt output{1280, 720};
        // 8 phases per output pixel per input pixel
        constexpr uint32_t PhaseCount = 32;

        bool in_range = true;
        std::set<std::pair<float, float>> phases;
        for (uint32_t index = 0; index < PhaseCount; index++)
        {
            const Vector2 jitter = ComputeJitter(index, input, output);
            in_range &= jitter.cwiseAbs().maxCoeff() <= 0.5f;
            phases.emplace(jitter.x(), jitter.y());
        }

        bool success = Expect(in_range, "jitter stays within half a pixel");
        success &= Expect(phases.size() == PhaseCount, "every phase of a period is distinct");
        success &= Expect(ComputeJitter(PhaseCount, input, output) == ComputeJitter(0, input, output),
                          "the sequence repeats after its period");
        return success;
    }

    static bool VerifyJitteredProjection()
    {
        const Vector2UInt size{1280, 720};
        constexpr float Near = 0.1f;
        constexpr float Far = 1000.f;
        // 1 / tan(vertical_fov / 2)
        constexpr float InvTan = 2.f;

        // the camera's perspective projection, which flips y
        Mat4 projection = Mat4::Zero();
        projection(0, 0) = InvTan * static_cast<float>(size.y()) / static_cast<float>(size.x());
        projection(1, 1) = -InvTan;
        projection(2, 2) = -Far / (Far - Near);
        projection(2, 3) = -Near * Far / (Far - Near);
        projection(3, 2) = -1.f;

        // the pixel coordinates, y down, a view-space point projects to
        const auto to_pixel = [&size](const Mat4 &matrix, const Vector4 &point) -> Vector2 {
            const Vector4 clip = matrix * point;
            const Vector2 ndc = clip.head<2>() / clip.w();
            return (ndc * 0.5f + Vector2::Constant(0.5f)).cwiseProduct(size.cast<float>());
        };

        // above and right of the view axis
        const Vector4 point{0.3f, 0.2f, -5.f, 1.f};
        const Vector2 center = to_pixel(projection, point);
        bool success =
            Expect(center.x() > 0.5f * static_cast<float>(size.x()) && center.y() < 0.5f * static_cast<float>(size.y()),
                   "a point above the view axis projects to the upper half of the image");

        // a point moves by minus the jitter, so the pixel it lands on samples at its center plus the jitter
        bool samples_at_jitter = true;
        for (const Vector2 &jitter : {Vector2(0.5f, -0.5f), Vector2(-0.5f, 0.5f), ComputeJitter(1, size, size)})
        {
            const Vector2 offset = to_pixel(JitterProjection(projection, jitter, size), point) - center;
            samples_at_jitter &= (offset + jitter).cwiseAbs().maxCoeff() < 1e-3f;
        }
        success &=
            Expect(samples_at_jitter, "the jittered projection samples each pixel at its center plus the jitter");
        success &= Expect(JitterProjection(projection, Vector2::Zero(), size) == projection,
                          "no jitter leaves the projection unchanged");
        return success;
    }

    static bool Expect(bool condition, const char *description)
    {
        if (condition)
        {
            Log(Info, "ReconstructionPlanTest: OK - {}", description);
        }
        else
        {
            Log(Error, "ReconstructionPlanTest: FAILED - {}", description);
        }
        return condition;
    }
};

static TestCaseRegistrar<ReconstructionPlanTest> reconstruction_plan_test_registrar("reconstruction_plan");
} // namespace sparkle
