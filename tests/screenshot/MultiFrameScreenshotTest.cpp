#include "application/TestCase.h"

#include "application/AppFramework.h"
#include "application/RenderFramework.h"
#include "core/Logger.h"

#include <bitset>
#include <format>

namespace sparkle
{

/// Captures multiple screenshots after the renderer reaches max_spp.
/// Useful for verifying temporal stability of denoiser output across frames.
///
/// Usage: --test_case multi_frame_screenshot --pipeline gpu --max_spp 16 --test_timeout 500
///
/// Each capture waits for the previous readback, so the captures are a few frames apart. Each is requested on a frame
/// whose index modulo JitterPhases no earlier capture used: the render thread renders one frame per main-thread frame,
/// in order, so the captures show distinct phases of the camera jitter, and a temporal anti-aliasing that shimmers
/// with the jitter period cannot look steady. The logged phase is that index, which differs from the renderer's jitter
/// index by a constant.
class MultiFrameScreenshotTest : public TestCase
{
public:
    Result OnTick(AppFramework &app) override
    {
        if (captured_count_ >= FramesToCapture)
        {
            return Result::Pass;
        }

        if (!ready_to_capture_ && app.GetRenderFramework()->IsReadyForAutoScreenshot())
        {
            ready_to_capture_ = true;
            Log(Info, "{}: renderer ready at frame {}", GetName(), frame_);
        }

        if (!ready_to_capture_)
        {
            return Result::Pending;
        }

        if (active_request_)
        {
            if (active_request_->IsCompleted())
            {
                active_request_.reset();
                captured_count_++;
                Log(Info, "{}: captured frame {} of {}", GetName(), captured_count_, FramesToCapture);
            }
            return captured_count_ >= FramesToCapture ? Result::Pass : Result::Pending;
        }

        const uint32_t phase = frame_ % JitterPhases;
        if (used_phases_.test(phase))
        {
            return Result::Pending;
        }
        used_phases_.set(phase);

        auto name = std::format("multi_frame_{}", captured_count_);
        Log(Info, "{}: requests {} at frame {}, jitter phase {}", GetName(), name, frame_, phase);
        active_request_ = app.GetRenderFramework()->RequestTakeScreenshot(name);
        return Result::Pending;
    }

private:
    static constexpr uint32_t FramesToCapture = 5;
    // the jitter period at render_scale 1 (ComputeJitter); a lower render_scale multiplies it, so distinct phases
    // modulo this period are distinct in a longer one too
    static constexpr uint32_t JitterPhases = 8;
    static_assert(FramesToCapture <= JitterPhases);

    uint32_t captured_count_ = 0;
    bool ready_to_capture_ = false;
    std::bitset<JitterPhases> used_phases_;
    std::shared_ptr<ScreenshotRequest> active_request_;
};

static TestCaseRegistrar<MultiFrameScreenshotTest> multi_frame_screenshot_registrar("multi_frame_screenshot");
} // namespace sparkle
