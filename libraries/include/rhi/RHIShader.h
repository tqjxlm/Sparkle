#pragma once

#include "rhi/RHIResource.h"

#include "core/Exception.h"
#include "core/Logger.h"

#include <functional>
#include <optional>

namespace sparkle
{
enum class RHIShaderStage : uint8_t
{
    Vertex = 0,
    Pixel,
    Compute,
    Count
};

struct RHIShaderStageUsage
{
    uint8_t Vertex : 1 = 0;
    uint8_t Pixel : 1 = 0;
    uint8_t Compute : 1 = 0;

    [[nodiscard]] bool UsedInStage(RHIShaderStage stage) const
    {
        switch (stage)
        {
        case RHIShaderStage::Vertex:
            return Vertex;
        case RHIShaderStage::Pixel:
            return Pixel;
        case RHIShaderStage::Compute:
            return Compute;
        case RHIShaderStage::Count:
        default:
            UnImplemented(stage);
        }
        return false;
    }
};

// the resources a compiled shader variant uses and where they live, as the shader compiler's binding manifest
// (docs/ShaderCompiler.md) lists them
struct RHIShaderManifest
{
    enum class Kind : uint8_t
    {
        ConstantBuffer,
        StorageBuffer,
        Texture,
        StorageTexture,
        Sampler,
        AccelerationStructure,
        InputAttachment,
    };

    struct Resource
    {
        std::string name;
        Kind kind;
        // a Vulkan descriptor set and binding number. on Metal, set 0 and the index in the kind's argument table, or
        // the color attachment index of an input attachment
        uint32_t set;
        uint32_t binding;
        bool is_bindless;
    };

    std::string entry_point;
    // sorted by set and binding
    std::vector<Resource> resources;
};

// a shader resource as C++ declares it and, once its binding is active, where the compiled shader places it
struct RHIShaderResourceReflection
{
    enum class ResourceType : uint8_t
    {
        UniformBuffer,
        DynamicUniformBuffer,
        StorageBuffer,
        Texture2D,
        Sampler,
        StorageImage2D,
        AccelerationStructure,
        // a Texture2D binding that a shader variant reads pixel-locally instead: an input attachment on Vulkan, a
        // framebuffer fetch without any binding on Metal
        InputAttachment,
    };

    std::string_view name;
    ResourceType type;
    bool is_bindless;
    uint32_t set = UINT_MAX;
    uint32_t binding = UINT_MAX;
};

class RHIShader;
class RHIShaderResourceTable;
class RHIShaderResourceSet;

// binding point between a resource declared in C++ and the resource bound to it at run time. the pipeline resolves it
// against the manifest of its compiled shader: it is active where the manifest lists the resource, and inactive where
// the compiler removed the resource or the shader never declared it, so binding to it does nothing.
class RHIShaderResourceBinding
{
public:
    static constexpr uint32_t MaxBindlessResources = 1024;

    RHIShaderResourceBinding(RHIShaderResourceTable *resource_table, std::string_view name,
                             RHIShaderResourceReflection::ResourceType type, bool is_bindless);

    [[nodiscard]] RHIResource *GetResource() const
    {
        return resource_;
    }

    [[nodiscard]] const RHIShaderResourceReflection *GetReflection() const
    {
        return &decl_;
    }

    [[nodiscard]] bool IsActive() const
    {
        return state_ == State::Active;
    }

    [[nodiscard]] bool IsBindless() const
    {
        return decl_.is_bindless;
    }

    [[nodiscard]] RHIShaderResourceReflection::ResourceType GetType() const
    {
        return decl_.type;
    }

protected:
    void BindResource(RHIResource *resource, bool rebind);

private:
    friend class RHIShaderResourceTable;
    friend class RHIShaderResourceSet;

    enum class State : uint8_t
    {
        // its pipeline has not compiled yet
        Unresolved,
        Inactive,
        Active,
    };

    // takes the location of the manifest resource of the same name, and the input attachment type for a Texture2D the
    // shader reads as one. aborts where the manifest resource's kind or arrayness contradicts the C++ declaration.
    void Activate(const RHIShader &shader, const RHIShaderManifest::Resource &resource);

    RHIShaderResourceReflection decl_;
    State state_ = State::Unresolved;
    RHIResource *resource_ = nullptr;
    std::optional<size_t> resource_id_;
    RHIShaderResourceSet *parent_set_ = nullptr;
};

class RHIBuffer;
class RHIImageView;
class RHISampler;
class RHITLAS;
class RHIResourceArray;

template <RHIShaderResourceReflection::ResourceType Type, bool IsArray>
class RHIShaderResourceBindingTyped : public RHIShaderResourceBinding
{
public:
    RHIShaderResourceBindingTyped(RHIShaderResourceTable *resource_table, std::string_view name)
        : RHIShaderResourceBinding(resource_table, name, Type, IsArray)
    {
    }

