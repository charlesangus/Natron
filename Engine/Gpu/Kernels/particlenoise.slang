// ParticleNoise (Engine/Nodes/Particles/ParticleNoise.cpp) on particles held in device word columns:
// column c of element e is data[c * stride + e], floats as their bits. The field is
// particleNoiseField()'s (Engine/Nodes/Particles/ParticleNoiseField.h): every double operation of
// the CPU runs in softdouble.slang in the same order, and the noise is noisecore.slang's, so the
// field matches the CPU's bit for bit. NoiseFieldGpuBlock in ParticleNoise.cpp mirrors
// NoiseFieldBlock.
//
// lavapipe compiles the kernel inside the first submit's wait and miscompiles loops bounded by push
// constants and local arrays written at a variable index. So the parameters live in storage
// buffers, the noise has a single call site in one loop, the samples land in named variables
// through selects, and no function returns early.

import noisecore;
import particleselect;
import softdouble;

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> data;
// Word 0 is the live element count.
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> meta;
// The selection program, as particleselect.slang reads it.
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> program;
// A static scale per point of the uploaded detail, as particleScaleDouble() reads it.
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> staticDoubles;
// The double parameters as pairs of words, low word first, at the kConst* indices.
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> constants;

struct NoiseFieldBlock
{
    // Channel 0's; channel k adds k * kStreamStride to the seed.
    NoiseParams noise;
    uint bound;
    uint stride;
    uint options;
    uint colP;
    uint colV;
    uint colForce;
    uint colMass;
    uint colScale;
    uint colOrigin;
    uint tokens;
    // Noise samples per point: 0 when the field is 0 everywhere.
    uint samples;
    // The axes differentiated: 3, or 2 when planar.
    uint axes;
    uint field;
    // The noise's time axis: (float)(time * animationSpeed).
    float w;
};
// One element, for the chunk dispatched.
[[vk::binding(5, 0)]] RWStructuredBuffer<NoiseFieldBlock> fieldBlock;

struct NoiseFieldPush
{
    uint first;
};
[[vk::push_constant]] ConstantBuffer<NoiseFieldPush> pushed;

static const uint kMetaCount = 0;

static const uint kHasMass = 1u;
static const uint kVelocity = 16u;

static const uint kFieldCurl = 0u;
static const uint kFieldVector = 1u;

static const uint kStreamStride = 1013u;

static const uint kConstFrequency = 0u;
static const uint kConstOffset = 6u;
static const uint kConstStep = 12u;
static const uint kConstTwoSteps = 14u;
static const uint kConstNormaliser = 16u;
static const uint kConstAmplitude = 18u;
static const uint kConstBlend = 20u;

float loadFloat(NoiseFieldBlock b, uint column, uint e)
{
    return asfloat(data[column * b.stride + e]);
}

void storeFloat(NoiseFieldBlock b, uint column, uint e, float value)
{
    data[column * b.stride + e] = asuint(value);
}

Dbl constant(uint index)
{
    return dblMake(constants[index], constants[index + 1u]);
}

Dbl pick(bool condition, Dbl a, Dbl b)
{
    return dblMake(condition ? a.lo : b.lo, condition ? a.hi : b.hi);
}

bool floatFinite(float v)
{
    return (asuint(v) & 0x7F800000u) != 0x7F800000u;
}

bool dblFinite(Dbl a)
{
    return (a.hi & 0x7FF00000u) != 0x7FF00000u;
}

