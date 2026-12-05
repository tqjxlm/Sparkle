#include "application/AppFramework.h"
#include "application/RenderFramework.h"
#include "application/TestCase.h"
#include "core/Logger.h"
#include "core/task/TaskManager.h"
#include "renderer/proxy/MaterialRenderProxy.h"
#include "scene/Scene.h"
#include "scene/component/primitive/PrimitiveComponent.h"
#include "scene/material/Material.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace sparkle
{
enum class MaterialChange : uint8_t
{
    // the base color turns red
    BaseColor,
    // the surface turns black and emits green
    Emission,
};

// changes the parameters of the largest primitive's material between two screenshots. the render proxy of the material
// must hold the new parameters once the render thread ran the frame's render updates, and
// tests/scene/material_update_test.py requires the second screenshot to show the primitive in the new color, which
// fails when a pipeline keeps the old parameters or a path tracer keeps its accumulation.
template <MaterialChange Change> class MaterialUpdateTest : public TestCase
{
public:
    // frames the renderer gets to pick the change up before its convergence is polled
    static constexpr uint32_t SettleFrames = 10;

    // below the path tracer's firefly clamp
    static constexpr float EmittedRadiance = 4.f;

    static constexpr float Tolerance = 1e-6f;

    Result OnTick(AppFramework &app) override
    {
        auto *render_framework = app.GetRenderFramework();

        switch (stage_)
        {
        case Stage::WaitInitialRender:
            if (render_framework->IsReadyForAutoScreenshot())
            {
                screenshot_ = render_framework->RequestTakeScreenshot("material_update_before");
                stage_ = Stage::WaitBeforeScreenshot;
            }
            break;

        case Stage::WaitBeforeScreenshot:
            if (screenshot_->IsCompleted())
            {
                material_ = PickMaterial(app.GetScene());
                if (!material_)
                {
                    Log(Error, "MaterialUpdateTest: the scene has no primitive with a material");
                    return Result::Fail;
                }

                ApplyChange();
                stage_ = Stage::CheckRenderProxy;
            }
            break;

        case Stage::CheckRenderProxy:
            // the render updates of the previous frame reach the render thread before this check
            CheckRenderProxy(app.GetScene());
            settle_frame_ = frame_ + SettleFrames;
            stage_ = Stage::WaitChangedRender;
            break;

        case Stage::WaitChangedRender:
            if (frame_ >= settle_frame_ && render_framework->IsReadyForAutoScreenshot())
            {
                screenshot_ = render_framework->RequestTakeScreenshot("material_update_after");
                stage_ = Stage::WaitAfterScreenshot;
            }
            break;

        case Stage::WaitAfterScreenshot:
            if (screenshot_->IsCompleted() && (!render_check_ || render_check_->IsReady()))
            {
                return HasFailed() ? Result::Fail : Result::Pass;
            }
            break;

        default:
            break;
        }

        return Result::Pending;
    }

private:
    enum class Stage : uint8_t
    {
        WaitInitialRender,
        WaitBeforeScreenshot,
        CheckRenderProxy,
        WaitChangedRender,
        WaitAfterScreenshot,
    };

    // the largest primitive is the one most likely in view, e.g. the packaged scene's floor
    static Material *PickMaterial(Scene *scene)
    {
        PrimitiveComponent *picked = nullptr;
        for (auto *primitive : scene->GetPrimitives())
        {
            if (!primitive->GetMaterial())
            {
                continue;
            }

            if (picked == nullptr ||
                primitive->GetWorldBoundingBox().Size().norm() > picked->GetWorldBoundingBox().Size().norm())
            {
                picked = primitive;
            }
        }

        return picked ? picked->GetMaterial() : nullptr;
    }

    void ApplyChange()
    {
        // changes within one frame reach the render proxy as one, with the last values
        material_->SetBaseColor(Ones * 0.5f);

        if constexpr (Change == MaterialChange::BaseColor)
        {
            material_->SetBaseColor({1.f, 0.f, 0.f});
        }
        else
        {
            material_->SetBaseColor(Zeros);
            material_->SetEmissiveColor({0.f, EmittedRadiance, 0.f});
        }
    }

    void CheckRenderProxy(Scene *scene)
    {
        auto *proxy = scene->GetMaterialRenderProxy(material_);
        Expect(proxy != nullptr, "the material has a render proxy");
        if (!proxy)
        {
            return;
        }

        const MaterialRenderProxy::MaterialRenderData expected(material_->GetRawMaterial());
        render_check_ = TaskManager::RunInRenderThread([this, proxy, expected]() {
            const auto actual = proxy->GetRenderData();
            const auto matches = [](float a, float b) { return std::abs(a - b) < Tolerance; };
            Expect(std::ranges::equal(actual.baseColor, expected.baseColor, matches) &&
                       std::ranges::equal(actual.emissiveColor, expected.emissiveColor, matches) &&
                       matches(actual.metallic, expected.metallic) && matches(actual.roughness, expected.roughness) &&
                       matches(actual.eta, expected.eta),
                   "the material's render proxy has the parameters set last");
        });
    }

    Stage stage_ = Stage::WaitInitialRender;

    std::shared_ptr<ScreenshotRequest> screenshot_;

    std::shared_ptr<TaskFuture<>> render_check_;

    // owned by a primitive of the scene, which dies before the test case
    Material *material_ = nullptr;

    uint32_t settle_frame_ = 0;
};

using MaterialBaseColorUpdateTest = MaterialUpdateTest<MaterialChange::BaseColor>;
using MaterialEmissionUpdateTest = MaterialUpdateTest<MaterialChange::Emission>;

static TestCaseRegistrar<MaterialBaseColorUpdateTest> material_update_registrar("material_update");
static TestCaseRegistrar<MaterialEmissionUpdateTest> material_emission_update_registrar("material_emission_update");
} // namespace sparkle
