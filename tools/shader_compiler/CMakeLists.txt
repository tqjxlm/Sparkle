# sparkle_shader_compiler: the build-host shader compiler (see docs/ShaderCompiler.md). A standalone project, built by
# cmake/ShaderCompiler.cmake for the host even when the app cross-compiles.
cmake_minimum_required(VERSION 3.30)
project(sparkle_shader_compiler LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# no source imports a named module
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
# read by clang-tidy
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(SLANG_ROOT "" CACHE PATH "root of the extracted Slang release")
set(VULKAN_SDK "" CACHE PATH "Vulkan SDK providing the SPIRV-Cross static libraries (Apple hosts)")

# the imported locations name the versioned library files, which survive the release's extraction without symlinks
find_package(slang CONFIG REQUIRED PATHS "${SLANG_ROOT}" NO_DEFAULT_PATH)

add_executable(sparkle_shader_compiler main.cpp BindingManifest.cpp SlangCompiler.cpp)
target_link_libraries(sparkle_shader_compiler PRIVATE slang::slang)

# only Apple hosts build Metal targets, so only they compile SPIR-V to MSL
if(APPLE)
    target_sources(sparkle_shader_compiler PRIVATE SpirvToMsl.cpp)
    target_compile_definitions(sparkle_shader_compiler PRIVATE ENABLE_SPIRV_CROSS)
    target_include_directories(sparkle_shader_compiler SYSTEM PRIVATE ${VULKAN_SDK}/include)
    target_link_libraries(sparkle_shader_compiler PRIVATE
        ${VULKAN_SDK}/lib/libspirv-cross-msl.a
        ${VULKAN_SDK}/lib/libspirv-cross-glsl.a
        ${VULKAN_SDK}/lib/libspirv-cross-core.a
    )
endif()

if(MSVC)
    target_compile_options(sparkle_shader_compiler PRIVATE /W4 /WX)
else()
    target_compile_options(sparkle_shader_compiler PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# one location for every configuration, multi-config generators included
set_target_properties(sparkle_shader_compiler PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR}/bin
    RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_BINARY_DIR}/bin
)

# slang loads its sibling libraries at runtime from its own directory, so they go next to the executable with the
# linked one. elsewhere the build RPATH to the release's lib directory finds them.
if(WIN32)
    add_custom_command(TARGET sparkle_shader_compiler POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${SLANG_ROOT}/bin/slang-compiler.dll
            ${SLANG_ROOT}/bin/slang-glslang.dll
            ${SLANG_ROOT}/bin/slang-glsl-module.dll
            $<TARGET_FILE_DIR:sparkle_shader_compiler>
        VERBATIM
    )
endif()
