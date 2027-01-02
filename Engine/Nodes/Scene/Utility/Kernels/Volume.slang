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
    // Non-zero when the id or depth AOVs are bound, for state to keep the sample that takes a ray past half opacity.
    uint records;
    uint padding;
};

// sourceLights[s * lightCount + l]: the light does not reach the source, or reaches it through no shadow grid.
static const uint kVolumeUnlit = 0xffffffffu;
static const uint kVolumeNoShadowGrid = 0x7fffffffu;
static const uint kCursorDone = 0xffffffffu;
static const uint kRandomVolumeJitter = 0xfffffff2u;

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
// Two per ray: the transmittance so far, 1 + the light a sample stopped at for want of a slot or 0, and whether it ended;
// then, in xyz, what all the sources have let through per channel, and in w whether any had an absorption colour, where
// the channels rather than T are what shows through.
[[vk::binding(12, 0)]] RWStructuredBuffer<uint4> state;
[[vk::binding(13, 0)]] RWStructuredBuffer<uint> cursors;
[[vk::binding(14, 0)]] RWStructuredBuffer<float4> volumeColor;
[[vk::binding(15, 0)]] RWStructuredBuffer<float> shadowRays;
[[vk::binding(16, 0)]] RWStructuredBuffer<float4> shadowContributions;
[[vk::binding(17, 0)]] RWStructuredBuffer<uint> shadowLights;
[[vk::binding(18, 0)]] RWStructuredBuffer<uint> live;
[[vk::push_constant]] ConstantBuffer<VolumeMarchParams> params;

#include "VolumeSampling.slang"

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
    bool anisotropic;
    bool absorbs;
};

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

// uniformSelfDepth() in UtilityVolumeMarch.cpp: a uniform box's optical depth from local toward the light sample.
bool uniformSelfDepth(uint s, float3 local, LightSample sample, out float depth)
{
    const uint at = s * kSourceRows;
    const float sigma = max(0.0, sources[at + kRowBoundsMaxDensity].w) * max(0.0, sources[at + kRowAlbedoDensity].w);

    depth = 0.0;
    if (!(sigma > 0.0))
        return false;

    float t0 = 0.0;
    float t1 = sample.distance;

    if (!clipToBox(local, affineVector(at + kRowWorldToLocal, sample.direction), sources[at + kRowBoundsMinStep].xyz, sources[at + kRowBoundsMaxDensity].xyz, t0, t1))
        return false;
    depth = sigma * (t1 - t0);

    return true;
}

// The part of the light toward s's sample that the source's own medium lets through.
float selfTransmittance(uint s, uint l, bool noisy, float3 local, LightSample sample)
{
    if (sourceWords[s].x == kNoVolumeGrid && !noisy) {
        float depth;

        return uniformSelfDepth(s, local, sample, depth) ? exp(-depth) : 1.0;
    }

    const uint grid = sourceLights[s * params.lightCount + l];

    return grid == kVolumeUnlit || grid == kVolumeNoShadowGrid ? 1.0 : shadowAt(grid, local);
}

