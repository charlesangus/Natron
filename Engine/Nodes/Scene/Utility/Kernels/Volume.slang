// KernelVolumeMarchParams in UtilityKernels.h mirrors VolumeMarchParams. The march is
// UtilityVolumeMarch.cpp's utilityVolumeMarch() in float: the same sample positions, jitter, skips and light samples,
// the same sums in the same order. A dispatch carries each ray on from where the last one left it, until it has queued
// as many shadow rays as the batch has shadow slots or taken maxSamples samples; ShadeLights then adds what the occlusion
// pass lets through to volumeColor. WavefrontGpu dispatches it again while live says a ray goes on.

#define UTILITY_FOG_NOISE_SLANG
#include "FogNoise.h"

import UtilityTypes;
import Lights;
import nanovdbgrid;

struct VolumeMarchParams
{
    uint count;
    uint sourceCount;
    uint lightCount;
    uint shadowSlots;
    uint maxSamples;
    uint seed;
    uint begin;
    uint domeAmbient;
    uint pixelX;
    uint pixelY;
    uint width;
    uint liveWord;
    float stepRate;
    float cutoff;
    uint padding1;
    uint padding2;
};

// A source's float4 rows, as WavefrontGpu.cpp's volumeSourceRows() writes them.
static const uint kSourceRows = 12;
static const uint kRowWorldToLocal = 0;
static const uint kRowLocalToEmission = 3;
static const uint kRowBoundsMinStep = 6;
static const uint kRowBoundsMaxDensity = 7;
static const uint kRowAlbedoDensity = 8;
static const uint kRowEmissionAmplitude = 9;
static const uint kRowOffsetFrequency = 10;
static const uint kRowDomes = 11;

// sourceWords[s].z.
static const uint kSourceStepInWorld = 1u;
static const uint kSourceNoisy = 2u;
static const uint kSourceEmits = 4u;
static const uint kSourceEmissionFollowsDensity = 8u;
// A source whose density grid the device cannot read, kept so that the others keep their indices and light samples.
static const uint kSourceAbsent = 16u;
static const uint kSourceOctavesShift = 8u;

static const uint kNoVolumeGrid = 0xffffffffu;
// sourceLights[s * lightCount + l]: the light does not reach the source, or reaches it through no shadow grid.
static const uint kVolumeUnlit = 0xffffffffu;
static const uint kVolumeNoShadowGrid = 0x7fffffffu;
static const uint kCursorDone = 0xffffffffu;
static const uint kRandomVolumeJitter = 0xfffffff2u;
// PNanoVDB.h's PNANOVDB_GRID_TYPE_FLOAT, a macro the import of nanovdbgrid does not carry.
static const uint kGridTypeFloat = 1u;
static const float kInfinity = asfloat(0x7f800000u);

[[vk::binding(0, 0)]] StructuredBuffer<float> rays;
[[vk::binding(1, 0)]] StructuredBuffer<float> hitValues;
[[vk::binding(2, 0)]] StructuredBuffer<uint2> tableAddresses;
[[vk::binding(3, 0)]] StructuredBuffer<TextureBinding> textureBindings;
[[vk::binding(4, 0)]] StructuredBuffer<uint4> images;
[[vk::binding(5, 0)]] StructuredBuffer<LightRecord> lights;
[[vk::binding(6, 0)]] StructuredBuffer<float4> sources;
// Per source: the density grid's byte offset, the emission grid's, the flags and octaves, and the shadow grid that
// dims the domes' ambient light, each kNoVolumeGrid for none.
[[vk::binding(7, 0)]] StructuredBuffer<uint4> sourceWords;
[[vk::binding(8, 0)]] StructuredBuffer<uint> sourceLights;
// Three per shadow grid: its bounds' minimum and first value, its maximum, and its resolution.
[[vk::binding(9, 0)]] StructuredBuffer<uint4> shadowGrids;
[[vk::binding(10, 0)]] StructuredBuffer<float> shadowValues;
[[vk::binding(11, 0)]] RWStructuredBuffer<uint> grids;
// Per ray: the transmittance so far, 1 + the light a sample stopped at for want of a slot or 0, and whether it ended.
[[vk::binding(12, 0)]] RWStructuredBuffer<uint4> state;
[[vk::binding(13, 0)]] RWStructuredBuffer<uint> cursors;
[[vk::binding(14, 0)]] RWStructuredBuffer<float4> volumeColor;
[[vk::binding(15, 0)]] RWStructuredBuffer<float> shadowRays;
[[vk::binding(16, 0)]] RWStructuredBuffer<float4> shadowContributions;
[[vk::binding(17, 0)]] RWStructuredBuffer<uint> shadowLights;
[[vk::binding(18, 0)]] RWStructuredBuffer<uint> live;
[[vk::push_constant]] ConstantBuffer<VolumeMarchParams> params;

