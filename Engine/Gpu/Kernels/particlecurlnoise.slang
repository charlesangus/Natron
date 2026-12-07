// ParticleCurlNoise (Engine/Nodes/Particles/ParticleCurlNoise.cpp) on particles held in device word columns:
// column c of element e is data[c * stride + e], floats as their bits. The curl is
// geoAttribNoise()'s (Engine/Nodes/Geometry/GeoAttribNoise.cpp): every double operation of the CPU
// runs in softdouble.slang in the same order, and the noise is noisecore.slang's, so the field
// matches the CPU's bit for bit. CurlNoiseGpuParams in ParticleCurlNoise.cpp mirrors CurlNoiseParams.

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

struct CurlNoiseParams
{
    // The first stream's; stream k adds k * kStreamStride.
    NoiseParams noise;
    uint first;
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
    // The noise's time axis: (float)(time * animationSpeed).
    float w;
};
[[vk::push_constant]] ConstantBuffer<CurlNoiseParams> params;

static const uint kMetaCount = 0;

static const uint kHasMass = 1u;
static const uint kVelocity = 16u;

static const uint kStreamStride = 1013u;

static const uint kConstFrequency = 0u;
static const uint kConstOffset = 6u;
static const uint kConstStep = 12u;
static const uint kConstTwoSteps = 14u;
static const uint kConstAmplitude = 16u;
static const uint kConstBlend = 18u;

static const uint kNone = 0xFFFFFFFFu;

uint element(uint3 tid)
{
    const uint e = params.first + tid.x;
    if (e >= params.bound || e >= meta[kMetaCount])
        return kNone;
    return e;
}

float loadFloat(uint column, uint e)
{
    return asfloat(data[column * params.stride + e]);
}

void storeFloat(uint column, uint e, float value)
{
    data[column * params.stride + e] = asuint(value);
}

Dbl constant(uint index)
{
    return dblMake(constants[index], constants[index + 1u]);
}

float sampleAt(uint stream, float x, float y, float z)
{
    NoiseParams n = params.noise;
    n.seed += stream * kStreamStride;
    return noise4(n, coordFromFloats(x, y, z, params.w));
}

// The field geoAttribNoise() stores for the point at p, rounded to float as its attribute is.
float3 curlAt(float3 p)
{
    Dbl q[3];
    float qf[3];
    for (uint c = 0u; c < 3u; ++c)
    {
        q[c] = dblAdd(dblMul(dblFromFloat(p[c]), constant(kConstFrequency + 2u * c)), constant(kConstOffset + 2u * c));
        qf[c] = dblToFloat(q[c]);
    }
    const Dbl step = constant(kConstStep);
    float hi[3];
    float lo[3];
    for (uint c = 0u; c < 3u; ++c)
    {
        hi[c] = dblToFloat(dblAdd(q[c], step));
        lo[c] = dblToFloat(dblSub(q[c], step));
    }
    // One call site, so the noise is compiled once rather than once per sample.
    float samples[18];
    [loop]
    for (uint i = 0u; i < 18u; ++i)
    {
        const uint axis = (i >> 1u) % 3u;
        float x[3] = qf;
        x[axis] = (i & 1u) == 0u ? hi[axis] : lo[axis];
        samples[i] = sampleAt(i / 6u, x[0], x[1], x[2]);
    }
    const Dbl twoSteps = constant(kConstTwoSteps);
    Dbl d[3][3];
    for (uint field = 0u; field < 3u; ++field)
    {
        for (uint axis = 0u; axis < 3u; ++axis)
        {
            const uint i = field * 6u + axis * 2u;
            d[field][axis] = dblMul(dblDiv(dblSub(dblFromFloat(samples[i]), dblFromFloat(samples[i + 1u])), twoSteps), constant(kConstFrequency + 2u * axis));
        }
    }
    return float3(dblToFloat(dblSub(d[2][1], d[1][2])), dblToFloat(dblSub(d[0][2], d[2][0])), dblToFloat(dblSub(d[1][0], d[0][1])));
}

// Force: force += (float)(scale * amplitude * field). Velocity: v moves toward amplitude * field
// by clamp(scale * blend, 0, 1), massless points included.
[shader("compute")]
[numthreads(64, 1, 1)]
void particlecurlnoise_curl(uint3 tid : SV_DispatchThreadID)
{
    const uint e = element(tid);
    if (e == kNone || !particleSelected(data, program, params.stride, params.colOrigin, params.tokens, e))
        return;
    const bool velocity = (params.options & kVelocity) != 0u;
    if (!velocity && (params.options & kHasMass) != 0u && !(loadFloat(params.colMass, e) > 0.0))
        return;
    const float3 p = float3(loadFloat(params.colP, e), loadFloat(params.colP + 1u, e), loadFloat(params.colP + 2u, e));
    const float3 field = curlAt(p);
    const Dbl scale = particleScaleDouble(data, staticDoubles, params.stride, params.colOrigin, params.options, params.colScale, e);
    const Dbl amplitude = constant(kConstAmplitude);
    if (velocity)
    {
        const Dbl w = dblClamp(dblMul(scale, constant(kConstBlend)), dblZero(0u), dblOne());
        for (uint c = 0u; c < 3u; ++c)
        {
            const Dbl v = dblFromFloat(loadFloat(params.colV + c, e));
            const Dbl target = dblMul(amplitude, dblFromFloat(field[c]));
            storeFloat(params.colV + c, e, dblToFloat(dblAdd(v, dblMul(dblSub(target, v), w))));
        }
        return;
    }
    const Dbl k = dblMul(scale, amplitude);
    for (uint c = 0u; c < 3u; ++c)
    {
        precise float f = loadFloat(params.colForce + c, e) + dblToFloat(dblMul(k, dblFromFloat(field[c])));
        storeFloat(params.colForce + c, e, f);
    }
}
