#include "sky_map.h.slang"

[[vk::binding(0, 0)]] cbuffer view
{
    matrix ViewMatrix;
    matrix ProjectionMatrix;
    matrix UnjitteredViewProjectionMatrix;
    matrix PrevViewProjectionMatrix;
}

struct VS_INPUT
{
    [[vk::location(0)]] float3 position : POSITION;
};

[shader("vertex")] VSInterpolant shader_main(VS_INPUT input) {
    VSInterpolant output;
    const float unit_box_scale = 1.0f;

    float3 scaled_pos = input.position * unit_box_scale;
    output.local_pos = scaled_pos;
    output.gl_Position = mul(mul(ProjectionMatrix, ViewMatrix), float4(scaled_pos, 1.0f));

    output.gl_Position.z = output.gl_Position.w;

#ifdef VELOCITY
    // the sky lies at infinity, so only camera rotation moves it
    output.cur_clip = mul(UnjitteredViewProjectionMatrix, float4(scaled_pos, 0.0f));
    output.prev_clip = mul(PrevViewProjectionMatrix, float4(scaled_pos, 0.0f));
#endif

    return output;
}