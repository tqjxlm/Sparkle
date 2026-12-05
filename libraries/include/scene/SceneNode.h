#pragma once

#include "core/math/Transform.h"

#include <string_view>
#include <vector>

namespace sparkle
{
class Component;
class Scene;

class SceneNode
{
public:
    explicit SceneNode(Scene *scene, std::string name, bool is_scene_root = false)
        : scene_(scene), name_(std::move(name)), is_scene_root_(is_scene_root)
    {
        ASSERT(!name_.empty());
    }

    void Tick();

    void SetName(std::string name)
    {
        name_ = std::move(name);
    }

    [[nodiscard]] std::string_view GetName() const
    {
        return name_;
    }

    Scene *GetScene()
    {
        return scene_;
    }

#pragma region SceneGraph

    void AddChild(const std::shared_ptr<SceneNode> &child);

    void RemoveChild(SceneNode *child);

    [[nodiscard]] SceneNode *GetParent() const
    {
        return parent_;
    }

    [[nodiscard]] const std::vector<std::shared_ptr<SceneNode>> &GetChildren() const
    {
        return children_;
    }

#pragma endregion

#pragma region Component

    [[nodiscard]] const std::vector<std::shared_ptr<Component>> &GetComponents() const
    {
        return components_;
    }

    void AddComponent(const std::shared_ptr<Component> &component);

#pragma endregion

#pragma region Transform

    void SetTransform(const Mat4x4 &matrix)
    {
        local_transform_.Update(matrix);

        MarkTransformDirty();
    }

    void SetTransform(const Vector3 &translate, const Vector3 &rotation = Zeros, const Vector3 &scale = Ones)
    {
        local_transform_.Update(translate, rotation, scale);

        MarkTransformDirty();
    }

    void SetTransform(const Vector3 &translate, const Rotation &rotation, const Vector3 &scale = Ones)
    {
        local_transform_.Update(translate, rotation, scale);

        MarkTransformDirty();
    }

    // the world transform, computed from the ancestors' on demand
    [[nodiscard]] const Transform &GetTransform() const;

    [[nodiscard]] const Transform &GetLocalTransform() const
    {
        return local_transform_;
    }

    // tells the components of every node whose world transform changed since the last call, parents before children
    void PropagateTransformChange();

    void Traverse(const std::function<void(SceneNode *)> &func)
    {
        func(this);

        for (auto &child : children_)
        {
            child->Traverse(func);
        }
    }

    SceneNode *GetRootNode()
    {
        SceneNode *cur = this;
        while (cur->parent_)
        {
            cur = cur->parent_;
        }

        return cur;
    }

    const SceneNode *GetRootNode() const
    {
        const auto *cur = this;
        while (cur->parent_)
        {
            cur = cur->parent_;
        }

        return cur;
    }

    bool IsInScene() const;

#pragma endregion

private:
    void MarkTransformDirty();

    void MarkSubtreeTransformDirty();

    void OnAttachToScene();

    void OnDetachFromScene();

    Transform local_transform_;

    mutable Transform world_transform_;

    Scene *scene_ = nullptr;

    SceneNode *parent_ = nullptr;

    std::string name_;

    std::vector<std::shared_ptr<SceneNode>> children_;

    std::vector<std::shared_ptr<Component>> components_;

    // index of this node in its parent's children
    uint32_t sibling_index_ = UINT_MAX;

    // world_transform_ is stale. the descendants of a dirty node are dirty too
    mutable uint32_t transform_dirty_ : 1 = 1u;

    // the components have not been told about a world transform change. the descendants of a changed node are changed
    // too
    uint32_t transform_changed_ : 1 = 1u;

    // a descendant may be changed
    uint32_t descendant_changed_ : 1 = 0u;

    bool is_scene_root_;
};
} // namespace sparkle
