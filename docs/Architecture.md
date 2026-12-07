# Architecture

Sparkle builds one app per platform framework. A thin framework layer hosts a shared engine library: the main thread runs the scene, a render thread renders it through one of four pipelines, and an RHI abstracts Vulkan and Metal.

## Modules

A frame flows top to bottom: the framework drives the application's main loop, which updates the scene on the main thread and hands render tasks to the render thread, where the renderer records a render graph and the RHI submits it.

| module        | role                                                                                                                   |
| ------------- | ---------------------------------------------------------------------------------------------------------------------- |
| `frameworks`  | per-platform entry point, window and native input (glfw, macos, ios, android), behind `NativeView`                     |
| `application` | `AppFramework` main loop, `RenderFramework` render thread, `InputManager`, `SessionManager`, `TestCase`, cook pipeline |
| `scene`       | scene graph, components and materials; `SceneManager` loads scenes                                                     |
| `renderer`    | one `Renderer` per pipeline over render proxies that mirror the scene; render graph, passes, denoisers                 |
| `rhi`         | `RHIContext` over Vulkan or Metal                                                                                      |
| `io`          | image, glTF and USD loading, USD export, texture compression                                                           |
| `core`        | tasks, config, files and paths, logging, events, the cook artifact store                                               |

Subsystems have their own docs, listed in the [index](README.md#subsystems).

## Repository Map

```text
build.py, run.py          build pipeline and launcher entry points (see Build.md, Run.md)
build_system/<framework>/ per-framework builders; build output in output/, IDE projects in project/, archives in product/
libraries/include/        engine headers, one directory per layer above
libraries/source/         engine sources, plus platform/ for OS-specific code
frameworks/source/        framework layer (apple/ is shared by macos and ios)
shaders/                  Slang sources: standard/ raster, ray_trace/ path tracer, screen/ post and cook,
                          utilities/ compute helpers, include/ shared headers, nrd/ the NRD shader cook,
                          metalfx/ and fsr/ the MetalFX and FSR passes
resources/                packaged assets (packed/) and default config
tests/                    test cases, evaluators, registry.json and coverage.csv (see Test.md)
tools/                    standalone host tools: shader_compiler/ (see ShaderCompiler.md)
dev/                      validation, CI generator and developer tools
ide/                      IDE config templates
thirdparty/               dependencies as git submodules, plus a vendored FidelityFX subset
```

## Key Entry Points

| Component         | Location                                                                                            | Role                                        |
| ----------------- | --------------------------------------------------------------------------------------------------- | ------------------------------------------- |
| `AppFramework`    | [libraries/source/application/](../libraries/source/application/)                                   | application base class and main loop        |
| `RenderFramework` | [libraries/source/application/](../libraries/source/application/)                                   | render thread and renderer lifecycle        |
| `NativeView`      | [frameworks/source/](../frameworks/source/)                                                         | platform window and input interface         |
| `RHIContext`      | [libraries/include/rhi/RHI.h](../libraries/include/rhi/RHI.h)                                       | per-device render context (Vulkan or Metal) |
| `TaskManager`     | [libraries/include/core/task/](../libraries/include/core/task/)                                     | thread pool and cross-thread tasks          |
| `ConfigManager`   | [libraries/include/core/ConfigManager.h](../libraries/include/core/ConfigManager.h)                 | config value registry (see Run.md)          |
| `Scene`           | [libraries/include/scene/Scene.h](../libraries/include/scene/Scene.h)                               | scene graph root; owns all components       |
| `MaterialManager` | [libraries/include/scene/material/](../libraries/include/scene/material/)                           | material lifecycle and lookup               |
| `Renderer`        | [libraries/include/renderer/renderer/](../libraries/include/renderer/renderer/)                     | base of the pipeline renderers              |
| `SessionManager`  | [libraries/include/application/SessionManager.h](../libraries/include/application/SessionManager.h) | save and load session state                 |
| `InputManager`    | [libraries/include/application/InputManager.h](../libraries/include/application/InputManager.h)     | input pipeline (see Input.md)               |

## Shared Geometry

Primitives that share a `Mesh` share its GPU geometry: their render proxies hold one [MeshRenderResource](../libraries/include/renderer/resource/MeshRenderResource.h) with the vertex, index and vertex attribute buffers, the BLAS of the gpu pipeline and the BVH of the cpu path tracer, all in object space. The render thread caches one per mesh and ray tracing mode while a proxy holds it, and the last proxy releases it through deferred deletion. Everything per instance stays on the proxy: the model uniform buffer, transform, material and primitive index. The gpu pipeline writes each instance's transform into its TLAS instance, and the cpu path tracer transforms rays into object space, so moving a primitive refits the TLAS and never touches the shared geometry. A loader that reuses one `Mesh` for many nodes therefore uploads and builds it once.

## Shader Bindings

A shader's C++ class declares its resources in a `ResourceTable` (`USE_SHADER_RESOURCE`, [RHIShader.h](../libraries/include/rhi/RHIShader.h)), whose typed members bind resources to it. Where each resource lives comes from the binding manifest the [shader compiler](ShaderCompiler.md) writes next to each compiled variant, which lists only the resources the entry point uses. Compiling a pipeline matches the two by name:

* A declared resource the manifest lists is active at the manifest's location; Vulkan builds its descriptor set layouts from these locations, gaps in binding numbers and empty sets included, and Metal binds at them.
* A declared resource the manifest lacks, because the compiler removed it or the variant never declares it, is inactive: binding to it does nothing. One table therefore serves every variant of a shader.
* A manifest resource the table does not declare, a kind the C++ type cannot take, or an array declared as a single resource or the reverse aborts. A `Texture2D` the shader reads as an input attachment becomes an `InputAttachment` binding.
* Stages of one pipeline that use the same Vulkan set and binding must declare the same name and type there, and bind the same resource to it.
* Binding a resource before its pipeline compiles aborts.

## Threading

The main thread owns the scene graph (`Scene`, `SceneNode`, components, materials) and the render thread owns the render proxies behind it (`SceneRenderProxy`, with one proxy per renderable component and per material). The main thread creates a proxy from a snapshot of its component's or material's state and hands it over in a render task (`TaskManager::RunInRenderThread`); from then on only the render thread touches it, and the main thread keeps its pointer as a handle to put in later render tasks. A render task carries proxy pointers and values, never a component, node, material or `Scene`, so the scene graph changes and dies without waiting for the render thread. These rules keep it that way:

* **Frame batches**: render tasks queued during a main thread frame reach the render thread as one batch when the frame ends (`RenderFramework::PushRenderTasks`), in queue order. The render thread runs a batch, then renders its frame; at most one batch waits (`MaxBufferedTaskFrames`), so the main thread runs at most two frames ahead. Without a render thread of its own (`render_thread false`, a cook process, shutdown) a render task runs where it is queued. Queue order makes a handle safe: the task that adds a proxy runs before any task that names it, and the task that removes it runs after them.
* **Proxies as values**: attaching a component creates its proxy (`RenderableComponent::RecreateRenderProxy`), detaching it queues the removal (`DestroyRenderProxy`), and a change that needs a new proxy, such as a material switch or a cooked sky map, replaces it, which keeps its camera, light or sky role. Each scene that uses a material holds a proxy of it, holding a copy of its `MaterialResource`, which comes with the material's first registration in that scene (`Scene::RegisterMaterial`) and goes with its last, so scenes may share a material. A primitive proxy owns a copy of its node's name. The render thread destroys a removed proxy through deferred deletion, once the GPU finished the frames that used it.
* **Coalesced updates**: a transform or attribute change (directional light color, camera attributes, sky color) marks its component dirty in the scene, and a parameter change of a material (base color, emissive color, metallic, roughness, eta) marks the material dirty in every scene that uses it; textures and the material type never change. `Scene::ProcessChange` collects every dirty component and material once per frame and queues one render task with the values changed since its proxy got them, so a component moved or edited many times in a frame updates its proxy once, and a world transform equal to the one sent last is not sent again. The scene render proxy lists the materials updated in a frame next to the new ones: the raster pipelines copy their parameters into the uniform buffer the mesh passes bind, ordered after the frames in flight, the gpu path tracer writes them into its bindless material buffer and rebuilds its emissive triangles when an emission changed, the cpu path tracer reads the proxy, and both path tracers restart their accumulation.
* **Few waits**: `TaskManager::FlushRenderThread` hands the render thread the tasks queued so far as a batch of their own and blocks until they ran. `Scene::~Scene` calls it, because the removal tasks of its components capture the scene render proxy it destroys. A pipeline switch recreates every proxy under a new scene render proxy, so `AppFramework::MainLoop` queues the recreation and waits: `Scene::RecreateRenderProxy` then runs the main thread's proxy management on the render thread, where the tasks it queues run at once. `RenderFramework::StopRenderThread` hands over the remaining tasks with the stop; the render thread runs every batch without rendering, then destroys the renderer, while the scene render proxy and the RHI outlive it. Removing nodes and `Scene::Cleanup` do not wait. Only the main thread waits: the render thread waits on the main thread for nothing but its next batch.
* **Windowed Metal drawables**: the main thread acquires a drawable at the start of each frame (`AppleViewController`), which also bounds the frames in flight, and the render thread takes them in order (`MetalView`). A render frame that finds no drawable is skipped rather than waited for, since a main thread frame that flushes hands over two batches but acquires one drawable.
* **Detached trees are inert**: a component has a render proxy and scene registrations only while attached, and a setter on a detached component only changes the component, whose proxy snapshots it when it attaches. Loaders build their trees detached on their own thread, without touching the scene or the render thread, so dropping a tree that never attached has no effect. A camera becomes the main camera when it attaches.
* **Load generations**: `Scene::Cleanup` retires the scene's generation, which a `SceneAsyncTask` reports through `IsActive` even after the `Scene` is destroyed. `SceneManager::LoadScene` attaches what it loaded only while the generation it started in is active; a superseded load reports failure and drops its tree.
