// What Volume.slang and VolumeShadow.slang both read of the sources, included after each declares the sources,
// sourceWords and grids buffers these read and includes FogNoise.h.

// A source's float4 rows, as WavefrontGpu.cpp's volumeSourceRows() writes them.
static const uint kSourceRows = 26;
static const uint kRowWorldToLocal = 0;
static const uint kRowLocalToEmission = 3;
static const uint kRowBoundsMinStep = 6;
static const uint kRowBoundsMaxDensity = 7;
static const uint kRowAlbedoDensity = 8;
static const uint kRowEmissionAmplitude = 9;
static const uint kRowOffsetFrequency = 10;
static const uint kRowDomes = 11;
// The extinction each channel feels per unit of density, in xyz.
static const uint kRowExtinction = 12;
// The emission ramp's 16 stops, 3 floats each, packed in 12 rows, then its range in xy and, in z, 1 where it is not black at 0.
static const uint kRowEmissionRamp = 13;
static const uint kRowEmissionRange = 25;

// sourceWords[s].z.
static const uint kSourceStepInWorld = 1u;
static const uint kSourceNoisy = 2u;
static const uint kSourceEmits = 4u;
static const uint kSourceEmissionFollowsDensity = 8u;
// A source whose density grid the device cannot read, kept so that the others keep their indices and light samples.
static const uint kSourceAbsent = 16u;
static const uint kSourceAnisotropic = 32u;
static const uint kSourceAbsorbing = 64u;
static const uint kSourceEmissionRamp = 128u;
static const uint kSourceOctavesShift = 8u;

static const uint kNoVolumeGrid = 0xffffffffu;

float rampStopChannel(uint at, uint n)
{
    return sources[at + kRowEmissionRamp + (n >> 2)][n & 3u];
}

// utilityVolumeEmissionRamp() in UtilityVolumeMarch.h.
float3 emissionRampColor(uint at, float value)
{
    const float2 range = sources[at + kRowEmissionRange].xy;
    const float width = range.y - range.x;
    const float position = (width != 0.0 ? clamp((value - range.x) / width, 0.0, 1.0) : 0.0) * 15.0;
    const uint stop = min(uint(position), 14u);
    const float blend = position - float(stop);
    const uint a = stop * 3u;
    const uint b = a + 3u;
    const float3 from = float3(rampStopChannel(at, a), rampStopChannel(at, a + 1u), rampStopChannel(at, a + 2u));
    const float3 to = float3(rampStopChannel(at, b), rampStopChannel(at, b + 1u), rampStopChannel(at, b + 2u));

    return max(from + (to - from) * blend, float3(0.0));
}

// utilityVolumeHenyeyGreenstein(): the cosine is between the direction to the light and the ray's.
float henyeyGreenstein(float cosine, float g)
{
    g = clamp(g, -0.99, 0.99);

    const float k = 1.0 + g * g - 2.0 * g * cosine;

    return (1.0 - g * g) / (4.0 * 3.14159265358979 * k * sqrt(k));
}
// tintedShadow() in UtilityVolumeMarch.cpp: the grey transmittance as channels with extinction k feel it.
float3 tintedShadow(float grey, float3 k)
{
    return float3(k.x > 0.0 ? pow(grey, k.x) : 1.0, k.y > 0.0 ? pow(grey, k.y) : 1.0, k.z > 0.0 ? pow(grey, k.z) : 1.0);
}
// PNanoVDB.h's PNANOVDB_GRID_TYPE_FLOAT, a macro the import of nanovdbgrid does not carry.
static const uint kGridTypeFloat = 1u;
static const float kInfinity = asfloat(0x7f800000u);

float3 affinePoint(uint row, float3 p)
{
    return float3(dot(sources[row].xyz, p) + sources[row].w, dot(sources[row + 1].xyz, p) + sources[row + 1].w, dot(sources[row + 2].xyz, p) + sources[row + 2].w);
}

