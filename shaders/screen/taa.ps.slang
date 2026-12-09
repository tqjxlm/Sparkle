#include "color_slot.h.slang"
#include "screen.h.slang"

// temporal anti-aliasing at scene resolution (docs/RenderGraph.md#temporal-anti-aliasing)

[[vk::binding(0, 1)]] cbuffer ubo
{
    // the offset of this frame's samples from their pixels' centers, in pixels with y down
    float2 jitter;
    // 0 while history holds nothing usable
    uint history_valid;
}

[[vk::binding(1, 1)]] Texture2D scene_color;
[[vk::binding(2, 1)]] Texture2D<float> depth_copy;
[[vk::binding(3, 1)]] Texture2D<float2> velocity;
[[vk::binding(4, 1)]] Texture2D history;
[[vk::binding(5, 1)]] SamplerState history_sampler;

// the weight of the current frame where it disagrees with the history and where it agrees
static const float BlendAlphaMax = 0.12f;
static const float BlendAlphaMin = 0.03f;
// the neighbourhood box spans the mean plus and minus this many standard deviations
static const float VarianceGamma = 1.f;

float Luma(float3 color)
{
    return dot(color, float3(0.2126f, 0.7152f, 0.0722f));
}

// weights a sample by 1 / (1 + luma), so that a few bright samples do not dominate the statistics and the blend
float3 ToneMap(float3 color)
{
    return color / (1.f + Luma(color));
}

float3 InverseToneMap(float3 color)
{
    return color / max(1.f - Luma(color), 1e-4f);
}

float3 RgbToYCoCg(float3 color)
{
    return float3(dot(color, float3(0.25f, 0.5f, 0.25f)), dot(color, float3(0.5f, 0.f, -0.5f)),
                  dot(color, float3(-0.25f, 0.5f, -0.25f)));
}

float3 YCoCgToRgb(float3 color)
{
    return float3(color.x + color.y - color.z, color.x + color.z, color.x - color.y - color.z);
}

bool IsFinite(float3 color)
{
    return !any(isnan(color) || isinf(color));
}

// NaN counts as black, infinity (a scene color beyond the largest half float) as the largest half float
float3 SanitizeSceneColor(float3 color)
{
    return any(isnan(color)) ? 0.f : clamp(color, 0.f, 65504.f);
}

// the history at `uv` through a Catmull-Rom filter over 4x4 texels in 5 bilinear taps, the corner taps dropped
float3 SampleHistory(float2 uv, float2 size)
{
    float2 position = uv * size;
    float2 center = floor(position - 0.5f) + 0.5f;
    float2 f = position - center;

    float2 w0 = f * (-0.5f + f * (1.f - 0.5f * f));
    float2 w1 = 1.f + f * f * (-2.5f + 1.5f * f);
    float2 w2 = f * (0.5f + f * (2.f - 1.5f * f));
    float2 w3 = f * f * (-0.5f + 0.5f * f);

    // the two middle texels of each axis in one bilinear tap
    float2 w12 = w1 + w2;
    float2 uv0 = (center - 1.f) / size;
    float2 uv12 = (center + w2 / w12) / size;
    float2 uv3 = (center + 2.f) / size;

    float3 result = history.SampleLevel(history_sampler, float2(uv12.x, uv0.y), 0).rgb * (w12.x * w0.y) +
                    history.SampleLevel(history_sampler, float2(uv0.x, uv12.y), 0).rgb * (w0.x * w12.y) +
                    history.SampleLevel(history_sampler, uv12, 0).rgb * (w12.x * w12.y) +
                    history.SampleLevel(history_sampler, float2(uv3.x, uv12.y), 0).rgb * (w3.x * w12.y) +
                    history.SampleLevel(history_sampler, float2(uv12.x, uv3.y), 0).rgb * (w12.x * w3.y);
    float weight = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return max(result / weight, 0.f);
}

// moves `history` along the line to `mean` until it lies within [box_min, box_max], which contains `mean`
float3 ClipTowardMean(float3 box_min, float3 box_max, float3 mean, float3 history)
{
    float3 direction = history - mean;
    float3 to_edge = select(direction > 0.f, box_max - mean, box_min - mean);
    float3 scale = select(abs(direction) > 1e-6f, to_edge / direction, float3(1.f));
    return mean + direction * saturate(min(scale.x, min(scale.y, scale.z)));
}

[shader("fragment")] SceneColorOutput shader_main(VSInterpolant input) {
    uint2 size;
    scene_color.GetDimensions(size.x, size.y);
    int2 pixel = int2(input.position.xy);

    // the 3x3 neighbourhood: its statistics, the current frame filtered at the pixel's center and the nearest surface
    float3 filtered = 0.f;
    float filter_weight = 0.f;
    float3 moment1 = 0.f;
    float3 moment2 = 0.f;
    float3 box_min = 1e30f;
    float3 box_max = -1e30f;
    int2 nearest = pixel;
    float nearest_depth = depth_copy.Load(int3(pixel, 0));
    for (int y = -1; y <= 1; y++)
    {
        for (int x = -1; x <= 1; x++)
        {
            int2 neighbour = clamp(pixel + int2(x, y), int2(0), int2(size) - 1);
            float3 color = scene_color.Load(int3(neighbour, 0)).rgb;
            float3 sample = RgbToYCoCg(ToneMap(SanitizeSceneColor(color)));

            // the neighbour's sample lies at its center plus the jitter: a Gaussian fit of Blackman-Harris over its
            // distance to this pixel's center
            float2 offset = float2(x, y) + jitter;
            float weight = exp(-2.29f * dot(offset, offset));
            filtered += sample * weight;
            filter_weight += weight;

            moment1 += sample;
            moment2 += sample * sample;
            box_min = min(box_min, sample);
            box_max = max(box_max, sample);

            float depth = depth_copy.Load(int3(neighbour, 0));
            if (depth < nearest_depth)
            {
                nearest_depth = depth;
                nearest = neighbour;
            }
        }
    }
    float3 current = filtered / filter_weight;
    float3 mean = moment1 / 9.f;
    float3 deviation = sqrt(max(moment2 / 9.f - mean * mean, 0.f));
    box_min = max(box_min, mean - VarianceGamma * deviation);
    box_max = min(box_max, mean + VarianceGamma * deviation);

    float2 history_uv = input.uv + velocity.Load(int3(nearest, 0));
    float3 previous = current;
    float alpha = 1.f;
    if (history_valid != 0 && all(history_uv >= 0.f) && all(history_uv <= 1.f))
    {
        float3 history_color = SampleHistory(history_uv, float2(size));
        if (IsFinite(history_color))
        {
            previous = ClipTowardMean(box_min, box_max, mean, RgbToYCoCg(ToneMap(history_color)));
            // the history weighs more where the frames agree, so a converged pixel stays steady
            float agreement = 1.f - abs(current.x - previous.x) / max(current.x, max(previous.x, 0.2f));
            alpha = lerp(BlendAlphaMax, BlendAlphaMin, agreement * agreement);
        }
    }

    SceneColorOutput output;
    output.color = float4(InverseToneMap(YCoCgToRgb(lerp(previous, current, alpha))), 1.f);
    return output;
}
