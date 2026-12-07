# sparkle_shader_compiler (tools/shader_compiler, see docs/ShaderCompiler.md) runs on the build host, while android and
# ios cross-compile this project, so it is a nested CMake project configured here and built for the host.
# defines SHADER_COMPILER, the executable, and the shader-compiler target that builds it.

# the Slang release the tool links: the root that holds bin/slangc
if(DEFINED ENV{SLANGC})
    file(TO_CMAKE_PATH "$ENV{SLANGC}" SLANGC)
else()
    find_program(SLANGC slangc HINTS /usr/bin /usr/local/bin)
endif()
if(NOT SLANGC)
    message(FATAL_ERROR "slangc not found: set SLANGC or add slangc to PATH")
endif()
cmake_path(GET SLANGC PARENT_PATH SLANG_BIN_DIRECTORY)
cmake_path(GET SLANG_BIN_DIRECTORY PARENT_PATH SLANG_ROOT)

set(SHADER_COMPILER_SOURCE_DIR ${CMAKE_SOURCE_DIR}/tools/shader_compiler)
set(SHADER_COMPILER_BINARY_DIR ${CMAKE_BINARY_DIR}/shader_compiler)
if(CMAKE_HOST_WIN32)
    set(SHADER_COMPILER ${SHADER_COMPILER_BINARY_DIR}/bin/sparkle_shader_compiler.exe)
else()
    set(SHADER_COMPILER ${SHADER_COMPILER_BINARY_DIR}/bin/sparkle_shader_compiler)
endif()

# a host build reuses this project's generator and compiler. a cross-compiling or Xcode build's compiler targets the
# device, so the tool builds with the host's default toolchain instead: Visual Studio on windows, make elsewhere
if(CMAKE_GENERATOR MATCHES "^Visual Studio")
    set(SHADER_COMPILER_GENERATOR_ARGS -G ${CMAKE_GENERATOR})
    if(CMAKE_GENERATOR_PLATFORM)
        list(APPEND SHADER_COMPILER_GENERATOR_ARGS -A ${CMAKE_GENERATOR_PLATFORM})
    endif()
    if(CMAKE_GENERATOR_TOOLSET)
        list(APPEND SHADER_COMPILER_GENERATOR_ARGS -T ${CMAKE_GENERATOR_TOOLSET})
    endif()
elseif(CMAKE_GENERATOR MATCHES "Ninja|Makefiles" AND NOT CMAKE_CROSSCOMPILING)
    set(SHADER_COMPILER_GENERATOR_ARGS
        -G ${CMAKE_GENERATOR}
        -DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}
        -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER})
elseif(NOT CMAKE_HOST_WIN32)
    set(SHADER_COMPILER_GENERATOR_ARGS -G "Unix Makefiles")
endif()

# xcode script phases, which also rerun this configure, export SDKROOT and a deployment target per Apple platform,
# which retarget clang to the device or make it refuse to compile. an explicit sysroot and macOS deployment target
# override all of them; the tool runs only on this host, so it targets the host's own macOS version
if(CMAKE_HOST_APPLE)
    execute_process(COMMAND sw_vers -productVersion
        OUTPUT_VARIABLE HOST_MACOS_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    list(APPEND SHADER_COMPILER_GENERATOR_ARGS -DCMAKE_OSX_SYSROOT=macosx -DCMAKE_OSX_DEPLOYMENT_TARGET=${HOST_MACOS_VERSION})
endif()

# an IDE that reconfigures without the environment keeps the SDK the tool was configured with
if(DEFINED ENV{VULKAN_SDK})
    set(SHADER_COMPILER_VULKAN_SDK_ARGS -DVULKAN_SDK=$ENV{VULKAN_SDK})
endif()

# configured on every configure of this project (cheap when up to date), so a fresh tree is ready for clangd and
# clang-tidy before anything is built
execute_process(
    COMMAND ${CMAKE_COMMAND}
        -S ${SHADER_COMPILER_SOURCE_DIR}
        -B ${SHADER_COMPILER_BINARY_DIR}
        ${SHADER_COMPILER_GENERATOR_ARGS}
        -DCMAKE_BUILD_TYPE=Release
        -DSLANG_ROOT=${SLANG_ROOT}
        ${SHADER_COMPILER_VULKAN_SDK_ARGS}
    OUTPUT_QUIET
    RESULT_VARIABLE SHADER_COMPILER_CONFIGURE_RESULT)
if(SHADER_COMPILER_CONFIGURE_RESULT)
    message(FATAL_ERROR "Failed to configure the shader compiler in ${SHADER_COMPILER_BINARY_DIR}")
endif()

# runs on every build and relinks only when the tool's sources or Slang changed. the shader commands depend on the
# executable file, so only a relinked tool recompiles them
add_custom_target(shader-compiler
    COMMAND ${CMAKE_COMMAND} --build ${SHADER_COMPILER_BINARY_DIR} --config Release
    BYPRODUCTS ${SHADER_COMPILER}
    COMMENT "Building the shader compiler (host tool)"
    VERBATIM
)