property FloatTable lightData
{
    get { return FloatTable(tableAddresses[kTableLightData]); }
}

property TexelTable texels
{
    get { return TexelTable(tableAddresses[kTableTexels]); }
}

struct Cursor
{
    float3 origin;
    float3 direction;
    float3 emissionOrigin;
    float3 emissionDirection;
    float t0;
    float t1;
    float dt;
    uint grid;
    uint emissionGrid;
    bool emits;
    bool noisy;
};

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

// utilityVolumeShadowAt(): the light a shadow grid lets through to the local point p.
float shadowAt(uint index, float3 p)
{
    const uint4 low = shadowGrids[3 * index];
    const uint4 high = shadowGrids[3 * index + 1];
    const uint4 n = shadowGrids[3 * index + 2];

    if (n.x < 2 || n.y < 2 || n.z < 2)
        return 1.0;

    const float3 lo = asfloat(low.xyz);
    const float3 hi = asfloat(high.xyz);
    uint3 base;
    float3 w;

    [unroll]
    for (uint axis = 0; axis < 3; ++axis) {
        const float extent = hi[axis] - lo[axis];
        const float last = float(n[axis] - 1);
        const float x = extent > 0.0 ? min(last, max(0.0, (p[axis] - lo[axis]) / extent * last)) : 0.0;
        const uint i = min(uint(x), n[axis] - 2);

        base[axis] = i;
        w[axis] = x - float(i);
    }

    const uint dy = n.x;
    const uint dz = n.x * n.y;
    const uint v = low.w + (base.z * n.y + base.y) * n.x + base.x;
    const float x00 = lerpf(shadowValues[v], shadowValues[v + 1], w.x);
    const float x01 = lerpf(shadowValues[v + dy], shadowValues[v + dy + 1], w.x);
    const float x10 = lerpf(shadowValues[v + dz], shadowValues[v + dz + 1], w.x);
    const float x11 = lerpf(shadowValues[v + dz + dy], shadowValues[v + dz + dy + 1], w.x);

    return lerpf(lerpf(x00, x01, w.y), lerpf(x10, x11, w.y), w.z);
}

float boxDensityAt(uint s, float3 p)
{
    const uint at = s * kSourceRows;
    const float4 emission = sources[at + kRowEmissionAmplitude];
    const float4 offset = sources[at + kRowOffsetFrequency];
    const int octaves = int((sourceWords[s].z >> kSourceOctavesShift) & 0xffu);

    return utilityFogNoiseDensity(sources[at + kRowBoundsMaxDensity].w, emission.w, offset.w, octaves, offset.x, offset.y, offset.z, p.x, p.y, p.z);
}

