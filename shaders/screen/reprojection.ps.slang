#include "color_slot.h.slang"
#include "screen.h.slang"

// the reprojection debug view (docs/RenderGraph.md#reprojection-debug-view)

[[vk::binding(0, 1)]] cbuffer ubo
{
    // 0 while history holds nothing usable
    uint history_valid;
}

[[vk::binding(1, 1)]] Texture2D scene_color;
[[vk::binding(2, 1)]] Texture2D<float2> velocity;
[[vk::binding(3, 1)]] Texture2D history;
[[vk::binding(4, 1)]] SamplerState history_sampler;

// makes a difference of a few percent of the scene radiance visible after tone mapping
static const float DifferenceScale = 4.f;

float Difference(float3 a, float3 b)
{
    float3 difference = abs(a - b);
    return max(difference.x, max(difference.y, difference.z)) * DifferenceScale;
}

[shader("fragment")] HistoryOutput shader_main(VSInterpolant input) {
    int3 pixel = int3(int2(input.position.xy), 0);
    float3 current = scene_color.Load(pixel).rgb;

    HistoryOutput output;
    output.color = float4(0.f, 0.f, 0.f, 1.f);
    output.history = float4(current, 1.f);
    if (history_valid != 0)
    {
        float2 previous_uv = input.uv + velocity.Load(pixel);
        if (all(previous_uv >= 0.f) && all(previous_uv <= 1.f))
        {
            output.color.r = Difference(current, history.SampleLevel(history_sampler, previous_uv, 0).rgb);
        }
        else
        {
            output.color.b = 1.f;
        }
        output.color.g = Difference(current, history.Load(pixel).rgb);
    }
    return output;
}