// particleNoiseField() at the point at p.
float3 noiseField(NoiseFieldBlock b, float3 p)
{
    const Dbl qx = dblAdd(dblMul(dblFromFloat(p.x), constant(kConstFrequency)), constant(kConstOffset));
    const Dbl qy = dblAdd(dblMul(dblFromFloat(p.y), constant(kConstFrequency + 2u)), constant(kConstOffset + 2u));
    const Dbl qz = dblAdd(dblMul(dblFromFloat(p.z), constant(kConstFrequency + 4u)), constant(kConstOffset + 4u));
    const float qxf = dblToFloat(qx);
    const float qyf = dblToFloat(qy);
    const float qzf = dblToFloat(qz);
    const bool valid = floatFinite(p.x) && floatFinite(p.y) && floatFinite(p.z) &&
                       dblFinite(qx) && dblFinite(qy) && dblFinite(qz) &&
                       floatFinite(qxf) && floatFinite(qyf) && floatFinite(qzf);

    const bool isVector = b.field == kFieldVector;
    const Dbl step = constant(kConstStep);
    const Dbl twoSteps = constant(kConstTwoSteps);
    const Dbl zero = dblZero(0u);
    Dbl d00 = zero;
    Dbl d01 = zero;
    Dbl d02 = zero;
    Dbl d10 = zero;
    Dbl d12 = zero;
    Dbl d20 = zero;
    Dbl d21 = zero;
    float v0 = 0.0f;
    float v1 = 0.0f;
    float v2 = 0.0f;
    float previous = 0.0f;
    const uint count = valid ? b.samples : 0u;
    // Sample i is channel i for Vector; otherwise channel by channel, axis by axis, the sample a
    // step above the point before the one a step below.
    [loop]
    for (uint i = 0u; i < count; ++i)
    {
        const uint pair = i >> 1u;
        const uint axis = pair % b.axes;
        const uint channel = isVector ? i : pair / b.axes;
        const bool below = (i & 1u) != 0u;
        const Dbl along = pick(axis == 0u, qx, pick(axis == 1u, qy, qz));
        const float moved = dblToFloat(dblAdd(along, pick(below, dblNeg(step), step)));
        const float x = (!isVector && axis == 0u) ? moved : qxf;
        const float y = (!isVector && axis == 1u) ? moved : qyf;
        const float z = (!isVector && axis == 2u) ? moved : qzf;
        NoiseParams n = b.noise;
        n.seed += channel * kStreamStride;
        const float s = noise4(n, coordFromFloats(x, y, z, b.w));
        v0 = (isVector && i == 0u) ? s : v0;
        v1 = (isVector && i == 1u) ? s : v1;
        v2 = (isVector && i == 2u) ? s : v2;
        if (!isVector && below)
        {
            const Dbl d = dblMul(dblDiv(dblSub(dblFromFloat(previous), dblFromFloat(s)), twoSteps), constant(kConstFrequency + 2u * axis));
            const uint slot = channel * 3u + axis;
            d00 = pick(slot == 0u, d, d00);
            d01 = pick(slot == 1u, d, d01);
            d02 = pick(slot == 2u, d, d02);
            d10 = pick(slot == 3u, d, d10);
            d12 = pick(slot == 5u, d, d12);
            d20 = pick(slot == 6u, d, d20);
            d21 = pick(slot == 7u, d, d21);
        }
        previous = s;
    }

    // Each component is (high - low) / m. Subtracting +0 and negating are exact, so Gradient and
    // the planar Curl round as the CPU's plain quotients do.
    const bool curl = b.field == kFieldCurl;
    const bool solid = curl && b.axes == 3u;
    const Dbl high0 = pick(solid, d21, pick(curl, d01, d00));
    const Dbl high1 = pick(solid, d02, pick(curl, dblNeg(d00), d01));
    const Dbl high2 = pick(solid, d10, pick(curl, zero, d02));
    const Dbl low0 = pick(solid, d12, zero);
    const Dbl low1 = pick(solid, d20, zero);
    const Dbl low2 = pick(solid, d01, zero);
    const Dbl m = constant(kConstNormaliser);
    const float3 derived = float3(dblToFloat(dblDiv(dblSub(high0, low0), m)),
                                  dblToFloat(dblDiv(dblSub(high1, low1), m)),
                                  dblToFloat(dblDiv(dblSub(high2, low2), m)));
    const float3 f = isVector ? float3(v0, v1, v2) : derived;
    const bool keep = count > 0u && floatFinite(f.x) && floatFinite(f.y) && floatFinite(f.z);
    return keep ? f : float3(0.0f, 0.0f, 0.0f);
}

void applyField(NoiseFieldBlock b, uint e, bool velocity)
{
    const float3 p = float3(loadFloat(b, b.colP, e), loadFloat(b, b.colP + 1u, e), loadFloat(b, b.colP + 2u, e));
    const float3 field = noiseField(b, p);
    const Dbl scale = particleScaleDouble(data, staticDoubles, b.stride, b.colOrigin, b.options, b.colScale, e);
    const Dbl amplitude = constant(kConstAmplitude);
    if (velocity)
    {
        const Dbl w = dblClamp(dblMul(scale, constant(kConstBlend)), dblZero(0u), dblOne());
        for (uint c = 0u; c < 3u; ++c)
        {
            const Dbl v = dblFromFloat(loadFloat(b, b.colV + c, e));
            const Dbl target = dblMul(amplitude, dblFromFloat(field[c]));
            storeFloat(b, b.colV + c, e, dblToFloat(dblAdd(v, dblMul(dblSub(target, v), w))));
        }
    }
    else
    {
        const Dbl k = dblMul(scale, amplitude);
        for (uint c = 0u; c < 3u; ++c)
        {
            precise float f = loadFloat(b, b.colForce + c, e) + dblToFloat(dblMul(k, dblFromFloat(field[c])));
            storeFloat(b, b.colForce + c, e, f);
        }
    }
}

// Force: force += (float)(scale * amplitude * field). Velocity: v moves toward amplitude * field
// by clamp(scale * blend, 0, 1), massless points included.
[shader("compute")]
[numthreads(64, 1, 1)]
void particlenoise_field(uint3 tid : SV_DispatchThreadID)
{
    const NoiseFieldBlock b = fieldBlock[0];
    const uint e = pushed.first + tid.x;
    if (e < b.bound && e < meta[kMetaCount])
    {
        if (particleSelected(data, program, b.stride, b.colOrigin, b.tokens, e))
        {
            const bool velocity = (b.options & kVelocity) != 0u;
            if (velocity || (b.options & kHasMass) == 0u || loadFloat(b, b.colMass, e) > 0.0f)
            {
                applyField(b, e, velocity);
            }
        }
    }
}
