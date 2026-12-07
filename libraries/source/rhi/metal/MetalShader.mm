#if FRAMEWORK_APPLE

#include "MetalShader.h"

#include "MetalContext.h"
#include "core/Exception.h"
#include "core/FileManager.h"
#include "core/Logger.h"

namespace sparkle
{
void MetalShader::Load()
{
    if (IsValid())
    {
        return;
    }

    LoadManifest(".metal");

    auto path = GetCompiledPath() + ".metal";
    auto shader_data = FileManager::GetNativeFileManager()->ReadAsType<std::string>(Path::Resource(path));

    MTLCompileOptions *compile_option = [[MTLCompileOptions alloc] init];

    // texture atomics, which the FSR passes use, need MSL 3.1
    compile_option.languageVersion = MTLLanguageVersion3_1;

    NSError *error;
    NSString *shader_source = [NSString stringWithCString:shader_data.c_str() encoding:NSASCIIStringEncoding];
    if (shader_source.length == 0)
    {
        Log(Error, "Failed to load shader file {}", path);
        DumpAndAbort();
    }

    library_ = [context->GetDevice() newLibraryWithSource:shader_source options:compile_option error:&error];

    if (!library_)
    {
        Log(Error, "Failed to load and compile shader library {}. error: {}", path,
            [error.localizedDescription UTF8String]);
        DumpAndAbort();
    }

    function_ = [library_ newFunctionWithName:[NSString stringWithUTF8String:manifest_.entry_point.c_str()]];

    if (!function_)
    {
        Log(Error, "Failed to load shader function {} from {}", manifest_.entry_point, path);
        DumpAndAbort();
    }

    SetDebugInfo(function_, GetName());

    loaded_ = true;
}
} // namespace sparkle

#endif
