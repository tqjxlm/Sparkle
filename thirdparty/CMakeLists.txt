include(FetchContent)

function(suppress_warnings TARGET_NAME)
    if(TARGET ${TARGET_NAME})
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            target_compile_options(${TARGET_NAME} PRIVATE -w)
        elseif(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
            target_compile_options(${TARGET_NAME} PRIVATE /W0)
        endif()
    endif()
endfunction()

# push compile options
set(OLD_CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
set(OLD_CMAKE_C_FLAGS "${CMAKE_C_FLAGS}")

# we do not want to see warnings from third party libraries
if(MSVC)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /MP /Zc:preprocessor /W0")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} /MP /W0")
else()
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -w")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -w")
endif()

# ------------------ built-in dependencies ------------------

FILE(GLOB THIRD_PARTY_SOURCES
    imgui/*.cpp
    imgui/misc/cpp/imgui_stdlib.cpp
    spirv_reflect/spirv_reflect.cpp
    hash-library/src/*.cpp
    bc7enc_rdo/bc7enc.cpp
    bc7enc_rdo/bc7decomp.cpp
    ConvectionKernels/ConvectionKernels_*.cpp
)

# pre-defining the config include guard keeps CVTT on its scalar path everywhere: the
# SSE2 path encodes BC6H at ~3.4x the error of scalar at every quality setting
FILE(GLOB CVTT_SOURCES ConvectionKernels/ConvectionKernels_*.cpp)
set_source_files_properties(${CVTT_SOURCES} PROPERTIES COMPILE_DEFINITIONS __CVTT_CONFIG_H__)

if (GLFW)
    FILE(GLOB IMGUI_SOURCES
        imgui/backends/imgui_impl_vulkan.cpp
        imgui/backends/imgui_impl_vulkan.h
        imgui/backends/imgui_impl_glfw.cpp
        imgui/backends/imgui_impl_glfw.h
    )
elseif (MACOS)
    FILE(GLOB IMGUI_SOURCES
        imgui/backends/imgui_impl_metal.mm
        imgui/backends/imgui_impl_metal.h
        #macos feeds imgui through InputManager and needs no platform backend
    )
elseif (IOS)
    FILE(GLOB IMGUI_SOURCES
        imgui/backends/imgui_impl_metal.mm
        imgui/backends/imgui_impl_metal.h
        #ios platform support is located at platforms/source/iOS
    )
elseif (ANDROID)
    FILE(GLOB IMGUI_SOURCES
        imgui/backends/imgui_impl_vulkan.cpp
        imgui/backends/imgui_impl_vulkan.h
        imgui/backends/imgui_impl_android.cpp
        imgui/backends/imgui_impl_android.h
    )
endif()

set(THIRD_PARTY_SOURCES ${THIRD_PARTY_SOURCES} ${IMGUI_SOURCES})
add_library(sparkle_thirdparty STATIC ${THIRD_PARTY_SOURCES})

# ------------------ ispc_texcomp ------------------

# the BC6H encoder of the cook. build.py provides ispc for the frameworks whose binary can
# cook (glfw, macos); device frameworks build without it and fall back to CVTT, which they
# only ever run in the texture_compression test
if(DEFINED ENV{ISPC})
    set(ISPC $ENV{ISPC})

    set(ISPC_TEXCOMP_DIR ${CMAKE_CURRENT_SOURCE_DIR}/ISPCTextureCompressor/ispc_texcomp)
    set(ISPC_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/ispc_texcomp)

    # ispc names its outputs after the object we ask for, which the host linker must accept
    set(ISPC_OBJECT ${ISPC_GENERATED_DIR}/kernel_ispc${CMAKE_C_OUTPUT_EXTENSION})

    if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64|ARM64")
        set(ISPC_ARCH aarch64)
        set(ISPC_TARGETS neon-i32x4)
        set(ISPC_TARGET_OBJECTS ${ISPC_OBJECT})
    else()
        # one object per ISA plus a dispatch object, so a cook host uses AVX when it has it
        set(ISPC_ARCH x86-64)
        set(ISPC_TARGETS sse2,avx)
        set(ISPC_TARGET_OBJECTS ${ISPC_OBJECT}
            ${ISPC_GENERATED_DIR}/kernel_ispc_sse2${CMAKE_C_OUTPUT_EXTENSION}
            ${ISPC_GENERATED_DIR}/kernel_ispc_avx${CMAKE_C_OUTPUT_EXTENSION})
    endif()

    # position independence is the default on windows and not a flag ispc takes there
    if(NOT WIN32)
        set(ISPC_PIC_FLAG --pic)
    endif()

    file(MAKE_DIRECTORY ${ISPC_GENERATED_DIR})

    add_custom_command(
        OUTPUT ${ISPC_TARGET_OBJECTS} ${ISPC_GENERATED_DIR}/kernel_ispc.h
        COMMAND ${ISPC} ${ISPC_TEXCOMP_DIR}/kernel.ispc
            -o ${ISPC_OBJECT}
            -h ${ISPC_GENERATED_DIR}/kernel_ispc.h
            -O2 --arch=${ISPC_ARCH} --target=${ISPC_TARGETS} --opt=fast-math ${ISPC_PIC_FLAG}
        DEPENDS ${ISPC_TEXCOMP_DIR}/kernel.ispc ${ISPC}
        COMMENT "Compiling ispc_texcomp kernels for ${ISPC_ARCH} (${ISPC_TARGETS})"
        VERBATIM)

    set_source_files_properties(${ISPC_TARGET_OBJECTS} PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)

    target_sources(sparkle_thirdparty PRIVATE
        ${ISPC_TEXCOMP_DIR}/ispc_texcomp.cpp ${ISPC_TARGET_OBJECTS})
    target_include_directories(sparkle_thirdparty SYSTEM PUBLIC ${ISPC_TEXCOMP_DIR} ${ISPC_GENERATED_DIR})
    target_compile_definitions(sparkle_thirdparty PUBLIC SPARKLE_ISPC_TEXCOMP=1)
else()
    target_compile_definitions(sparkle_thirdparty PUBLIC SPARKLE_ISPC_TEXCOMP=0)
endif()

# ------------------ lightusd ------------------

# only the core library and tydra are linked: no CLI, no OBJ/FBX import, no allocator override
set(LIGHTUSD_BUILD_LUSDCAT OFF CACHE BOOL "Build the lusdcat CLI" FORCE)
set(LIGHTUSD_WITH_USDOBJ OFF CACHE BOOL "Import OBJ layers using the C11 loader" FORCE)
set(LIGHTUSD_WITH_ALLOCATOR OFF CACHE BOOL "Link an allocator into the core CLI tools" FORCE)

# clang-cl keeps _HAS_EXCEPTIONS on under /EHs-c-, so lightusd's bundled nonstd::expected still compiles
# its throw paths and fails; build lightusd with exceptions there, as sparkle is
if(MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(LIGHTUSD_CXX_EXCEPTIONS ON CACHE BOOL "Build lightusd with C++ exceptions" FORCE)
endif()
add_subdirectory(lightusd lightusd EXCLUDE_FROM_ALL)
# lightusd's simd text scanner dispatches avx2 with __builtin_cpu_supports, which needs compiler-rt, and clang-cl
# does not link it; use the scanner's scalar path there (identical output)
if(MSVC AND CMAKE_C_COMPILER_ID STREQUAL "Clang")
    target_compile_definitions(lightusd_core_c PRIVATE LIGHTUSD_DISABLE_SIMD)
endif()
# sparkle's Image.cpp already defines the stb_image_write symbols; keep lightusd's bundled copy internal
target_compile_definitions(lightusd_preview_images PRIVATE STB_IMAGE_WRITE_STATIC)
suppress_warnings(lightusd_core)
suppress_warnings(lightusd_core_c)
suppress_warnings(tydra)

target_include_directories(sparkle_thirdparty SYSTEM PUBLIC "lightusd/src")

# lightusd headers must see the public definitions the libraries are built with
target_compile_definitions(sparkle_thirdparty PUBLIC
    $<TARGET_PROPERTY:lightusd_core,INTERFACE_COMPILE_DEFINITIONS>
    $<TARGET_PROPERTY:tydra,INTERFACE_COMPILE_DEFINITIONS>)

target_link_libraries(sparkle_thirdparty PRIVATE lightusd_core tydra)

# ------------------ vulkan ------------------

if (ENABLE_VULKAN)
    target_compile_definitions(sparkle_thirdparty PUBLIC VULKAN_USE_VOLK=1 IMGUI_IMPL_VULKAN_NO_PROTOTYPES)

    # the only vulkan headers of every platform; they precede the android ndk sysroot's older ones
    target_include_directories(sparkle_thirdparty SYSTEM PUBLIC Vulkan-Headers/include)

    if (ANDROID)
        target_link_libraries(sparkle_thirdparty PRIVATE
            game-activity::game-activity_static
            android
            log
        )

    elseif(GLFW)
        target_link_libraries(sparkle_thirdparty PRIVATE glfw)
    endif()
endif()

# ------------------ mimalloc ------------------

set(MI_BUILD_SHARED OFF)
set(MI_BUILD_OBJECT ON)
set(MI_BUILD_STATIC OFF)
set(MI_BUILD_TESTS OFF)
set(MI_OVERRIDE ON)
if (ANDROID)
    set(MI_TLS_MODEL LOCAL_DYNAMIC CACHE STRING "" FORCE)
endif()
# Apple's pthread TLS model deletes its keys in mi_process_done, so a static destructor that allocates
# afterwards re-initializes the main thread; the guard reuses the theap the thread already owns, where
# debug builds would assert on it
if (APPLE)
    set(MI_TLS_RECURSE_GUARD ON)
endif()
add_subdirectory(mimalloc)

# mimalloc's copy of the object file depends on mimalloc-static, which MI_BUILD_STATIC=OFF leaves
# undefined; sparkle links mimalloc-obj directly and never needs the copy
set_target_properties(mimalloc-obj-target PROPERTIES EXCLUDE_FROM_ALL ON)
suppress_warnings(mimalloc-obj)

target_link_libraries(sparkle_thirdparty PUBLIC mimalloc-obj)

# ------------------ debugger ------------------

# archive download instead of a git clone: much faster and one less failure point during configure
FetchContent_Declare(
    cpptrace
    DOWNLOAD_EXTRACT_TIMESTAMP 1
    DOWNLOAD_NO_PROGRESS 1
    URL https://github.com/jeremy-rifkin/cpptrace/archive/refs/tags/v1.0.4.zip
)

# Check if compiler supports C++20 modules
# Note: clang-cl doesn't fully support CMake's module dependency scanning yet
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "19.28")
    # MSVC 16.8+ supports modules
    set(CPPTRACE_DISABLE_CXX_20_MODULES OFF CACHE BOOL "Disable C++20 modules in cpptrace" FORCE)
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND NOT CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "16.0")
    # Regular Clang 16+ has reasonable module support (exclude clang-cl for now)
    set(CPPTRACE_DISABLE_CXX_20_MODULES OFF CACHE BOOL "Disable C++20 modules in cpptrace" FORCE)
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "11.0")
    # GCC 11+ has experimental module support
    set(CPPTRACE_DISABLE_CXX_20_MODULES OFF CACHE BOOL "Disable C++20 modules in cpptrace" FORCE)
else()
    # Disable C++20 modules for compatibility with current compiler/CMake setup
    set(CPPTRACE_DISABLE_CXX_20_MODULES ON CACHE BOOL "Disable C++20 modules in cpptrace" FORCE)
endif()

FetchContent_MakeAvailable(cpptrace)

suppress_warnings(cpptrace-lib)
suppress_warnings(dwarf)

target_link_libraries(sparkle_thirdparty PUBLIC $<$<CONFIG:Debug>:cpptrace::cpptrace>)

# ------------------ profiler ------------------

if (ENABLE_PROFILER)
    set(TRACY_ENABLE ON)
    set(TRACY_ON_DEMAND ON)
    add_subdirectory(tracy)

    suppress_warnings(TracyClient)

    target_link_libraries(sparkle_thirdparty PUBLIC Tracy::TracyClient)

    target_compile_definitions(sparkle PRIVATE ENABLE_PROFILER=1)
else()
    target_compile_definitions(sparkle PRIVATE ENABLE_PROFILER=0)
endif()

# ------------------ astcenc (ASTC texture encoder/decoder) ------------------

# one explicit SIMD backend per target arch. never ISA_NATIVE: released binaries must not
# carry -march=native. UNIVERSAL_BUILD (Darwin default) builds every ISA; force single-arch.
set(ASTCENC_CLI OFF CACHE BOOL "" FORCE)
set(ASTCENC_UNIVERSAL_BUILD OFF CACHE BOOL "" FORCE)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64|ARM64")
    set(ASTCENC_ISA_NEON ON CACHE BOOL "" FORCE)
    set(SPARKLE_ASTCENC_TARGET astcenc-neon-static)
else()
    set(ASTCENC_ISA_SSE41 ON CACHE BOOL "" FORCE)
    set(SPARKLE_ASTCENC_TARGET astcenc-sse4.1-static)
endif()
add_subdirectory(astc-encoder)
suppress_warnings(${SPARKLE_ASTCENC_TARGET})
target_link_libraries(sparkle_thirdparty PUBLIC ${SPARKLE_ASTCENC_TARGET})

# ------------------ NRD (NVIDIA Real-time Denoiser) ------------------

# Real-time GI denoiser. Native-API path: its SPIR-V shaders are cross-compiled to Metal by our shader
# pipeline; NRI (D3D/VK-only, unusable on Metal) stays off. Static lib so there is no dylib to bundle.
# DXC (HLSL->SPIR-V) comes from the Vulkan SDK already in our build deps. See docs/Denoiser.md.
set(NRD_STATIC_LIBRARY ON CACHE BOOL "" FORCE)
set(NRD_NRI OFF CACHE BOOL "" FORCE)
# R10G10B10A2_UNORM (NRD's default): halves the bandwidth of the most-sampled ReBLUR texture vs
# RGBA16_SNORM; the oct encode/decode is replicated in shaders/include/nrd.h.slang. Set "4"
# (RGBA16_SNORM, raw float4 writes, no packing) to rule the packing out when debugging
# normal-related artifacts.
set(NRD_NORMAL_ENCODING "2" CACHE STRING "" FORCE)
set(NRD_EMBEDS_DXIL_SHADERS OFF CACHE BOOL "" FORCE)
set(NRD_EMBEDS_DXBC_SHADERS OFF CACHE BOOL "" FORCE)
set(NRD_EMBEDS_SPIRV_SHADERS ON CACHE BOOL "" FORCE)
if(DEFINED ENV{VULKAN_SDK})
    if(WIN32)
        set(SHADERMAKE_DXC_VK_PATH "$ENV{VULKAN_SDK}/Bin/dxc.exe" CACHE FILEPATH "" FORCE)
    else()
        set(SHADERMAKE_DXC_VK_PATH "$ENV{VULKAN_SDK}/bin/dxc" CACHE FILEPATH "" FORCE)
    endif()
endif()

if(IOS)
    # the ShaderMake executable runs on the build host during the shader cook. it must not be
    # built by the iOS project in any form: an iOS binary cannot run on the host, and the Xcode
    # generator demands code signing for executable targets (both in-project and via
    # ExternalProject). provide everything NRD expects up front so ShaderMake's own CMake never
    # runs: the ShaderMake target (cook dependency), the ShaderMakeBlob library, and
    # SHADERMAKE_PATH pointing at a host binary built at configure time.
    include(FetchContent)
    FetchContent_Populate(
        shadermake
        DOWNLOAD_EXTRACT_TIMESTAMP 1
        DOWNLOAD_NO_PROGRESS 1
        URL https://github.com/NVIDIA-RTX/ShaderMake/archive/3f01623a76b092ac127d2debd79a672f55d77665.zip
    )

    set(SHADERMAKE_HOST_BUILD_DIR ${CMAKE_BINARY_DIR}/shadermake_host)
    set(SHADERMAKE_HOST_BINARY ${SHADERMAKE_HOST_BUILD_DIR}/ShaderMake)
    if(NOT EXISTS ${SHADERMAKE_HOST_BINARY})
        message(STATUS "Building ShaderMake for the build host")
        execute_process(
            COMMAND ${CMAKE_COMMAND} -S ${shadermake_SOURCE_DIR}/ShaderMake -B ${SHADERMAKE_HOST_BUILD_DIR}
                    -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release
            RESULT_VARIABLE SHADERMAKE_HOST_CONFIGURE_RESULT)
        if(SHADERMAKE_HOST_CONFIGURE_RESULT)
            message(FATAL_ERROR "Failed to configure host ShaderMake")
        endif()
        execute_process(
            COMMAND ${CMAKE_COMMAND} --build ${SHADERMAKE_HOST_BUILD_DIR} -j
            RESULT_VARIABLE SHADERMAKE_HOST_BUILD_RESULT)
        if(SHADERMAKE_HOST_BUILD_RESULT OR NOT EXISTS ${SHADERMAKE_HOST_BINARY})
            message(FATAL_ERROR "Failed to build host ShaderMake")
        endif()
    endif()

    add_library(ShaderMakeBlob STATIC ${shadermake_SOURCE_DIR}/ShaderMake/ShaderBlob.cpp)
    target_include_directories(ShaderMakeBlob SYSTEM PUBLIC ${shadermake_SOURCE_DIR})
    set_target_properties(ShaderMakeBlob PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_custom_target(ShaderMake)

    set(SHADERMAKE_PATH ${SHADERMAKE_HOST_BINARY} CACHE INTERNAL "" FORCE)
endif()

add_subdirectory(NRD)
suppress_warnings(NRD)
# NRD passes -mssse3 to clang but not to clang-cl, and its MathLib needs ssse3 intrinsics
if(MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|arm64|aarch64")
    target_compile_options(NRD PRIVATE -mssse3)
endif()
target_link_libraries(sparkle_thirdparty PUBLIC NRD)
target_include_directories(sparkle_thirdparty SYSTEM PUBLIC NRD/Include)

# ------------------ FidelityFX FSR 3.1 upscaler ------------------

# AMD's host code for the FSR 3.1 upscaler; the engine's FfxBackend executes it and its shaders are compiled with the
# engine's (shaders/fsr). See FidelityFX/README.md for the vendored subset and its local changes.
if(ENABLE_FSR)
    add_library(FidelityFX STATIC
        FidelityFX/upscalers/fsr3/internal/ffx_fsr3upscaler.cpp
        FidelityFX/api/internal/ffx_object_management.cpp
        FidelityFX/api/internal/ffx_assert.cpp
        FidelityFX/api/internal/ffx_message.cpp
    )
    target_include_directories(FidelityFX SYSTEM PUBLIC
        FidelityFX/api/include
        FidelityFX/api/internal
        FidelityFX/upscalers/fsr3/include
        FidelityFX/upscalers/fsr3/internal
    )
    target_include_directories(FidelityFX PRIVATE FidelityFX/sparkle)
    if(MSVC)
        target_compile_options(FidelityFX PRIVATE /FI${CMAKE_CURRENT_SOURCE_DIR}/FidelityFX/sparkle/ffx_compat.h)
    else()
        target_compile_options(FidelityFX PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/FidelityFX/sparkle/ffx_compat.h)
    endif()
    set_target_properties(FidelityFX PROPERTIES POSITION_INDEPENDENT_CODE ON)
    suppress_warnings(FidelityFX)
    target_link_libraries(sparkle_thirdparty PUBLIC FidelityFX)
endif()

# ------------------ finalize ------------------

target_include_directories(sparkle_thirdparty SYSTEM PUBLIC
    stb
    argparse/include
    bvh/src
    thread-pool/include
    spdlog/include
    vma/include
    tinygltf
    eigen
    volk
    # lightusd's bundled fast_float: a second version alongside it would break the ODR
    lightusd/src/external/fast_float/include
    json/single_include
    imgui
    imgui/backends
    imgui/misc/cpp
    imgui_club/imgui_threaded_rendering
    spirv_reflect
    magic_enum/include
    xoshiro_cpp
    hash-library/include
    IconFontCppHeaders
    astc-encoder/Source
    bc7enc_rdo
    ConvectionKernels
)

target_link_libraries(sparkle PUBLIC sparkle_thirdparty)

# some IDEs require this to show third party files
set(THIRD_PARTY_SOURCES ${THIRD_PARTY_SOURCES} PARENT_SCOPE)

# pop the original compiler flags
set(CMAKE_CXX_FLAGS "${OLD_CMAKE_CXX_FLAGS}")
set(CMAKE_C_FLAGS "${OLD_CMAKE_C_FLAGS}")
