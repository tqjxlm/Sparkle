#include "scene/component/camera/OrbitCameraComponent.h"

#include "core/Logger.h"
#include "core/math/Utilities.h"

namespace Eigen
{
// NOLINTBEGIN(misc-use-internal-linkage)
// to suppress -Wctad-maybe-unsupported
template <typename T> AngleAxis(T, T) -> AngleAxis<T>;
// NOLINTEND(misc-use-internal-linkage)
} // namespace Eigen

namespace sparkle
{
void OrbitCameraComponent::UpdateTransform()
{
    const Vector3 relative_rotation = utilities::ToRadian(Vector3(-pitch_, 0.f, -yaw_));

    auto rotation_transform =
        Eigen::AngleAxis(relative_rotation.z(), Up) * Eigen::AngleAxis(relative_rotation.x(), Right);

    const Vector3 relative_direction = rotation_transform * Front;

    SetFocusDistance(radius_);

    const Vector3 position = relative_direction * -radius_ + center_;

    SetWorldPose(position, utilities::EulerRotationToRotationAxis(-relative_rotation));
}

void OrbitCameraComponent::SetupFromTransform()
{
    const auto pose = GetWorldPose();

    const Vector3 position = pose.GetTranslation();

    // the pose holds the world-to-camera rotation, so the world-space forward needs the inverse
    const Vector3 forward = pose.GetRotation().conjugate() * Front;

    // yaw: project forward onto XY plane and get angle with Y axis
    yaw_ = utilities::ToDegree(std::atan2(forward.x(), forward.y()));

    // pitch: angle between forward and XY plane
    pitch_ = utilities::ToDegree(-std::asin(forward.z()));

    // the transform alone cannot tell where the orbit center is.
    // assume the camera focuses on it, which holds for every camera set up via Setup().
    radius_ = GetAttribute().focus_distance;

    ASSERT(radius_ > 0.f);

    center_ = position + forward * radius_;

    SetFocusDistance(radius_);
}

void OrbitCameraComponent::PrintPosture()
{
    Log(Info, "radius {}. yaw {}. pitch {}.", radius_, yaw_, pitch_);
}
} // namespace sparkle
