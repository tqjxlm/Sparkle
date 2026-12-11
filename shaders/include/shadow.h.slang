#ifndef SHADOW_H_
#define SHADOW_H_

#include "directional_light.h.slang"
#include "surface.h.slang"

bool CalculateDirectionalLightShadow(SurfaceAttributes surface, DirectionalLight dir_light, float3 world_pos,
                                     Texture2D shadow_map, SamplerState shadow_sampler)
{
    // normal offset: a surface at angle theta to the light spans depth across a shadow texel in proportion to
    // tan(theta), and moving the receiver along its normal by a distance in proportion to sin(theta) clears it.
    // normal_bias is that distance in shadow texels at grazing light
    uint shadow_map_width;
    uint shadow_map_height;
    shadow_map.GetDimensions(shadow_map_width, shadow_map_height);
    float texel_world_size = 2.0f / (length(dir_light.shadow_matrix[0].xyz) * float(shadow_map_width));
    float cos_theta = saturate(abs(dot(dir_light.direction, surface.normal)));
    float sin_theta = sqrt(1.0f - cos_theta * cos_theta);
    float3 receiver_pos = world_pos + surface.normal * (dir_light.normal_bias * texel_world_size * sin_theta);

    float4 light_space_pos = mul(dir_light.shadow_matrix, float4(receiver_pos, 1.0));
    light_space_pos.xyz /= light_space_pos.w;
    float2 light_space_uv = light_space_pos.xy * 0.5f + 0.5f;
    float light_space_depth = light_space_pos.z;
    float shadow_map_depth = shadow_map.Sample(shadow_sampler, light_space_uv).r;
    // outside the shadow map reads as the far plane, so it is lit. a border color would do the same, but not every
    // device supports one
    if (!all(light_space_uv >= 0.0f) || !all(light_space_uv < 1.0f))
    {
        shadow_map_depth = 1.0f;
    }
    float shadow_depth = shadow_map_depth + dir_light.depth_bias;
    bool in_directional_shadow = shadow_depth < light_space_depth;

    return in_directional_shadow;
}

#endif // SHADOW_H_