    // this layer of wrapping is for contraining the type of resource that can be bound
    template <class T>
        requires std::derived_from<T, RHIResource>
    void BindResource(T *resource, bool rebind = false)
    {
        if constexpr (IsArray)
        {
            static_assert(std::derived_from<T, RHIResourceArray>);

            if (resource->GetUnderlyingType() != Type)
            {
                Log(Error, "cannot bind {} resource array to {} shader resource {}",
                    Enum2Str(resource->GetUnderlyingType()), Enum2Str(Type), GetReflection()->name);
                DumpAndAbort();
            }
        }
        else
        {
            if constexpr (Type == RHIShaderResourceReflection::ResourceType::UniformBuffer)
            {
                static_assert(std::derived_from<T, RHIBuffer>);
            }
            else if constexpr (Type == RHIShaderResourceReflection::ResourceType::DynamicUniformBuffer)
            {
                static_assert(std::derived_from<T, RHIBuffer>);
            }
            else if constexpr (Type == RHIShaderResourceReflection::ResourceType::StorageBuffer)
            {
                static_assert(std::derived_from<T, RHIBuffer>);
            }
            else if constexpr (Type == RHIShaderResourceReflection::ResourceType::Texture2D)
            {
                static_assert(std::derived_from<T, RHIImageView>, "Did you forget to call GetView() on the texture?");
            }
            else if constexpr (Type == RHIShaderResourceReflection::ResourceType::Sampler)
            {
                static_assert(std::derived_from<T, RHISampler>);
            }
            else if constexpr (Type == RHIShaderResourceReflection::ResourceType::StorageImage2D)
            {
                static_assert(std::derived_from<T, RHIImageView>);
            }
            else if constexpr (Type == RHIShaderResourceReflection::ResourceType::AccelerationStructure)
            {
                static_assert(std::derived_from<T, RHITLAS>);
            }
            else
            {
                UnImplemented(Type);
            }
        }

        // check ok, hand over to parent class
        RHIShaderResourceBinding::BindResource(resource, rebind);
    }

    // this layer of wrapping is for type matching
    template <class T>
        requires std::derived_from<T, RHIResource>
    void BindResource(RHIResourceRef<T> resource, bool rebind = false)
    {
        BindResource(resource.get(), rebind);
    }
};

// the active bindings of every stage of a pipeline that share one descriptor set (a VkDescriptorSet), sorted by
// binding number. binding numbers may have gaps, and a set may be empty.
class RHIShaderResourceSet
{
public:
    struct Entry
    {
        uint32_t binding;
        // one per stage whose shader uses the binding number, all of the same name and type
        std::vector<RHIShaderResourceBinding *> stage_bindings;

        // the binding of the first stage, which stands for all of them
        [[nodiscard]] const RHIShaderResourceBinding *GetBinding() const
        {
            return stage_bindings.front();
        }
    };

    // adds an active binding at its binding number. another stage's binding at that number shares its entry, and
    // aborts unless it has the same name and type.
    void AddBinding(RHIShaderResourceBinding *binding);

    void MarkResourceDirty()
    {
        resource_dirty_ = true;
    }

    // aborts where an entry has no resource bound, or its stage bindings hold different resources
    [[nodiscard]] uint32_t GetResourceHash() const
    {
        if (resource_dirty_)
        {
            UpdateResourceHash();
        }

        return resource_hash_;
    }

    [[nodiscard]] uint32_t GetLayoutHash() const
    {
        ASSERT_F(layout_hash_ != 0, "should call UpdateLayoutHash before this");
        return layout_hash_;
    }

    [[nodiscard]] const std::vector<Entry> &GetEntries() const
    {
        return entries_;
    }

    void UpdateLayoutHash();

private:
    void UpdateResourceHash() const;

    mutable bool resource_dirty_ = true;

    mutable uint32_t resource_hash_;

    uint32_t layout_hash_ = 0;

    std::vector<Entry> entries_;
};

// the C++ declarations of every resource a shader may use. its typed binding members are the API to bind resources.
class RHIShaderResourceTable
{
public:
    virtual ~RHIShaderResourceTable() = default;

    // every binding the table declares, active or not
    [[nodiscard]] const auto &GetBindings() const
    {
        return bindings_;
    }

    // resolves every binding against the manifest of `shader`, the loaded shader its pipeline compiles. aborts on a
    // manifest resource the table does not declare.
    void Initialize(const RHIShader &shader);

    void RegisterBinding(RHIShaderResourceBinding *binding)
    {
        bindings_.push_back(binding);
    }

private:
    bool initialized_ = false;

    std::vector<RHIShaderResourceBinding *> bindings_;
};

// a resource bound through a binding member of a ResourceTable type instead of into one table: it binds into every
// table of that type it is applied to, so one binding serves every pipeline whose shader uses the table
class RHIMemberBinding
{
public:
    template <class Table, RHIShaderResourceReflection::ResourceType Type, class T>
    RHIMemberBinding(RHIShaderResourceBindingTyped<Type, false> &(Table::*member)(), RHIResourceRef<T> resource)
        : bind_([member, bound = std::move(resource)](RHIShaderResourceTable &table) {
              auto *typed = dynamic_cast<Table *>(&table);
              if (typed)
              {
                  (typed->*member)().BindResource(bound);
              }
              return typed != nullptr;
          })
    {
    }

