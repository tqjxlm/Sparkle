#ifndef RANDOM_H_
#define RANDOM_H_

#include "math.h.slang"

static uint random_base;

uint rand_pcg()
{
    uint state = random_base;
    random_base = random_base * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float RandomUnit()
{
    return rand_pcg() / 4294967296.0f;
}

float2 UnitDisk(float u1, float u2)
{
    float theta = u2 * 2.0f * Pi;
    float r = sqrt(u1);
    return float2(r * cos(theta), r * sin(theta));
}

float2 UnitDisk()
{
    float u1 = RandomUnit();
    float u2 = RandomUnit();
    return UnitDisk(u1, u2);
}

float RadicalInverseVdC(uint bits)
{
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10f;
}

float2 Hammersley(uint i, uint n)
{
    return float2((float(i) + 0.5f) / float(n), RadicalInverseVdC(i));
}

// initial random number considering the pixel position and a seed (usually time)
void InitRandomBase(uint x, uint y, uint seed)
{
    // there may be overflow but it is ok since we do not really care about values
    seed += x * 1664525u + y * 214013u;
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    random_base = seed;
}

#endif // RANDOM_H_