float3 affineVector(uint row, float3 v)
{
    return float3(dot(sources[row].xyz, v), dot(sources[row + 1].xyz, v), dot(sources[row + 2].xyz, v));
}

bool clipAxis(float o, float d, float lo, float hi, inout float tNear, inout float tFar)
{
    if (d == 0.0)
        return !(o < lo || o > hi);

    const float inverse = 1.0 / d;
    float a = (lo - o) * inverse;
    float b = (hi - o) * inverse;

    if (a > b) {
        const float swap = a;
        a = b;
        b = swap;
    }
    tNear = max(tNear, a);
    tFar = min(tFar, b);
    return tNear < tFar;
}

bool clipToBox(float3 o, float3 d, float3 lo, float3 hi, inout float tNear, inout float tFar)
{
    return clipAxis(o.x, d.x, lo.x, hi.x, tNear, tFar) && clipAxis(o.y, d.y, lo.y, hi.y, tNear, tFar) && clipAxis(o.z, d.z, lo.z, hi.z, tNear, tFar);
}

[noinline]
float gridValue(inout pnanovdb_readaccessor_t acc, int3 ijk)
{
    return pnanovdb_read_float(grids, nanoVdbValueAddress(kGridTypeFloat, grids, acc, ijk));
}

[noinline]
uint gridDim(inout pnanovdb_readaccessor_t acc, int3 ijk)
{
    return pnanovdb_readaccessor_get_dim(kGridTypeFloat, grids, acc, ijk);
}

float lerpf(float a, float b, float t)
{
    return a + (b - a) * t;
}

float trilinear(inout pnanovdb_readaccessor_t acc, float3 p)
{
    const float3 f = floor(p);
    const int3 base = int3(f);
    const float3 w = p - f;
    const float v000 = gridValue(acc, base);
    const float v001 = gridValue(acc, base + int3(1, 0, 0));
    const float v010 = gridValue(acc, base + int3(0, 1, 0));
    const float v011 = gridValue(acc, base + int3(1, 1, 0));
    const float v100 = gridValue(acc, base + int3(0, 0, 1));
    const float v101 = gridValue(acc, base + int3(1, 0, 1));
    const float v110 = gridValue(acc, base + int3(0, 1, 1));
    const float v111 = gridValue(acc, base + int3(1, 1, 1));
    const float x00 = lerpf(v000, v001, w.x);
    const float x01 = lerpf(v010, v011, w.x);
    const float x10 = lerpf(v100, v101, w.x);
    const float x11 = lerpf(v110, v111, w.x);

    return lerpf(lerpf(x00, x01, w.y), lerpf(x10, x11, w.y), w.z);
}

// UtilityVolumeMarch.cpp's emptyUntil(): true with the t at which the ray leaves the inside of the empty tile p is in.
bool emptyUntil(inout pnanovdb_readaccessor_t acc, float3 origin, float3 direction, float3 p, out float leave)
{
    const int3 ijk = int3(floor(p));

    leave = 0.0;
    if (gridValue(acc, ijk) > 0.0)
        return false;

    const int dim = int(gridDim(acc, ijk));

    if (dim < 2)
        return false;

    const int3 tileOrigin = ijk & ~int3(dim - 1);

    if (any(ijk > tileOrigin + int3(dim - 2)))
        return false;

    float enter = -kInfinity;

    leave = kInfinity;
    return clipToBox(origin, direction, float3(tileOrigin), float3(tileOrigin + int3(dim - 1)), enter, leave);
}

float boxDensityAt(uint s, float3 p)
{
    const uint at = s * kSourceRows;
    const float4 emission = sources[at + kRowEmissionAmplitude];
    const float4 offset = sources[at + kRowOffsetFrequency];
    const int octaves = int((sourceWords[s].z >> kSourceOctavesShift) & 0xffu);

    return utilityFogNoiseDensity(sources[at + kRowBoundsMaxDensity].w, emission.w, offset.w, octaves, offset.x, offset.y, offset.z, p.x, p.y, p.z);
}
