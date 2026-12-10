# Shader Compiler

`sparkle_shader_compiler` ([tools/shader_compiler/](../tools/shader_compiler/)) compiles one shader per invocation: a Slang source to SPIR-V for Vulkan or to MSL for Metal, or a SPIR-V module to MSL, and writes a [binding manifest](#binding-manifest) of the resources the compiled code uses. It links Slang and SPIRV-Cross in-process and owns the shader format policy (targets, profiles, Metal options), so a caller passes only the source, the output and the shader's own options. It depends on neither the engine nor CMake, so any build step can run it.

## Command Line

```text
sparkle_shader_compiler <source> --format <spirv|msl> --output <file> [--depfile <file>] [--platform <macos|ios>] [slang options...]
```

| argument        | meaning                                                                                                              |
| --------------- | -------------------------------------------------------------------------------------------------------------------- |
| `<source>`      | a Slang shader named `<name>.vs.slang`, `<name>.ps.slang` or `<name>.cs.slang`, or a SPIR-V module (`*.spv`)         |
| `--format`      | `spirv` or `msl`                                                                                                     |
| `--output`      | the file to write, and its binding manifest `<file>.json`, creating their directory; a failed compile writes neither |
| `--depfile`     | a Make-style depfile to write after a successful compile (see [Dependencies](#dependencies))                         |
| `--platform`    | the Metal platform of the SPIR-V route: `macos` (default) or `ios`                                                   |
| everything else | slangc options, forwarded in order (`-D NAME=1`, `-I dir`, `-O0`, `-g`, `-capability ...`)                           |

* The stage comes from the file name (`vs` vertex, `ps` fragment, `cs` compute) and the entry point is `shader_main`.
* Matrices are column-major, as `slangc` lays them out (the Slang API defaults to row-major); `-matrix-layout-row-major` overrides it.
* Diagnostics go to stderr as Slang reports them (`file(line): error ...`), warnings included. Slang's option parser reports nothing through its API, so a rejected slang option fails with the list of options, and `slangc` with the same options names the problem.
* The exit code is 0 on success, 1 for a failed compile and 2 for a usage error.

## Formats and Routes

| source | `--format` | compiles with                                                                                                  |
| ------ | ---------- | -------------------------------------------------------------------------------------------------------------- |
| Slang  | `spirv`    | Slang, target `spirv`, profile `spirv_1_3`                                                                     |
| Slang  | `msl`      | Slang, target `metal`                                                                                          |
| SPIR-V | `msl`      | SPIRV-Cross: MSL 3.0, vertex y-flip, argument buffer tier 2, native texture buffers, iOS with `--platform ios` |

* The build sends `ray_trace/` shaders to Metal through SPIR-V, because Slang cannot emit valid MSL for multiple unsized bindless arrays ([TODO](TODO.md#cook)); every other shader compiles from Slang to MSL directly. A ray tracing shader error on Metal can therefore come from either step.
* Slang's MSL is the same for macOS and iOS, so `--platform` only applies to the SPIR-V route and is a usage error with `--format spirv`. Slang options are a usage error with a SPIR-V source.
* The SPIR-V route links SPIRV-Cross from the Vulkan SDK and exists only on macOS hosts, the only hosts that build Metal targets. Elsewhere a SPIR-V source is a usage error.

## Binding Manifest

Every compile writes `<output>.json` next to its output, e.g. `screen/tone_mapping.ps.slang.PIXEL_LOCAL.spv.json`: the entry point and every resource the compiled code uses, with where the target binds it. The runtime builds its descriptor set layouts and Metal binding tables from the manifest, and checks the C++ resource tables against it by name, so a shader binds exactly what its compiled code reads.

```json
{
  "version": 1,
  "entry_point": "main",
  "resources": [
    {"name": "ubo", "kind": "constant_buffer", "set": 1, "binding": 0, "count": 1},
    {"name": "screenTexture", "kind": "input_attachment", "set": 1, "binding": 1, "count": 1}
  ]
}
```

| field         | meaning                                                                                                                                |
| ------------- | -------------------------------------------------------------------------------------------------------------------------------------- |
| `version`     | the schema version, 1                                                                                                                  |
| `entry_point` | the entry function as the compiled code names it: `main` in Slang's SPIR-V, `shader_main` in Slang's MSL, `main0` in SPIRV-Cross's MSL |
| `resources`   | sorted by `set`, then `binding`, then kind and name                                                                                    |
| `name`        | the variable as declared: `cbuffer ubo { ... }` is `ubo`, `Texture2D textures[]` is `textures`                                         |
| `kind`        | the resource kind, below                                                                                                               |
| `set`         | the descriptor set for SPIR-V; 0 for MSL, which has no sets                                                                            |
| `binding`     | the binding number for SPIR-V; for MSL, the index in the kind's argument table                                                         |
| `count`       | 1, or 0 for an unsized (bindless) array                                                                                                |

| kind                     | source types                                                  | MSL `binding`                                                                 |
| ------------------------ | ------------------------------------------------------------- | ----------------------------------------------------------------------------- |
| `constant_buffer`        | `cbuffer`, `ConstantBuffer<T>`                                | `[[buffer(n)]]`                                                               |
| `storage_buffer`         | `StructuredBuffer`, `RWStructuredBuffer`, `ByteAddressBuffer` | `[[buffer(n)]]`                                                               |
| `texture`                | `Texture2D`, `TextureCube`, `Texture2DArray`, ...             | `[[texture(n)]]`                                                              |
| `storage_texture`        | `RWTexture2D`, `RWTexture2DArray`, ...                        | `[[texture(n)]]`                                                              |
| `sampler`                | `SamplerState`                                                | `[[sampler(n)]]`                                                              |
| `acceleration_structure` | `RaytracingAccelerationStructure`                             | `[[buffer(n)]]`                                                               |
| `input_attachment`       | `SubpassInput`                                                | `[[color(n)]]`, from `[[vk::input_attachment_index(n)]]`, which binds nothing |

* Only used resources appear. A declared resource that the code never reads, or that the optimizer removes, is absent, so one source lists different resources per variant and target, and a set can have gaps. Slang reports usage through its entry point metadata, SPIRV-Cross through the entry point's active interface variables.
* Slang tracks the usage of an unsized array as an open range, so in a SPIR-V manifest a used unsized array also lists every resource at a later binding of its descriptor set, used or not.
* SPIRV-Cross passes an unsized array as a buffer of descriptors (`spvDescriptorSet<set>Binding<binding>`), so its MSL `binding` is a `[[buffer(n)]]` index whatever its kind.
* The compile fails on what the manifest cannot describe: a sized resource array, a struct holding resources, a uniform outside a `cbuffer`, a resource type without a kind (texel buffers, `ParameterBlock`, combined texture samplers), and an unsized array on the Slang to MSL route.

## Build Integration

The engine's build runs the compiler once per shader and variant ([shaders/CMakeLists.txt](../shaders/CMakeLists.txt)), writing `<source>[.<DEFINE>].spv` and `.metal` with their binding manifests to the packed `shaders/` directory, which every package ships whole. It adds the options every shader shares (`ENABLE_METAL`, `-g -O0` with `build.py --shader_debug`, the `shaders/include` directory), the variant's define, and the options of the shader's directory, such as the FidelityFX include paths of `fsr/`. Each compile prints its full command line, so a failing shader can be rerun by hand from the build log, e.g. with the glfw build:

```shell
build_system/glfw/output/shader_compiler/bin/sparkle_shader_compiler shaders/screen/tone_mapping.ps.slang --format spirv --output tone_mapping.ps.slang.spv -I shaders/include
```

### Host Tool

The compiler runs on the build host, while android and ios cross-compile the engine, so it is not a target of the engine's CMake project. [cmake/ShaderCompiler.cmake](../cmake/ShaderCompiler.cmake) builds it as a nested CMake project in `<build dir>/shader_compiler`, with the executable in its `bin/`:

* Every configure of the engine configures it too, so its `compile_commands.json` is ready for clangd and clang-tidy before anything is built. The `shader-compiler` target builds it on every build, which relinks it only when its sources or Slang changed.
* It links the Slang release the build uses: the root above the `bin/` directory of the `slangc` in the `SLANGC` environment variable, which `build.py` sets to the [pinned release](Build.md#pinned-tools) in `build_cache`, or else of the `slangc` on `PATH`. A Slang upgrade reconfigures and relinks it.
* On macOS hosts it targets the macOS SDK and the host's macOS version explicitly, which overrides the `SDKROOT` and per-platform deployment targets that Xcode script phases export: those would otherwise retarget it to iOS or make clang refuse to compile.

Its toolchain follows the engine's build when that targets the host, and is the host's default otherwise:

| engine build                                                       | compiler build                                                                              |
| ------------------------------------------------------------------ | ------------------------------------------------------------------------------------------- |
| Ninja or make targeting the host (glfw, `--clangd` of macos)       | the same generator and the engine's compiler: clang, Apple clang, or clang-cl inside vcvars |
| Visual Studio (glfw `--generate_only` on Windows)                  | the same generator, platform and toolset                                                    |
| Xcode (macos, ios) or cross-compiling (android, `--clangd` of ios) | make with the host's default compiler, or the newest Visual Studio on Windows hosts         |

### Dependencies

Each Slang compile writes a depfile listing the source and every file Slang loaded for it (Slang modules, headers, FidelityFX HLSL), and CMake hands it to the build tool, so editing an include recompiles exactly the shaders that use it. The depfiles live in `<build dir>/shaders/depfiles/`, outside the packed directory, which the package copies as is. Every shader also depends on the compiler executable, so a relinked compiler recompiles them all.
