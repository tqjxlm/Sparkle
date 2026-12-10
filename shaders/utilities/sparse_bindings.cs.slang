// the shader_binding_manifest test case: set 0 has gaps in its binding numbers, set 1 is empty, and unusedBuffer is
// declared but never read, so the compiler removes it

[[vk::binding(1, 0)]] StructuredBuffer<uint> unusedBuffer;
[[vk::binding(3, 0)]] StructuredBuffer<uint> inputBuffer;
[[vk::binding(6, 0)]] RWStructuredBuffer<uint> outputBuffer;

[[vk::binding(2, 2)]] cbuffer ubo
{
    uint addend;
    uint element_count;
};

[shader("compute")][numthreads(64, 1, 1)] void shader_main(uint3 DTid : SV_DispatchThreadID) {
    uint thread_index = DTid.x;
    if (thread_index >= element_count)
    {
        return;
    }

    outputBuffer[thread_index] = inputBuffer[thread_index] + addend;
}
