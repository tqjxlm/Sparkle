#pragma once

#include "scene/component/RenderableComponent.h"

#include <vector>

namespace sparkle
{
class EventSubscription;
class Scene;

class CameraComponent : public RenderableComponent
{
public:
    // values that have physical meaning (reflects real camera attributes)
    struct Attribute
    {
        float focal_length = 0.035f;  // 35mm
        float sensor_height = 0.024f; // full frame
        float aperture = 22.0f;
        float exposure = 1.f;
        float focus_distance = 1.f;

        void Print() const;
    };

    explicit CameraComponent(const Attribute &attribute);

    ~CameraComponent() override;

    // claims the scene input that drives camera posture and attributes. the scene owns the
    // returned subscriptions; every handler resolves the scene's current main camera at
    // dispatch time, so swapping the main camera needs no rebinding.
    [[nodiscard]] static std::vector<std::unique_ptr<EventSubscription>> BindSceneInput(Scene &scene);

#pragma region Pose

    // the camera's world pose, which its render proxy gets: the world position and the rotation from world to camera
    // space. the node's local transform holds the pose relative to the parent node in the same convention: the parent's
    // transform moves the position, and only the parent's rotation turns the view
    [[nodiscard]] Transform GetWorldPose() const;

    // places the camera at a world pose under its parent node, which keeps its transform
    void SetWorldPose(const Vector3 &position, const Rotation &rotation);

    // the next frame does not continue the frames before it, e.g. after a jump to an unrelated pose: temporal history
    // restarts and the camera has no motion in that frame
    void MarkCameraCut();

#pragma endregion

#pragma region Attributes

    [[nodiscard]] auto GetAttribute() const
    {
        return attribute_;
    }

    void SetFocusDistance(float focus_distance);

    void SetExposure(float exposure);

#pragma endregion

#pragma region Component interfaces

    void OnAttach() override;

    void OnDetach() override;

#pragma endregion

protected:
#pragma region Input

    // driven by the scene gestures BindSceneInput claims, never called from outside the camera

    virtual void PrintPosture() = 0;

    virtual void OnDragBegin()
    {
    }

    virtual void OnDragEnd()
    {
    }

    virtual void OnDrag(float, float)
    {
    }

    virtual void OnZoom(float)
    {
    }

    void SetAperture(float aperture);

#pragma endregion

    std::unique_ptr<RenderProxy> CreateRenderProxy() override;

    void CollectAttributeUpdates(RenderProxy *proxy, bool transform_changed,
                                 std::vector<std::function<void()>> &updates) override;

private:
    [[nodiscard]] Transform GetRenderTransform() const override
    {
        return GetWorldPose();
    }

    void MarkAttributeDirty();

    Attribute attribute_;

    // the render proxy has not got attribute_ yet
    uint32_t attribute_dirty_ : 1 = 0;
    // the render proxy has not got the camera cut yet
    uint32_t camera_cut_dirty_ : 1 = 0;
};
} // namespace sparkle