// The part of the light toward s's sample that the source's own medium lets through.
float selfTransmittance(uint s, uint l, bool noisy, float3 local, LightSample sample)
{
    const uint at = s * kSourceRows;
    const uint4 words = sourceWords[s];

    if (words.x == kNoVolumeGrid && !noisy) {
        const float sigma = max(0.0, sources[at + kRowBoundsMaxDensity].w) * max(0.0, sources[at + kRowAlbedoDensity].w);

        if (!(sigma > 0.0))
            return 1.0;

        float t0 = 0.0;
        float t1 = sample.distance;

        if (!clipToBox(local, affineVector(at + kRowWorldToLocal, sample.direction), sources[at + kRowBoundsMinStep].xyz, sources[at + kRowBoundsMaxDensity].xyz, t0, t1))
            return 1.0;
        return exp(-sigma * (t1 - t0));
    }

    const uint grid = sourceLights[s * params.lightCount + l];

    return grid == kVolumeUnlit || grid == kVolumeNoShadowGrid ? 1.0 : shadowAt(grid, local);
}

bool openCursor(uint s, float3 o, float3 d, float tMin, float tMax, float worldLength, out Cursor c)
{
    const uint at = s * kSourceRows;
    const uint4 words = sourceWords[s];

    c.origin = affinePoint(at + kRowWorldToLocal, o);
    c.direction = affineVector(at + kRowWorldToLocal, d);
    c.emissionOrigin = float3(0.0);
    c.emissionDirection = float3(0.0);
    c.t0 = tMin;
    c.t1 = tMax;
    c.dt = 0.0;
    c.grid = words.x;
    c.emissionGrid = kNoVolumeGrid;
    c.emits = (words.z & kSourceEmits) != 0;
    c.noisy = (words.z & kSourceNoisy) != 0;

    const float localLength = length(c.direction);

    if ((words.z & kSourceAbsent) != 0 || !(localLength > 0.0) || !clipToBox(c.origin, c.direction, sources[at + kRowBoundsMinStep].xyz, sources[at + kRowBoundsMaxDensity].xyz, c.t0, c.t1))
        return false;
    c.dt = params.stepRate * sources[at + kRowBoundsMinStep].w / ((words.z & kSourceStepInWorld) != 0 ? worldLength : localLength);
    if (words.y != kNoVolumeGrid && c.emits) {
        c.emissionGrid = words.y;
        c.emissionOrigin = affinePoint(at + kRowLocalToEmission, c.origin);
        c.emissionDirection = affineVector(at + kRowLocalToEmission, c.direction);
    }
    return c.grid != kNoVolumeGrid || sources[at + kRowBoundsMaxDensity].w > 0.0 || c.emits;
}

void writeShadow(uint slot, float3 origin, float3 direction, float tMax, float time, float3 contribution, uint light)
{
    const uint n = params.shadowSlots * params.count;

    shadowRays[kRayOriginX * n + slot] = origin.x;
    shadowRays[kRayOriginY * n + slot] = origin.y;
    shadowRays[kRayOriginZ * n + slot] = origin.z;
    shadowRays[kRayDirectionX * n + slot] = direction.x;
    shadowRays[kRayDirectionY * n + slot] = direction.y;
    shadowRays[kRayDirectionZ * n + slot] = direction.z;
    shadowRays[kRayTMin * n + slot] = 0.0;
    shadowRays[kRayTMax * n + slot] = tMax;
    shadowRays[kRayTime * n + slot] = time;
    shadowRays[kRayFromInstance * n + slot] = packRayFrom(kNoHit);
    shadowRays[kRayFromPrimitive * n + slot] = packRayFrom(kNoHit);
    shadowContributions[slot] = float4(contribution, 0.0);
    shadowLights[slot] = light;
}

