#include "color_slot.h.slang"
#include "sky_map.h.slang"

#include "math.h.slang"
#include "motion.h.slang"

[[vk::binding(0, 1)]] TextureCube sky_map;

[[vk::binding(1, 1)]] SamplerState sky_map_sampler;

[shader("fragment")] SceneColorOutput shader_main(VSInterpolant input) {
    float3 sky_light = sky_map.Sample(sky_map_sampler, normalize(input.local_pos)).rgb;

    SceneColorOutput output;
    output.color = float4(sky_light, 1.0f);
#ifdef VELOCITY
    output.velocity = ScreenMotion(input.prev_clip, input.cur_clip);
#endif
    return output;
}