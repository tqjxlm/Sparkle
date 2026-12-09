#include "scene/component/camera/CameraComponent.h"

#include "application/InputManager.h"
#include "core/Logger.h"
#include "renderer/proxy/CameraRenderProxy.h"
#include "scene/Scene.h"

namespace sparkle
{
// one f-stop per key press
constexpr float ApertureStep = 1.f;

CameraComponent::CameraComponent(const Attribute &attribute) : attribute_(attribute)
{
}

CameraComponent::~CameraComponent() = default;

std::vector<std::unique_ptr<EventSubscription>> CameraComponent::BindSceneInput(Scene &scene)
{
    auto *input_manager = InputManager::Instance();
    if (!input_manager)
    {
        return {};
    }

    std::vector<std::unique_ptr<EventSubscription>> subscriptions;

    subscriptions.push_back(input_manager->OnSceneDragBegin().Subscribe([&scene]() {
        if (auto *camera = scene.GetMainCamera())
        {
            camera->OnDragBegin();
        }
    }));

    subscriptions.push_back(input_manager->OnSceneDragEnd().Subscribe([&scene]() {
        if (auto *camera = scene.GetMainCamera())
        {
            camera->OnDragEnd();
        }
    }));

    // a drag along x orbits around the vertical axis, so the deltas cross over
    subscriptions.push_back(input_manager->OnSceneDrag().Subscribe([&scene](Vector2 delta) {
        if (auto *camera = scene.GetMainCamera())
        {
            camera->OnDrag(delta.y(), -delta.x());
        }
    }));

    subscriptions.push_back(input_manager->OnSceneZoom().Subscribe([&scene](float amount) {
        if (auto *camera = scene.GetMainCamera())
        {
            camera->OnZoom(amount);
        }
    }));

    auto bind_aperture_step = [input_manager, &scene, &subscriptions](Key key, float step) {
        subscriptions.push_back(input_manager->BindKey(InputLayer::Scene, {.key = key}, [&scene, step]() {
            auto *camera = scene.GetMainCamera();
            if (!camera)
            {
                return false;
            }

            camera->SetAperture(camera->GetAttribute().aperture + step);
            return true;
        }));
    };

    bind_aperture_step(Key::Up, ApertureStep);
    bind_aperture_step(Key::Down, -ApertureStep);

    subscriptions.push_back(input_manager->BindKey(InputLayer::Scene, {.key = Key::P}, [&scene]() {
        auto *camera = scene.GetMainCamera();
        if (!camera)
        {
            return false;
        }

        camera->PrintPosture();
        return true;
    }));

    return subscriptions;
}

Transform CameraComponent::GetWorldPose() const
{
    const auto &local = GetLocalTransform();
    const auto *parent = node_->GetParent();
    if (!parent)
    {
        return local;
    }

    const auto &parent_transform = parent->GetTransform();

    // the world-to-camera rotation undoes the parent's rotation before the local one. under a parent without a
    // transform both products are exact, so the pose's matrix is the local one bit for bit
    TransformData pose = TransformData::Identity();
    pose.linear() =
        local.GetMatrix().topLeftCorner<3, 3>() * parent_transform.GetRotation().conjugate().toRotationMatrix();
    pose.translation() = parent_transform.TransformPoint(local.GetTranslation());

    return Transform(pose, pose.inverse(Eigen::TransformTraits::Affine));
}

void CameraComponent::SetWorldPose(const Vector3 &position, const Rotation &rotation)
{
    const auto *parent = node_->GetParent();
    if (!parent)
    {
        node_->SetTransform(position, rotation);
        return;
    }

    const auto &parent_transform = parent->GetTransform();
    node_->SetTransform(parent_transform.GetInvTransformData() * position, rotation * parent_transform.GetRotation());
}

void CameraComponent::MarkCameraCut()
{
    camera_cut_dirty_ = true;

    MarkRenderStateDirty();
}

void CameraComponent::SetExposure(float exposure)
{
    // TODO(tqjxlm): exposure as in photography terminology
    attribute_.exposure = exposure;

    MarkAttributeDirty();
}

void CameraComponent::SetAperture(float aperture)
{
    auto new_aperture = std::clamp(aperture, 0.95f, 22.f);
    if (std::abs(new_aperture - attribute_.aperture) < Eps)
    {
        return;
    }

    attribute_.aperture = new_aperture;

    MarkAttributeDirty();
}

void CameraComponent::SetFocusDistance(float focus_distance)
{
    // assume fixed focal length
    attribute_.focus_distance = focus_distance;

    MarkAttributeDirty();
}

// translate physical attributes to render attributes
static auto CalculateRenderAttribute(const CameraComponent::Attribute &attribute)
{
    return CameraRenderProxy::Attribute{
        .vertical_fov = 2.f * std::atan(attribute.sensor_height / (2.f * attribute.focal_length)),
        .focus_distance = attribute.focus_distance,
        .exposure = attribute.exposure,
        .aperture_radius = attribute.focal_length / attribute.aperture * 0.5f,
    };
}

std::unique_ptr<RenderProxy> CameraComponent::CreateRenderProxy()
{
    auto proxy = std::make_unique<CameraRenderProxy>();

    proxy->UpdateAttribute(CalculateRenderAttribute(attribute_));
    attribute_dirty_ = false;
    // a new proxy starts with a camera cut
    camera_cut_dirty_ = false;

    return proxy;
}

void CameraComponent::OnAttach()
{
    Component::OnAttach();

    RecreateRenderProxy();

    node_->GetScene()->AddCamera(this);
}

void CameraComponent::OnDetach()
{
    node_->GetScene()->RemoveCamera(this);

    RenderableComponent::OnDetach();
}

void CameraComponent::MarkAttributeDirty()
{
    attribute_dirty_ = true;

    MarkRenderStateDirty();
}

void CameraComponent::CollectAttributeUpdates(RenderProxy *proxy, bool transform_changed,
                                              std::vector<std::function<void()>> &updates)
{
    RenderableComponent::CollectAttributeUpdates(proxy, transform_changed, updates);

    if (attribute_dirty_)
    {
        attribute_dirty_ = false;
        updates.emplace_back(
            [camera_proxy = static_cast<CameraRenderProxy *>(proxy),
             attribute = CalculateRenderAttribute(attribute_)]() { camera_proxy->UpdateAttribute(attribute); });
    }

    if (camera_cut_dirty_)
    {
        camera_cut_dirty_ = false;
        updates.emplace_back(
            [camera_proxy = static_cast<CameraRenderProxy *>(proxy)]() { camera_proxy->MarkCameraCut(); });
    }
}

void CameraComponent::Attribute::Print() const
{
    Log(Info, "camera attribute: focal_length {} sensor_height {} aperture {} exposure {}", focal_length, sensor_height,
        aperture, exposure);
}
} // namespace sparkle
