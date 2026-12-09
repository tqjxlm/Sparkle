#ifndef COLOR_SLOT_H_
#define COLOR_SLOT_H_

// fragment outputs of the attachment roles at their ColorSlot (renderer/pass/ColorSlot.h). slang ignores the SV_Target
// index of a returned value on Metal and assigns SPIR-V output locations in declaration order, so each output is a
// struct member with an explicit location. the VELOCITY variants of the scene passes also write Velocity
// (motion.h.slang)
struct SceneColorOutput
{
    [[vk::location(1)]] float4 color : SV_Target1;
#ifdef VELOCITY
    [[vk::location(4)]] float2 velocity : SV_Target4;
#endif
};

// the forward base pass, whose VELOCITY variant also writes the device depth, as GBuffer does, for temporal passes
struct ForwardOutput
{
    [[vk::location(1)]] float4 color : SV_Target1;
#ifdef VELOCITY
    [[vk::location(3)]] float depth_copy : SV_Target3;
    [[vk::location(4)]] float2 velocity : SV_Target4;
#endif
};

struct GBufferOutput
{
    [[vk::location(2)]] uint4 packed : SV_Target2;
    [[vk::location(3)]] float depth_copy : SV_Target3;
#ifdef VELOCITY
    [[vk::location(4)]] float2 velocity : SV_Target4;
#endif
};

// an output that later passes read as SceneColor, and the texture the pass keeps for the next frame
struct HistoryOutput
{
    [[vk::location(1)]] float4 color : SV_Target1;
    [[vk::location(5)]] float4 history : SV_Target5;
};

#endif // COLOR_SLOT_H_