bool finite3(float3 v)
{
    return !any(isnan(v)) && !any(isinf(v));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void utilityVolumeMarch(uint3 tid : SV_DispatchThreadID)
{
    const uint id = tid.x;
    const uint count = params.count;

    if (id >= count)
        return;

    uint4 st = params.begin != 0 ? uint4(asuint(1.0), 0u, 0u, 0u) : state[id];
    float4 out = params.begin != 0 ? float4(0.0) : volumeColor[id];

    if (params.begin != 0) {
        for (uint s = 0; s < params.sourceCount; ++s)
            cursors[s * count + id] = 0u;
    }
    for (uint j = 0; j < params.shadowSlots; ++j)
        writeShadow(j * count + id, float3(0.0), float3(0.0, 0.0, 1.0), -1.0, 0.0, float3(0.0), 0u);
    if (st.z != 0) {
        state[id] = st;
        volumeColor[id] = out;
        return;
    }

    const float3 o = float3(rays[kRayOriginX * count + id], rays[kRayOriginY * count + id], rays[kRayOriginZ * count + id]);
    const float3 d = float3(rays[kRayDirectionX * count + id], rays[kRayDirectionY * count + id], rays[kRayDirectionZ * count + id]);
    const float tMin = rays[kRayTMin * count + id];
    const float tMax = min(rays[kRayTMax * count + id], hitValues[kHitT * count + id]);
    const float worldLength = length(d);
    const float time = rays[kRayTime * count + id];
    float T = asfloat(st.x);
    bool ended = !(tMin < tMax) || !(worldLength > 0.0) || params.sourceCount == 0 || !(params.stepRate > 0.0);

    const uint pixelX = params.pixelX + id % params.width;
    const uint pixelY = params.pixelY + id / params.width;
    const uint pixel = (pixelY << 16) ^ pixelX;
    const float jitter = lightRandom(pixel, kRandomVolumeJitter, params.seed).x;
    const float inverseFourPi = 1.0 / (4.0 * 3.14159265358979);
    uint slot = 0;
    uint samples = 0;
    bool full = false;

    while (!ended && !full && samples < params.maxSamples) {
        if (T < params.cutoff) {
            ended = true;
            break;
        }
        ++samples;

        uint next = kCursorDone;
        float nextT = 0.0;
        Cursor cursor;

        for (uint s = 0; s < params.sourceCount; ++s) {
            const uint k = cursors[s * count + id];

            if (k == kCursorDone)
                continue;

            Cursor c;

            if (!openCursor(s, o, d, tMin, tMax, worldLength, c)) {
                cursors[s * count + id] = kCursorDone;
                continue;
            }

            const float t = c.t0 + (float(k) + jitter) * c.dt;

            if (next == kCursorDone || t < nextT) {
                next = s;
                nextT = t;
                cursor = c;
            }
        }
        if (next == kCursorDone) {
            ended = true;
            break;
        }

        const uint s = next;
        const uint at = s * kSourceRows;
        const uint k = cursors[s * count + id];
        const float t = nextT;

        if (!(t < cursor.t1)) {
            cursors[s * count + id] = kCursorDone;
            continue;
        }

        const float3 p = cursor.origin + t * cursor.direction;
        const float3 pe = cursor.emissionGrid != kNoVolumeGrid ? affinePoint(at + kRowLocalToEmission, p) : float3(0.0);
        float density = sources[at + kRowBoundsMaxDensity].w;
        pnanovdb_readaccessor_t acc;
        pnanovdb_readaccessor_t emissionAcc;

        if (cursor.grid != kNoVolumeGrid)
            acc = nanoVdbAccessor(grids, cursor.grid);
        if (cursor.emissionGrid != kNoVolumeGrid)
            emissionAcc = nanoVdbAccessor(grids, cursor.emissionGrid);
        if (cursor.grid != kNoVolumeGrid || cursor.emissionGrid != kNoVolumeGrid) {
            bool skips = false;
            float leave = kInfinity;

            if (cursor.grid != kNoVolumeGrid)
                skips = emptyUntil(acc, cursor.origin, cursor.direction, p, leave);
            else if (!(density > 0.0))
                skips = true;
            if (skips && cursor.emissionGrid != kNoVolumeGrid) {
                float dark;

                skips = emptyUntil(emissionAcc, cursor.emissionOrigin, cursor.emissionDirection, pe, dark);
                leave = min(leave, dark);
            } else if (skips && cursor.emits) {
                skips = false;
            }
            if (skips) {
                const float skipTo = ceil((leave - cursor.t0) / cursor.dt - jitter);

                cursors[s * count + id] = max(k + 1u, skipTo > 0.0 ? uint(skipTo) : 0u);
                continue;
            }
            if (cursor.grid != kNoVolumeGrid)
                density = trilinear(acc, p);
        }
        if (cursor.noisy)
            density = boxDensityAt(s, p);

        const float from = k == 0 ? cursor.t0 : t - 0.5 * cursor.dt;
        const float to = (t + cursor.dt < cursor.t1) ? t + 0.5 * cursor.dt : cursor.t1;
        const float4 albedoDensity = sources[at + kRowAlbedoDensity];
        const float3 albedo = albedoDensity.xyz;
        const float sigma = max(0.0, density) * max(0.0, albedoDensity.w);
        const float segmentLength = (to - from) * worldLength;
        const float tau = sigma * segmentLength;
        const bool resumed = st.y != 0;

        if (cursor.emits && !resumed) {
            const uint4 words = sourceWords[s];
            const float field = cursor.emissionGrid != kNoVolumeGrid ? max(0.0, trilinear(emissionAcc, pe))
                : (words.z & kSourceEmissionFollowsDensity) != 0 ? max(0.0, density)
                : 1.0;
            const float through = T * segmentLength * ((tau > 1e-4) ? (1.0 - exp(-tau)) / tau : 1.0 - 0.5 * tau);
            const float3 emission = sources[at + kRowEmissionAmplitude].xyz;

            out.x += through * field * emission.x;
            out.y += through * field * emission.y;
            out.z += through * field * emission.z;
        }
        if (!(tau > 0.0)) {
            cursors[s * count + id] = k + 1u;
            continue;
        }

        const float segment = T * (1.0 - exp(-tau));
        const float3 scatter = albedo * (segment * inverseFourPi);
        const float3 domes = sources[at + kRowDomes].xyz;

        if (!resumed && params.domeAmbient != 0 && any(domes > float3(0.0))) {
            const uint dim = sourceWords[s].w;
            const float3 fromDomes = albedo * domes * (segment * (dim != kNoVolumeGrid ? shadowAt(dim, p) : 1.0));

            if (finite3(fromDomes))
                out.xyz += fromDomes;
        }
        if (any(scatter > float3(0.0))) {
            const float3 position = o + t * d;
            const uint seed = params.seed ^ ((k + 1u) * 0x27d4eb2fu) ^ (s * 0x165667b1u);

            for (uint l = resumed ? st.y - 1u : 0u; l < params.lightCount; ++l) {
                const LightRecord light = lights[l];

                if (light.kind.x == kLightDome || sourceLights[s * params.lightCount + l] == kVolumeUnlit)
                    continue;

                const LightSample sample = sampleLight(light, lightData, textureBindings, images, texels, position, float3(0.0, 0.0, 1.0), lightRandom(pixel, l, seed));
                const bool castsShadows = (light.kind.y & kLightCastsShadows) != 0;
                const float3 contribution = sample.weight * scatter * (castsShadows ? selfTransmittance(s, l, cursor.noisy, p, sample) : 1.0);

                if (!any(contribution > float3(0.0)) || !finite3(contribution))
                    continue;
                if (!castsShadows) {
                    out.xyz += contribution;
                    continue;
                }
                if (slot == params.shadowSlots) {
                    st.y = l + 1u;
                    full = true;
                    break;
                }
                writeShadow(slot * count + id, position, sample.direction, sample.distance >= kLightAtInfinity ? kLightAtInfinity : sample.distance * (1.0 - 1e-4), time,
                            contribution, l);
                ++slot;
            }
        }
        if (full)
            break;
        st.y = 0u;
        cursors[s * count + id] = k + 1u;
        T *= exp(-tau);
    }
    if (ended) {
        out.w = 1.0 - T;
        st.z = 1u;
    } else {
        live[params.liveWord] = 1u;
    }
    st.x = asuint(T);
    state[id] = st;
    volumeColor[id] = out;
}
