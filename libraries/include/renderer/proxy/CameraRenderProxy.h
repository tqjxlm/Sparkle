#pragma once

#include "core/RenderProxy.h"

#include "renderer/RenderConfig.h"
#include "rhi/RHIBuffer.h"

namespace sparkle
{
// the camera render proxy is used for:
// 1. translate camera parameters to view info.
// 2. view info management.
// TODO(tqjxlm) separate view from camera
class CameraRenderProxy : public RenderProxy
{
public:
    static constexpr Scalar OutputLimit = 6.f;

    struct UniformBufferData
    {
        alignas(16) Vector3 position;
        uint32_t mode;
        alignas(16) Vector3 lowerLeft;
        uint32_t max_bounce;
        alignas(16) Vector3 max_u;
        alignas(16) Vector3 max_v;
        float lensRadius;
        alignas(16) Vector2Int resolution;
    };

    // values calculated from physical attributes and used for rendering
    struct Attribute
    {
        float vertical_fov;
        float focus_distance;
        float exposure;
        float aperture_radius;

        void Print() const;
    };

    struct Posture
    {
        Vector3 position;
        Vector3 up;
        Vector3 front;
        Vector3 right;
    };

    // focus plane in world space
    struct FocusPlane
    {
        float height;
        float width;
        Vector3 max_u;
        Vector3 max_v;
        Vector3 lower_left;
    };

    void Update(RHIContext *rhi, const CameraRenderProxy &camera, const RenderConfig &config) override;

    void InitRenderResources(RHIContext *rhi, const RenderConfig &config) override;

    void OnTransformDirty(RHIContext *rhi) override;

    void ClearPixels();

    void UpdateAttribute(const Attribute &attribute)
    {
        state_ = attribute;
        attribute_dirty_ = true;
    }

    void MarkPixelDirty()
    {
        pixels_dirty_ = true;
        cumulated_sample_count_ = 0;
        pending_sample_count_ = 0;
    }

    void AccumulateSample(uint32_t sample_count)
    {
        pending_sample_count_ += sample_count;
    }

    // moves the raster view's samples by `jitter` pixels, y down, from the next Update on
    void SetJitter(const Vector2 &jitter)
    {
        jitter_ = jitter;
    }

    [[nodiscard]] RHIResourceRef<RHIBuffer> GetViewBuffer() const
    {
        return view_buffer_;
    }

    [[nodiscard]] bool NeedClear() const
    {
        return pixels_dirty_;
    }

    // the view does not continue the frames before it: the proxy renders its first frame, became the active camera or
    // jumped to an unrelated pose (CameraComponent::MarkCameraCut). the view's previous view-projection is its current
    // one, so camera motion is zero
    void MarkCameraCut()
    {
        camera_cut_ = 1;
    }

    // what the pixels show changed while the view continues: temporal history no longer applies
    void MarkHistoryInvalid()
    {
        history_invalid_ = 1;
    }

    // temporal history does not carry into this frame: a camera cut or MarkHistoryInvalid, never camera motion alone.
    // it stays set until the renderer consumes it with ClearHistoryInvalid
    [[nodiscard]] bool IsHistoryInvalid() const
    {
        return camera_cut_ || history_invalid_;
    }

    // also ends the camera cut
    void ClearHistoryInvalid()
    {
        camera_cut_ = 0;
        history_invalid_ = 0;
    }

    [[nodiscard]] auto GetAttribute() const
    {
        return state_;
    }

    [[nodiscard]] auto GetPosture() const
    {
        return posture_;
    }

    [[nodiscard]] auto GetFocusPlane() const
    {
        return focus_plane_;
    }

    [[nodiscard]] uint32_t GetCumulatedSampleCount() const
    {
        return cumulated_sample_count_;
    }

    [[nodiscard]] TransformMatrix GetViewMatrix() const
    {
        return view_matrix_;
    }

    [[nodiscard]] Mat4 GetProjectionMatrix() const
    {
        return projection_matrix_;
    }

    // the projection the raster passes draw with: GetProjectionMatrix with the jitter applied
    [[nodiscard]] Mat4 GetJitteredProjectionMatrix() const;

    [[nodiscard]] Mat4 GetViewProjectionMatrix() const
    {
        return view_projection_matrix_;
    }

    // The view-projection matrix from the previous frame. Used for screen-space motion vectors
    // (reprojection). Equals the current matrix when the camera is static and across a camera cut.
    [[nodiscard]] Mat4 GetPrevViewProjectionMatrix() const
    {
        return prev_view_projection_matrix_;
    }

    [[nodiscard]] float GetNear() const
    {
        return near_;
    }

    [[nodiscard]] float GetFar() const
    {
        return far_;
    }

    [[nodiscard]] UniformBufferData GetUniformBufferData(const RenderConfig &config) const
    {
        return {.position = posture_.position,
                .mode = static_cast<uint32_t>(config.debug_mode),
                .lowerLeft = focus_plane_.lower_left,
                .max_bounce = config.max_bounce,
                .max_u = focus_plane_.max_u,
                .max_v = focus_plane_.max_v,
                .lensRadius = state_.aperture_radius,
                .resolution = config.GetResolution().scene.cast<int>()};
    }

private:
    void SetupProjectionMatrix();

    Attribute state_;
    Posture posture_;
    FocusPlane focus_plane_;

    TransformMatrix view_matrix_;
    Mat4 projection_matrix_;
    Mat4 view_projection_matrix_;
    Mat4 prev_view_projection_matrix_;
    Vector2 jitter_ = Vector2::Zero();

    // the output_image the history belongs to
    RenderConfig::OutputImage output_image_;

    float aspect_ratio_;
    // the scene resolution the projection and the accumulated pixels belong to
    Vector2UInt scene_resolution_ = Vector2UInt::Zero();
    float near_ = 0.1f;
    float far_ = 1000.f;

    unsigned pending_sample_count_ = 0;
    unsigned cumulated_sample_count_ = 0;

    RHIResourceRef<RHIBuffer> view_buffer_;

    uint32_t pixels_dirty_ : 1 = 1;
    uint32_t attribute_dirty_ : 1 = 1;
    uint32_t need_cpu_frame_buffer_ : 1 = 0;
    uint32_t camera_cut_ : 1 = 1;
    uint32_t history_invalid_ : 1 = 0;
};
} // namespace sparkle