    // binds the resource when `table` is of the member's table type and returns true, and ignores other tables. each
    // call costs a std::function call and a dynamic_cast, and the command context calls it for every set binding and
    // every table of the pipeline at each draw and dispatch.
    bool BindTo(RHIShaderResourceTable &table) const
    {
        return bind_(table);
    }

private:
    std::function<bool(RHIShaderResourceTable &)> bind_;
};

class RHIShaderInfo
{
public:
    virtual ~RHIShaderInfo() = default;

    [[nodiscard]] virtual std::unique_ptr<RHIShaderResourceTable> CreateShaderResourceTable() const = 0;

    [[nodiscard]] const std::string &GetName() const
    {
        return name_;
    }

    [[nodiscard]] RHIShaderStage GetStage() const
    {
        return stage_;
    }

    [[nodiscard]] const std::string &GetPath() const
    {
        return path_;
    }

protected:
    RHIShaderInfo() = default;

    RHIShaderStage stage_;
    std::string name_;
    std::string path_;
};

#define REGISTGER_SHADER(class_name, stage, path)                                                                      \
private:                                                                                                               \
    class_name()                                                                                                       \
    {                                                                                                                  \
        stage_ = stage;                                                                                                \
        path_ = path;                                                                                                  \
        name_ = #class_name;                                                                                           \
    }                                                                                                                  \
                                                                                                                       \
public:                                                                                                                \
    static RHIShaderStage GetStage()                                                                                   \
    {                                                                                                                  \
        return stage;                                                                                                  \
    }                                                                                                                  \
                                                                                                                       \
    static const class_name *GetShaderInfo()                                                                           \
    {                                                                                                                  \
        static const class_name instance;                                                                              \
        return &instance;                                                                                              \
    }

// NOLINTBEGIN(bugprone-macro-parentheses)
#define BEGIN_SHADER_RESOURCE_TABLE(BaseClass)                                                                         \
public:                                                                                                                \
    class ResourceTable : public BaseClass                                                                             \
    {
// NOLINTEND(bugprone-macro-parentheses)

#define END_SHADER_RESOURCE_TABLE                                                                                      \
    }                                                                                                                  \
    ;                                                                                                                  \
                                                                                                                       \
    std::unique_ptr<RHIShaderResourceTable> CreateShaderResourceTable() const override                                 \
    {                                                                                                                  \
        return std::make_unique<ResourceTable>();                                                                      \
    }

// NOLINTBEGIN(readability-identifier-naming)
#define USE_SHADER_RESOURCE_INTERNAL(name, type, is_bindless)                                                          \
public:                                                                                                                \
    RHIShaderResourceBindingTyped<type, is_bindless> &name()                                                           \
    {                                                                                                                  \
        return ShaderResource_##name;                                                                                  \
    }                                                                                                                  \
                                                                                                                       \
protected:                                                                                                             \
    RHIShaderResourceBindingTyped<type, is_bindless> ShaderResource_##name = {this, #name};

#define USE_SHADER_RESOURCE(name, type) USE_SHADER_RESOURCE_INTERNAL(name, type, false)
#define USE_SHADER_RESOURCE_BINDLESS(name, type) USE_SHADER_RESOURCE_INTERNAL(name, type, true)

// NOLINTEND(readability-identifier-naming)

class RHIShader : public RHIResource
{
public:
    // `variant` is the define the shader build compiles the variant with (shaders/CMakeLists.txt), empty for the base
    // variant. every variant of a shader shares its RHIShaderInfo, and so its ResourceTable type.
    RHIShader(const RHIShaderInfo *shader_info, std::string variant)
        : RHIResource(variant.empty() ? shader_info->GetName() : shader_info->GetName() + "." + variant),
          shader_info_(shader_info), variant_(std::move(variant))
    {
    }

    [[nodiscard]] bool IsValid() const
    {
        return loaded_;
    }

    [[nodiscard]] const RHIShaderInfo *GetInfo() const
    {
        return shader_info_;
    }

    // the path of the compiled variant without its extension
    [[nodiscard]] std::string GetCompiledPath() const
    {
        return variant_.empty() ? shader_info_->GetPath() : shader_info_->GetPath() + "." + variant_;
    }

    [[nodiscard]] const RHIShaderManifest &GetManifest() const
    {
        ASSERT(IsValid());
        return manifest_;
    }

    // loads the compiled variant and its manifest
    virtual void Load() = 0;

protected:
    // reads the manifest the shader compiler wrote next to the compiled variant, whose file name extension is
    // `extension`
    void LoadManifest(std::string_view extension);

    const RHIShaderInfo *shader_info_;
    std::string variant_;
    RHIShaderManifest manifest_;
    bool loaded_ = false;
};
} // namespace sparkle
