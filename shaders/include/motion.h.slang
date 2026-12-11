#ifndef MOTION_H_
#define MOTION_H_

// the screen motion of a point from this frame back to the previous one, from its unjittered clip positions in both:
// prevUV - curUV, with uv in [0, 1] and y down (docs/Denoiser.md#motion-vectors-and-jitter). A point behind the
// previous camera has no screen position there and gets no motion
float2 ScreenMotion(float4 prev_clip, float4 cur_clip)
{
    if (prev_clip.w <= 0.f)
    {
        return 0.f;
    }
    return (prev_clip.xy / prev_clip.w - cur_clip.xy / cur_clip.w) * 0.5f;
}

#endif // MOTION_H_