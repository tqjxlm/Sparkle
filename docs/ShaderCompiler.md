# Shader Compiler

`sparkle_shader_compiler` ([tools/shader_compiler/](../tools/shader_compiler/)) compiles one shader per invocation: a Slang source to SPIR-V for Vulkan or to MSL for Metal, or a SPIR-V module to MSL. It links Slang and SPIRV-Cross in-process and owns the shader format policy (targets, profiles, Metal options), so a caller passes only the source, the output and the shader's own options. It depends on neither the engine nor CMake, so any build step can run it.

## Command Line

```text
sparkle_shader_compiler <source> --format <spirv|msl> --output <file> [--depfile <file>] [--platform <macos|ios>] [slang options...]
```

| argument        | meaning                                                                                                        |
| --------------- | -------------------------------------------------------------------------------------------------------------- |
| `<source>`      | a Slang shader named `<name>.vs.slang`, `<name>.ps.slang` or `<name>.cs.slang`, or a SPIR-V module (`*.spv`)   |
| `--format`      | `spirv` or `msl`                                                                                               |
| `--output`      | the file to write, creating its directory; a failed compile writes nothing                                     |
| `--depfile`     | a Make-style depfile to write after a successful compile (see [Dependencies](#dependencies))                   |
| `--platform`    | the Metal platform of the SPIR-V route: `macos` (default) or `ios`                                             |
| everything else | slangc options, forwarded in order (`-D NAME=1`, `-I dir`, `-O0`, `-g`, `-capability ...`, `-preserve-params`) |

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

## Build Integration

The engine's build runs the compiler once per shader and variant ([shaders/CMakeLists.txt](../shaders/CMakeLists.txt)), writing `<source>[.<DEFINE>].spv` and `.metal` to the packed `shaders/` directory. It adds the options every shader shares (`ENABLE_METAL`, `-g -O0` with `build.py --shader_debug`, the `shaders/include` directory), the variant's define, and the options of the shader's directory, such as the FidelityFX include paths of `fsr/`. Each compile prints its full command line, so a failing shader can be rerun by hand from the build log, e.g. with the glfw build:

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
