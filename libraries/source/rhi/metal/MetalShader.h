#pragma once

#if FRAMEWORK_APPLE

#include "MetalRHIInternal.h"

#include <string>

namespace sparkle
{

class MetalShader : public RHIShader
{
public:
    MetalShader(const RHIShaderInfo *shader_info, std::string variant) : RHIShader(shader_info, std::move(variant))
    {
    }

    void Load() override;

    [[nodiscard]] id<MTLFunction> GetFunction() const
    {
        ASSERT(IsValid());
        return function_;
    }

private:
    id<MTLFunction> function_;
    id<MTLLibrary> library_;
};
} // namespace sparkle

#endif
