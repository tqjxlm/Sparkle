#ifndef SKY_MAP_H_
#define SKY_MAP_H_

struct VSInterpolant
{
    float3 local_pos : TEXCOORD0;
#ifdef VELOCITY
    // unjittered clip positions of the direction this frame and the previous one
    float4 cur_clip : TEXCOORD1;
    float4 prev_clip : TEXCOORD2;
#endif
    float4 gl_Position : SV_Position;
};

#endif // SKY_MAP_H_