// tintedSelfTransmittance() in UtilityVolumeMarch.cpp: a uniform box gives each channel exp(-k depth) from its depth.
float3 tintedSelfTransmittance(uint s, uint l, bool noisy, float3 local, LightSample sample, float3 extinction)
{
    if (sourceWords[s].x == kNoVolumeGrid && !noisy) {
        float depth;

        return uniformSelfDepth(s, local, sample, depth) ? exp(-depth * extinction) : float3(1.0);
    }

    return tintedShadow(selfTransmittance(s, l, noisy, local, sample), extinction);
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
    c.anisotropic = (words.z & kSourceAnisotropic) != 0;
    c.absorbs = (words.z & kSourceAbsorbing) != 0;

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

// Unlit, a ray takes only its medium's absorption and emission: it samples no light and queues no shadow ray, so
// the shadow slots, lights and shadow grids go unread.
// state[i].z: bit 0 that the ray's march ended, the bits above one more than the source of the sample that took the
// ray past half opacity, 0 for none yet; state[i].w that sample's distance along the ray, as a fraction of its tMax.
static const uint kStateEnded = 1u;
static const uint kStateCrossingShift = 1u;

// The transmittance the alpha and the crossing go by: T, or the channels' mean once a source tinted them.
float totalT(float T, float3 tint, bool tinted)
{
    return tinted ? (tint.x + tint.y + tint.z) * (1.0 / 3.0) : T;
}

uint4 crossed(uint4 st, float before, float after, uint source, float alongRay)
{
    if (params.records == 0 || (st.z >> kStateCrossingShift) != 0 || before < 0.5 || !(after < 0.5))
        return st;
    st.z |= (source + 1u) << kStateCrossingShift;
    st.w = asuint(alongRay);

    return st;
}

// One step's extinction, fade = exp(-tau) grey and left per channel. The per-channel transmittance is only kept once
// tinted, so grey volumes pay for T alone.
void attenuate(inout uint4 st, inout float T, inout float3 tint, bool tinted, float fade, float3 left, uint source, float alongRay)
{
    const float after = T * fade;

    st = crossed(st, totalT(T, tint, tinted), totalT(after, tint * left, tinted), source, alongRay);
    T = after;
    if (tinted)
        tint *= left;
}

[ForceInline]
void marchRay(uint id, bool lit)
{
    const uint count = params.count;

    if (id >= count)
        return;

    uint4 st = params.begin != 0 ? uint4(asuint(1.0), 0u, 0u, 0u) : state[2 * id];
    const uint4 tintState = params.begin != 0 ? uint4(asuint(1.0), asuint(1.0), asuint(1.0), 0u) : state[2 * id + 1];
    float3 tint = asfloat(tintState.xyz);
    bool tinted = tintState.w != 0u;
    float4 out = params.begin != 0 ? float4(0.0) : volumeColor[id];

    if (params.begin != 0) {
        for (uint s = 0; s < params.sourceCount; ++s)
            cursors[s * count + id] = 0u;
    }
    for (uint j = 0; lit && j < params.shadowSlots; ++j)
        writeShadow(j * count + id, float3(0.0), float3(0.0, 0.0, 1.0), -1.0, 0.0, float3(0.0), 0u);
    if ((st.z & kStateEnded) != 0) {
        state[2 * id] = st;
        volumeColor[id] = out;
        return;
    }

    const float3 o = float3(rays[kRayOriginX * count + id], rays[kRayOriginY * count + id], rays[kRayOriginZ * count + id]);
    const float3 d = float3(rays[kRayDirectionX * count + id], rays[kRayDirectionY * count + id], rays[kRayDirectionZ * count + id]);
    const float tMin = rays[kRayTMin * count + id];
    const float rayTMax = rays[kRayTMax * count + id];
    const float tMax = min(rayTMax, hitValues[kHitT * count + id]);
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
        if ((tinted ? max(tint.x, max(tint.y, tint.z)) : T) < params.cutoff) {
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
                float dark = kInfinity;

                skips = sources[at + kRowEmissionRange].z == 0.0 && emptyUntil(emissionAcc, cursor.emissionOrigin, cursor.emissionDirection, pe, dark);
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
        const bool resumed = lit && st.y != 0;
        const float3 extinction = cursor.absorbs ? sources[at + kRowExtinction].xyz : float3(1.0);

        // One exponential grey and one per channel serve the step's emission, scattering and extinction alike.
        const float fade = exp(-tau);
        const float3 left = cursor.absorbs ? exp(-tau * extinction) : float3(fade);

        if (cursor.absorbs && !tinted) {
            tint = float3(T);
            tinted = true;
        }

        if (cursor.emits && !resumed) {
            const uint4 words = sourceWords[s];
            const float field = cursor.emissionGrid != kNoVolumeGrid ? max(0.0, trilinear(emissionAcc, pe))
                : (words.z & kSourceEmissionFollowsDensity) != 0 ? max(0.0, density)
                : 1.0;
            const float through = T * segmentLength * ((tau > 1e-4) ? (1.0 - fade) / tau : 1.0 - 0.5 * tau);
            const float3 emission = sources[at + kRowEmissionAmplitude].xyz;
            float3 reach = float3(through);
            const float3 glow = (words.z & kSourceEmissionRamp) != 0 ? emissionRampColor(at, field) : float3(field);

            if (cursor.absorbs) {
                const float3 tauC = tau * extinction;

                reach = tint * segmentLength * float3(tauC.x > 1e-4 ? (1.0 - left.x) / tauC.x : 1.0 - 0.5 * tauC.x, tauC.y > 1e-4 ? (1.0 - left.y) / tauC.y : 1.0 - 0.5 * tauC.y,
                                                         tauC.z > 1e-4 ? (1.0 - left.z) / tauC.z : 1.0 - 0.5 * tauC.z);
            }
            out.x += reach.x * glow.x * emission.x;
            out.y += reach.y * glow.y * emission.y;
            out.z += reach.z * glow.z * emission.z;
        }
        if (!(tau > 0.0)) {
            cursors[s * count + id] = k + 1u;
            continue;
        }
        if (!lit) {
            cursors[s * count + id] = k + 1u;
            attenuate(st, T, tint, tinted, fade, left, s, t / rayTMax);
            continue;
        }

        const float segment = T * (1.0 - fade);
        const float3 absorbedWeight = cursor.absorbs ? select(extinction > float3(0.0), albedo / max(extinction, float3(1e-30)), float3(0.0)) * (tint * (float3(1.0) - left)) : float3(0.0);
        const float3 scatter = cursor.absorbs ? absorbedWeight * inverseFourPi : albedo * (segment * inverseFourPi);
        const float3 domes = sources[at + kRowDomes].xyz;

        if (!resumed && params.domeAmbient != 0 && any(domes > float3(0.0))) {
            const uint dim = sourceWords[s].w;
            const float dimmed = dim != kNoVolumeGrid ? shadowAt(dim, p) : 1.0;
            const float3 fromDomes = cursor.absorbs ? absorbedWeight * domes * tintedShadow(dimmed, extinction) : albedo * domes * (segment * dimmed);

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
                const float phase = cursor.anisotropic ? henyeyGreenstein(dot(sample.direction, d / worldLength), sources[at + kRowDomes].w) : 0.0;
                const float3 lightScatter = !cursor.anisotropic ? scatter : cursor.absorbs ? absorbedWeight * phase : albedo * (segment * phase);
                const float3 contribution = !cursor.absorbs ? sample.weight * lightScatter * (castsShadows ? selfTransmittance(s, l, cursor.noisy, p, sample) : 1.0)
                    : castsShadows ? sample.weight * lightScatter * tintedSelfTransmittance(s, l, cursor.noisy, p, sample, extinction)
                    : sample.weight * lightScatter;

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

        attenuate(st, T, tint, tinted, fade, left, s, t / rayTMax);
    }
    if (ended) {
        out.w = 1.0 - totalT(T, tint, tinted);
        st.z |= kStateEnded;
    } else {
        live[params.liveWord] = 1u;
    }
    st.x = asuint(T);
    state[2 * id] = st;
    state[2 * id + 1] = uint4(asuint(tint.x), asuint(tint.y), asuint(tint.z), tinted ? 1u : 0u);
    volumeColor[id] = out;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void utilityVolumeMarch(uint3 tid : SV_DispatchThreadID)
{
    marchRay(tid.x, true);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void utilityVolumeMarchUnlit(uint3 tid : SV_DispatchThreadID)
{
    marchRay(tid.x, false);
}
