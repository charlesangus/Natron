import UtilityTypes;
import Texture;
import PreviewSurface;
import Project3D;
import Lights;
import Surface;
import AovData;

// KernelShadeParams in UtilityKernels.h mirrors this. projection holds the row-vector projection terms
// that decide clip z and w from view z: clip z = A * z + B, clip w = C * z + D. pixelFootprint holds a
// pixel's world width on the near plane and on the far plane. lighting: the first light this pass
// samples, how many it samples, the 32-bit words per link mask, and the scene's light count. pixels: the
// frame position of the first hit's pixel, the width of the rows the hits cover, and the sample seed.
// bounce: the bounce the pass shades, 0 for camera rays; the bounces the frame traces in all; the most
// a path takes by reflection and by refraction. aovs: the bits, at the kAov indices of AovData.slang,
// of the AOVs in aovOut, the same at every bounce. aovLayout: the camera rays aovOut holds, which every
// bounce writes at its path's pixel; the light group planes after the AOVs; the plane emission and
// surfaces that show themselves go to, or kNoLightGroup; when aovLayout.w is nonzero, the primId and instanceId of each hit follow
// those planes, a float of each per camera ray. deep.x: nonzero for a deep frame, whose camera rays go on
// through the surfaces that do not end them, each hit being a fragment DeepBins.slang records. deep.y:
// nonzero for a deep frame of opacity only, whose camera rays sample no lights and bounce off nothing,
// going on only through the surfaces that do not end them.
struct ShadeParams
{
    float4 projection;
    float viewZAtNear;
    float viewZAtFar;
    uint count;
    uint aovs;
    float4 pixelFootprint;
    uint4 lighting;
    uint4 pixels;
    uint4 bounce;
    uint4 aovLayout;
    uint4 deep;
};

[[vk::binding(0, 0)]] StructuredBuffer<float> rays;
[[vk::binding(1, 0)]] StructuredBuffer<float> hitSurface;
[[vk::binding(2, 0)]] StructuredBuffer<uint> hitIds;
// The addresses of the tables at the kTable slots.
[[vk::binding(3, 0)]] StructuredBuffer<uint2> tableAddresses;
[[vk::binding(4, 0)]] RWStructuredBuffer<float4> colorOut;
[[vk::binding(5, 0)]] RWStructuredBuffer<float> depthOut;
[[vk::binding(6, 0)]] RWStructuredBuffer<int> primIdOut;
[[vk::binding(7, 0)]] RWStructuredBuffer<int> instanceIdOut;
[[vk::binding(8, 0)]] StructuredBuffer<MaterialRecord> materials;
[[vk::binding(9, 0)]] StructuredBuffer<TextureBinding> textureBindings;
[[vk::binding(10, 0)]] StructuredBuffer<uint4> images;
[[vk::binding(11, 0)]] StructuredBuffer<ProjectionRecord> projections;
[[vk::binding(12, 0)]] StructuredBuffer<LightRecord> lights;
// One shadow ray per hit per light of the pass, light-major: nine arrays of lightBatch * count values.
[[vk::binding(13, 0)]] RWStructuredBuffer<float> shadowRays;
// What each shadow ray's light adds to its pixel when the ray is not blocked, premultiplied.
[[vk::binding(14, 0)]] RWStructuredBuffer<float4> shadowContributions;
[[vk::binding(15, 0)]] RWStructuredBuffer<uint> shadowLights;
// After the first bounce, what each ray's path carries.
[[vk::binding(16, 0)]] StructuredBuffer<PathState> paths;
// Each ray's continuation, count rays in nine arrays with a negative tMax where the path ends, and what
// it carries; written only when a bounce follows this one.
[[vk::binding(17, 0)]] RWStructuredBuffer<float> nextRays;
[[vk::binding(18, 0)]] RWStructuredBuffer<PathState> nextPaths;
// Per bounce, set to 1 when the bounce queues any path that goes on, which the host reads to stop
// tracing once no path is left. Every writer stores the same value, so the race between them is benign.
[[vk::binding(19, 0)]] RWStructuredBuffer<uint> liveBounces;
// The camera rays' data AOVs, as aovStart() lays them out.
[[vk::binding(20, 0)]] RWStructuredBuffer<float> aovOut;
// The frame's camera, as wavefrontCameraRows() lays it out: the world-to-view transform in rows that take
// a column vector, then what motionFwd and motionBwd measure between.
[[vk::binding(21, 0)]] StructuredBuffer<float4> cameraRows;
// Per shadow ray, two rows for ShadeLights to split its light by lobe and group: its unshadowed light and
// the kPath lobe of its path, with its group's plane plus one above the low two bits; then the diffuse
// part of that light and the pixel. Written only when the lighting AOVs are bound.
[[vk::binding(22, 0)]] RWStructuredBuffer<uint4> shadowLobes;
// Per light, the light group plane its light goes to, or kNoLightGroup.
[[vk::binding(23, 0)]] StructuredBuffer<uint> lightGroupPlanes;
[[vk::push_constant]] ConstantBuffer<ShadeParams> params;

property GeometryTable geometries { get { return GeometryTable(tableAddresses[kTableGeometries]); } }
property Float4Table colors { get { return Float4Table(tableAddresses[kTableColors]); } }
property IntTable triangles { get { return IntTable(tableAddresses[kTableTriangles]); } }
property IntTable instanceIds { get { return IntTable(tableAddresses[kTableInstanceIds]); } }
property Float4Table points { get { return Float4Table(tableAddresses[kTablePoints]); } }
property Float4Table instanceTransforms { get { return Float4Table(tableAddresses[kTableInstanceTransforms]); } }
property Float2Table sts { get { return Float2Table(tableAddresses[kTableSts]); } }
// GeometryRecord::normalBinding indexes these; w is unused.
property Float4Table normals { get { return Float4Table(tableAddresses[kTableNormals]); } }
property FloatTable lightData { get { return FloatTable(tableAddresses[kTableLightData]); } }
// Per instance, the light-link mask then the shadow-link mask, lighting.z words each; bit l is light l.
property UintTable linkMasks { get { return UintTable(tableAddresses[kTableLinkMasks]); } }
property Float4Table texels { get { return Float4Table(tableAddresses[kTableTexels]); } }
property UintTable instanceMotion { get { return UintTable(tableAddresses[kTableInstanceMotion]); } }
property Float4Table motionRows { get { return Float4Table(tableAddresses[kTableMotionRows]); } }
property Float4Table primvars { get { return Float4Table(tableAddresses[kTablePrimvars]); } }

static const float4 kUnsupportedColor = float4(1.0, 0.0, 1.0, 1.0);
// lightRandom()'s light numbers for what is not a light: choosing a hit's continuation and drawing its
// direction.
static const uint kRandomLobeChoice = 0xfffffff0u;
static const uint kRandomLobeSample = 0xfffffff1u;
// The kinds of continuation, for the depth each counts against.
static const uint kBounceReflection = 0;
static const uint kBounceRefraction = 1;
static const uint kBounceStraight = 2;

// Window depth, the convention the host reads every delegate's depth AOV in: 0 at the near plane, 1 at
// the far plane, through the camera's projection. View z is linear along a ray, projected depth is not.
float windowDepth(float alongRay)
{
    const float viewZ = params.viewZAtNear + alongRay * (params.viewZAtFar - params.viewZAtNear);
    const float clipZ = params.projection.x * viewZ + params.projection.y;
    const float clipW = params.projection.z * viewZ + params.projection.w;

    return 0.5 * clipZ / clipW + 0.5;
}

float3 colorInput(MaterialRecord material, uint slot, float3 constant, bool hasSt, float2 st, float footprint)
{
    const int binding = textureOf(material, slot);
    return binding == kNoTexture ? constant : readTexture(textureBindings, images, texels, binding, hasSt, st, footprint).xyz;
}

float floatInput(MaterialRecord material, uint slot, float constant, bool hasSt, float2 st, float footprint)
{
    const int binding = textureOf(material, slot);
    return binding == kNoTexture ? constant : readTexture(textureBindings, images, texels, binding, hasSt, st, footprint).x;
}

// The pixel's width where the ray meets the surface, at alongRay of the way from the near plane to the
// far plane.
float pixelWidth(float alongRay)
{
    return lerp(params.pixelFootprint.x, params.pixelFootprint.y, alongRay);
}

PathState pathOf(uint index)
{
    if (params.bounce.x == 0) {
        PathState path;
        path.throughput = float4(1.0, 1.0, 1.0, 1.0);
        path.counters = uint4(index, 0, 0, 0);
        return path;
    }
    return paths[index];
}

uint bouncesOf(PathState path)
{
    return path.counters.y & 0xffffu;
}

uint lobeOf(PathState path)
{
    return (path.counters.y >> 16) & kDeepLobeMask;
}

// Whether a ray is still on its camera ray of a deep frame, rather than bouncing off the surface that ended it.
bool onDeepChain(PathState path)
{
    return params.deep.x != 0 && (path.counters.y >> kDeepSlotShift) == 0;
}

// Whether the frame is a deep one of opacity only, which needs nothing past where its camera rays stop.
bool opacityOnly()
{
    return params.deep.x != 0 && params.deep.y != 0;
}

// Every bounce draws its own light samples and directions.
uint bounceSeed()
{
    return params.pixels.w ^ (params.bounce.x * 0x632be5abu);
}

uint pixelKey(PathState path)
{
    const uint index = path.counters.x;
    const uint pixelX = params.pixels.x + index % params.pixels.z;
    const uint pixelY = params.pixels.y + index / params.pixels.z;

    return (pixelY << 16) ^ pixelX;
}

bool writesContinuations()
{
    return params.lighting.x == 0 && params.bounce.x < params.bounce.y;
}

// Whether the path may still reflect, which is then how it sees the dome's specular highlights.
bool mayReflect(PathState path)
{
    return bouncesOf(path) < params.bounce.y && path.counters.z < params.bounce.z;
}

// A ray's bounces and shadow rays go on at its time.
float rayTime(uint index)
{
    return rays[kRayTime * params.count + index];
}

void writeContinuation(uint index, float3 origin, float3 direction, float tMax, PathState path)
{
    const uint n = params.count;

    nextRays[kRayOriginX * n + index] = origin.x;
    nextRays[kRayOriginY * n + index] = origin.y;
    nextRays[kRayOriginZ * n + index] = origin.z;
    nextRays[kRayDirectionX * n + index] = direction.x;
    nextRays[kRayDirectionY * n + index] = direction.y;
    nextRays[kRayDirectionZ * n + index] = direction.z;
    nextRays[kRayTMin * n + index] = 0.0;
    nextRays[kRayTMax * n + index] = tMax;
    nextRays[kRayTime * n + index] = rayTime(index);
    nextPaths[index] = path;
}

void endPath(uint index, PathState path)
{
    if (writesContinuations())
        writeContinuation(index, float3(0.0), float3(0.0, 0.0, 1.0), -1.0, path);
}

bool splitsLighting()
{
    return (params.aovs & kLightingAovs) != 0 || params.aovLayout.y != 0;
}

void addLighting(uint aov, uint pixel, float3 value)
{
    if (!aovWanted(params.aovs, aov))
        return;

    const uint at = aovStart(params.aovs, aov, params.aovLayout.x) + 3 * pixel;

    aovOut[at] += value.x;
    aovOut[at + 1] += value.y;
    aovOut[at + 2] += value.z;
}

void addLightGroup(uint plane, uint pixel, float3 value)
{
    if (plane >= params.aovLayout.y)
        return;

    const uint at = lightGroupStart(params.aovs, plane, params.aovLayout.x) + 3 * pixel;

    aovOut[at] += value.x;
    aovOut[at + 1] += value.y;
    aovOut[at + 2] += value.z;
}

void clearLighting(uint pixel)
{
    const uint rays = params.aovLayout.x;

    for (uint aov = kAovDiffuse; aov <= kAovShadow; ++aov) {
        if (aovWanted(params.aovs, aov)) {
            const uint at = aovStart(params.aovs, aov, rays) + 3 * pixel;
            aovOut[at] = 0.0;
            aovOut[at + 1] = 0.0;
            aovOut[at + 2] = 0.0;
        }
    }
    for (uint plane = 0; plane < params.aovLayout.y; ++plane) {
        const uint at = lightGroupStart(params.aovs, plane, rays) + 3 * pixel;
        aovOut[at] = 0.0;
        aovOut[at + 1] = 0.0;
        aovOut[at + 2] = 0.0;
    }
}

// Light a path sees leave a surface or the background, which reaches the pixel with no light sampled.
void addEmitted(PathState path, float3 value, uint plane)
{
    if (!splitsLighting())
        return;

    const float3 carried = path.throughput.xyz * value;

    addLighting(emittedAov(lobeOf(path)), path.counters.x, carried);
    addLightGroup(plane, path.counters.x, carried);
}

// Camera rays write the pixel; later bounces add to it what their path carries.
void addColor(uint index, PathState path, float4 value)
{
    if (params.bounce.x == 0)
        colorOut[index] = value;
    else
        colorOut[index] += float4(path.throughput.xyz * value.xyz, path.throughput.w * value.w);
}

void writeShadowRay(uint slot, uint light, float3 origin, float3 direction, float tMax, float3 contribution, float3 diffuse, PathState path)
{
    const uint n = params.lighting.y * params.count;

    shadowRays[kRayOriginX * n + slot] = origin.x;
    shadowRays[kRayOriginY * n + slot] = origin.y;
    shadowRays[kRayOriginZ * n + slot] = origin.z;
    shadowRays[kRayDirectionX * n + slot] = direction.x;
    shadowRays[kRayDirectionY * n + slot] = direction.y;
    shadowRays[kRayDirectionZ * n + slot] = direction.z;
    shadowRays[kRayTMin * n + slot] = 0.0;
    shadowRays[kRayTMax * n + slot] = tMax;
    shadowRays[kRayTime * n + slot] = rayTime(slot % params.count);
    shadowContributions[slot] = float4(contribution, 0.0);
    shadowLights[slot] = light;
    if (!splitsLighting())
        return;

    const uint plane = light < params.lighting.w ? lightGroupPlanes[light] : kNoLightGroup;
    const uint tag = lobeOf(path) | ((plane == kNoLightGroup ? 0u : plane + 1) << 2);

    shadowLobes[2 * slot] = uint4(asuint(contribution), tag);
    shadowLobes[2 * slot + 1] = uint4(asuint(diffuse), path.counters.x);
}

// A shadow ray the tracers skip, so the contribution is added unblocked.
void writeUnshadowed(uint slot, uint light, float3 contribution, float3 diffuse, PathState path)
{
    writeShadowRay(slot, light, float3(0.0), float3(0.0, 0.0, 1.0), -1.0, contribution, diffuse, path);
}

void writeNoShadows(uint index, PathState path)
{
    for (uint j = 0; j < params.lighting.y; ++j)
        writeUnshadowed(j * params.count + index, params.lighting.x + j, float3(0.0), float3(0.0), path);
}

bool linked(uint instance, uint light, uint mask)
{
    const uint words = params.lighting.z;

    return ((linkMasks[(2 * instance + mask) * words + light / 32] >> (light % 32)) & 1) != 0;
}

// Whether what goes through the surface bends at it, rather than going on straight.
bool refracts(PreviewSurfaceSample surface)
{
    return !surface.opacityPresence && surface.ior > 0.0 && bendsLight(surface.ior);
}

// One sample of each of the pass's lights, each queued with the shadow ray that decides whether it
// arrives.
void sampleLights(uint index, PathState path, uint instance, PreviewSurfaceSample surface, float3 position, float3 geometric, float3 toViewer)
{
    if (params.lighting.y == 0)
        return;

    const uint pixel = pixelKey(path);
    const uint seed = bounceSeed();
    const bool domeSpecular = !mayReflect(path);
    const float transmissive = refracts(surface) ? 1.0 - saturate(surface.opacity) : 0.0;
    const float3 scaled = abs(position);
    const float offset = 1e-4 * max(1.0, max(scaled.x, max(scaled.y, scaled.z)));
    // Past a bend the whole light goes to the bend's lobe.
    const bool splitDiffuse = lobeOf(path) == kPathDirect && (aovWanted(params.aovs, kAovDiffuse) || aovWanted(params.aovs, kAovSpecular));

    for (uint j = 0; j < params.lighting.y; ++j) {
        const uint l = params.lighting.x + j;
        const uint slot = j * params.count + index;

        if (l >= params.lighting.w || !linked(instance, l, 0)) {
            writeUnshadowed(slot, l, float3(0.0), float3(0.0), path);
            continue;
        }

        const LightRecord light = lights[l];
        const LightSample s = sampleLight(light, lightData, textureBindings, images, texels, position, surface.normal, lightRandom(pixel, l, seed));
        const bool specular = domeSpecular || light.kind.x != kLightDome;
        float3 lobes = evaluatePreviewSurfaceLobes(surface, toViewer, s.direction, specular) * surface.opacity;
        if (specular && transmissive > 0.0)
            lobes += transmissive * evaluateDielectricSpecular(surface, toViewer, s.direction);
        const float3 contribution = s.weight * lobes * path.throughput.xyz;

        if (!any(contribution > float3(0.0)) || any(isnan(contribution)) || any(isinf(contribution))) {
            writeUnshadowed(slot, l, float3(0.0), float3(0.0), path);
            continue;
        }

        const float3 diffuse = splitDiffuse ? s.weight * evaluatePreviewSurfaceLobes(surface, toViewer, s.direction, false) * surface.opacity * path.throughput.xyz : float3(0.0);

        if ((light.kind.y & kLightCastsShadows) == 0) {
            writeUnshadowed(slot, l, contribution, diffuse, path);
            continue;
        }

        const float3 origin = position + (dot(geometric, s.direction) >= 0.0 ? offset : -offset) * geometric;
        const float tMax = s.distance >= kLightAtInfinity ? kLightAtInfinity : s.distance * (1.0 - 1e-4);

        writeShadowRay(slot, l, origin, s.direction, tMax, contribution, diffuse, path);
    }
}

void writeAov(uint aov, uint index, float3 value)
{
    if (!aovWanted(params.aovs, aov))
        return;

    const uint components = aovComponents(aov);
    const uint at = aovStart(params.aovs, aov, params.aovLayout.x) + index * components;

    aovOut[at] = value.x;
    if (components > 1)
        aovOut[at + 1] = value.y;
    if (components > 2)
        aovOut[at + 2] = value.z;
}

// Where nothing shows the pixel takes the film's clear values, as a miss leaves them.
void writeNothing(uint index)
{
    colorOut[index] = float4(0.0, 0.0, 0.0, 0.0);
    depthOut[index] = 1.0;
    primIdOut[index] = -1;
    instanceIdOut[index] = -1;
    if (params.aovs != 0) {
        for (uint aov = 0; aov < 32; ++aov)
            writeAov(aov, index, float3(aovCleared(aov)));
    }
    if (params.aovLayout.y != 0)
        clearLighting(index);
}

float3 toView(float3 world, float w)
{
    const float4 p = float4(world, w);
    return float3(dot(cameraRows[0], p), dot(cameraRows[1], p), dot(cameraRows[2], p));
}

// The hit's point on its surface at a shutter time, which moves with its instance and its points.
float3 surfaceAt(GeometryRecord geometry, uint instance, uint primitive, float u, float v, float time)
{
    const InstanceFrame frame = instanceFrame(instanceTransforms, instanceMotion, motionRows, instance, time);
    float3 p0;
    float3 p1;
    float3 p2;

    triangleCorners(points, triangles, geometry, primitive, time, frame.o0, frame.o1, frame.o2, frame.o3, p0, p1, p2);

    return (1.0 - u - v) * p0 + u * p1 + v * p2;
}

// A world position through one of the cameras at cameraRows[row]; false behind it.
bool onScreen(uint row, float3 world, out float2 screen)
{
    const float4 p = float4(world, 1.0);
    const float w = dot(cameraRows[row + 2], p);

    screen = float2(0.0);
    if (!(w > 0.0))
        return false;
    screen = float2(dot(cameraRows[row], p), dot(cameraRows[row + 1], p)) / w;

    return true;
}

// motionFwd for which = 0 and motionBwd for 1. A point behind either camera has no vector.
float2 motionVector(uint which, GeometryRecord geometry, uint instance, uint primitive, float u, float v)
{
    const float4 times = cameraRows[4];
    const float2 scale = which == 0 ? cameraRows[5].xy : cameraRows[5].zw;

    if (all(scale == float2(0.0)))
        return float2(0.0);

    const float from = which == 0 ? times.x : times.z;
    const float to = which == 0 ? times.y : times.w;
    const uint row = 6 + which * 6;
    float2 start;
    float2 end;

    if (!onScreen(row, surfaceAt(geometry, instance, primitive, u, v, from), start) || !onScreen(row + 3, surfaceAt(geometry, instance, primitive, u, v, to), end))
        return float2(0.0);

    return (end - start) * scale;
}

// The camera rays' data AOVs at a hit. shading is the normal the surface was shaded with, when it had one.
void writeDataAovs(uint index, GeometryRecord geometry, uint instance, uint primitive, float u, float v, float time, InstanceFrame frame,
                   float3 position, float3 geometric, bool hasShading, float3 shading, float3 albedo)
{
    const uint mask = params.aovs;
    const float3 eye = toView(position, 1.0);

    writeAov(kAovZlinear, index, float3(-eye.z));
    writeAov(kAovZdistance, index, float3(length(eye)));
    writeAov(kAovP, index, position);
    writeAov(kAovPeye, index, eye);
    writeAov(kAovNg, index, geometric);
    if (aovWanted(mask, kAovN) || aovWanted(mask, kAovNeye)) {
        const float3 normal = hasShading ? shading : shadingNormal(surfaceNormal(normals, triangles, geometry, primitive, u, v, time), frame.w0, frame.w1, frame.w2, geometric);
        const float3 eyeNormal = toView(normal, 0.0);
        const float eyeLength = length(eyeNormal);

        writeAov(kAovN, index, normal);
        writeAov(kAovNeye, index, eyeLength > 0.0 ? eyeNormal / eyeLength : eyeNormal);
    }
    if ((aovWanted(mask, kAovUv) || aovWanted(mask, kAovSt)) && geometry.stBinding != kStBindingNone) {
        float2 st0;
        float2 st1;
        float2 st2;

        cornerSts(sts, triangles, geometry, primitive, st0, st1, st2);

        const float2 st = (1.0 - u - v) * st0 + u * st1 + v * st2;

        writeAov(kAovUv, index, float3(st, 0.0));
        writeAov(kAovSt, index, float3(st, 0.0));
    } else {
        writeAov(kAovUv, index, float3(0.0));
        writeAov(kAovSt, index, float3(0.0));
    }
    writeAov(kAovCryptoObject, index, float3(asfloat(geometry.cryptoObject)));
    writeAov(kAovCryptoMaterial, index, float3(asfloat(geometry.cryptoMaterial)));
    writeAov(kAovCryptoAsset, index, float3(asfloat(geometry.cryptoAsset)));
    if (aovWanted(mask, kAovMotionFwd))
        writeAov(kAovMotionFwd, index, float3(motionVector(0, geometry, instance, primitive, u, v), 0.0));
    if (aovWanted(mask, kAovMotionBwd))
        writeAov(kAovMotionBwd, index, float3(motionVector(1, geometry, instance, primitive, u, v), 0.0));
    writeAov(kAovAlbedo, index, albedo);
    writeAov(kAovCoverage, index, float3(1.0));
    if (aovWanted(mask, kAovPrimvar))
        writeAov(kAovPrimvar, index, surfacePrimvar(primvars, triangles, geometry, primitive, u, v));
}

// A miss sees every dome light behind the scene, opaque as Storm's sky dome draws it.
void writeBackground(uint index, PathState path)
{
    const uint count = params.count;
    const float3 direction = normalize(float3(rays[kRayDirectionX * count + index], rays[kRayDirectionY * count + index], rays[kRayDirectionZ * count + index]));
    float3 radiance = float3(0.0);
    bool dome = false;

    if (params.bounce.x == 0)
        writeNothing(index);
    for (uint l = 0; l < params.lighting.w; ++l) {
        const LightRecord light = lights[l];

        if (light.kind.x == kLightDome) {
            const float3 seen = domeBackground(light, textureBindings, images, texels, direction);

            dome = true;
            radiance += seen;
            addEmitted(path, seen, lightGroupPlanes[l]);
        }
    }
    if (dome)
        addColor(index, path, float4(radiance, 1.0));
}

float largest(float3 v)
{
    return max(v.x, max(v.y, v.z));
}

/**
 * @brief Queues the one ray a hit on a PreviewSurface goes on with, picked among its specular lobes,
 * the reflection off its transmissive part's fresnel and the transmission through it, each in
 * proportion to an estimate of what it carries. A lobe whose depth is spent is not picked, so the
 * light it would have found is lost. entering tells a ray going into the surface's inside from one
 * leaving it, by which side of the triangle it meets.
 **/
void continuePath(uint index, PathState path, PreviewSurfaceSample surface, float3 position, float3 direction, float3 geometric, bool entering)
{
    const float3 I = normalize(direction);
    const float3 V = -I;
    const float3 N = dot(surface.normal, V) > 1e-4 ? surface.normal : geometric;
    const float NdotV = dot(N, V);
    const bool totalLeft = bouncesOf(path) < params.bounce.y;
    const bool canReflect = totalLeft && path.counters.z < params.bounce.z;
    const bool canRefract = totalLeft && path.counters.w < params.bounce.w;
    const float opacity = saturate(surface.opacity);
    const float transparency = 1.0 - opacity;
    const bool bends = refracts(surface);
    const float eta = bends ? (entering ? 1.0 / surface.ior : surface.ior) : 1.0;
    float cosT = 1.0;
    const float fresnel = bends ? dielectricFresnel(NdotV, eta, cosT) : 0.0;
    const bool total = fresnel >= 1.0;
    float3 F0;
    float3 F90;
    float3 diffuse;
    specularReflectance(surface, F0, F90, diffuse);

    const float facing = pow(max(0.0, 1.0 - NdotV), 5.0);
    const float R = (1.0 - surface.ior) / (1.0 + surface.ior);
    float q[4];

    q[0] = canReflect ? opacity * largest(lerp(F0, F90, facing)) : 0.0;
    q[1] = canReflect && surface.clearcoat > 0.0 ? opacity * surface.clearcoat * lerp(R * R, 1.0, facing) : 0.0;
    q[2] = (total ? canRefract : canReflect) ? transparency * fresnel : 0.0;
    q[3] = (bends ? canRefract : totalLeft) && !total ? transparency * (1.0 - fresnel) : 0.0;

    const float sum = q[0] + q[1] + q[2] + q[3];

    if (!(sum > 0.0) || !(NdotV > 0.0)) {
        endPath(index, path);
        return;
    }

    const uint pixel = pixelKey(path);
    const uint seed = bounceSeed();
    const float choice = lightRandom(pixel, kRandomLobeChoice, seed).x * sum;
    const float2 u = lightRandom(pixel, kRandomLobeSample, seed);
    uint lobe = 3;
    float below = 0.0;

    for (uint k = 0; k < 3; ++k) {
        if (q[k] > 0.0 && choice < below + q[k]) {
            lobe = k;
            break;
        }
        below += q[k];
    }
    while (lobe > 0 && !(q[lobe] > 0.0))
        --lobe;

    const float probability = q[lobe] / sum;
    float3 next = V;
    float3 weight = float3(0.0);
    float alpha = 0.0;
    uint kind = kBounceReflection;

    if (lobe == 0) {
        const LobeSample drawn = sampleSpecular(N, V, F0, F90, surface.roughness, u);
        next = drawn.direction;
        weight = opacity * drawn.weight;
    } else if (lobe == 1) {
        const LobeSample drawn = sampleSpecular(N, V, float3(R * R), float3(1.0), surface.clearcoatRoughness, u);
        next = drawn.direction;
        weight = opacity * surface.clearcoat * drawn.weight;
    } else if (lobe == 2) {
        next = 2.0 * NdotV * N - V;
        weight = float3(transparency * fresnel);
        kind = total ? kBounceRefraction : kBounceReflection;
    } else {
        next = bends ? normalize(eta * I + (eta * NdotV - cosT) * N) : I;
        weight = float3(transparency * (1.0 - fresnel));
        alpha = transparency;
        kind = bends ? kBounceRefraction : kBounceStraight;
    }

    const bool through = lobe == 3;
    const float side = dot(geometric, next);

    if (through ? !(side < 0.0) : !(side > 0.0)) {
        endPath(index, path);
        return;
    }

    PathState continued = path;
    continued.throughput = float4(path.throughput.xyz * weight / probability, path.throughput.w * alpha / probability);
    continued.counters.y += 1;
    if (kind == kBounceReflection)
        continued.counters.z += 1;
    else if (kind == kBounceRefraction)
        continued.counters.w += 1;
    if (lobeOf(path) == kPathDirect && kind != kBounceStraight)
        continued.counters.y |= (kind == kBounceReflection ? kPathReflected : kPathRefracted) << 16;

    if (any(isnan(continued.throughput)) || any(isinf(continued.throughput)) || !(any(continued.throughput > float4(0.0)))) {
        endPath(index, path);
        return;
    }

    const float3 scaled = abs(position);
    const float offset = 1e-4 * max(1.0, max(scaled.x, max(scaled.y, scaled.z)));
    const float3 origin = position + (through ? -offset : offset) * geometric;

    writeContinuation(index, origin, next, kLightAtInfinity, continued);
    liveBounces[params.bounce.x] = 1;
}

// Queues the ray a deep frame's camera ray goes on with through a surface that lets it through: straight on and
// as strong as before, since each fragment along it is composited by whoever reads the deep image.
void continueDeepChain(uint index, PathState path, float3 position, float3 direction, float3 geometric)
{
    if (!(bouncesOf(path) < params.bounce.y)) {
        endPath(index, path);
        return;
    }

    PathState continued = path;
    const float3 scaled = abs(position);
    const float offset = 1e-4 * max(1.0, max(scaled.x, max(scaled.y, scaled.z)));

    continued.counters.y += 1;
    continued.counters.y |= kDeepChainBit;
    writeContinuation(index, position - offset * geometric, normalize(direction), kLightAtInfinity, continued);
    liveBounces[params.bounce.x] = 1;
}

// A projection is premultiplied over what lies behind it, as Storm's translucent pass blends it, so the path
// goes on straight with the share of the pixel its plate leaves uncovered.
void continueThroughPlate(uint index, PathState path, float coverage, float3 position, float3 direction, float3 outward)
{
    const float transparency = 1.0 - saturate(coverage);

    if (!(transparency > 0.0) || !(bouncesOf(path) < params.bounce.y)) {
        endPath(index, path);
        return;
    }

    PathState continued = path;
    continued.throughput = path.throughput * transparency;
    continued.counters.y += 1;

    const float3 geometric = dot(outward, direction) > 0.0 ? -outward : outward;
    const float3 scaled = abs(position);
    const float offset = 1e-4 * max(1.0, max(scaled.x, max(scaled.y, scaled.z)));

    writeContinuation(index, position - offset * geometric, normalize(direction), kLightAtInfinity, continued);
    liveBounces[params.bounce.x] = 1;
}

// Emission, premultiplied by coverage, and the shadow rays of the pass's lights, whose unblocked
// contributions ShadeLights adds. Only the pass that samples the first light writes the AOVs and the
// continuations, so the later passes leave the lighting already added alone. Camera rays write the
// AOVs; later bounces only add to the colour and the lighting AOVs, scaled by what their path carries.
[shader("compute")]
[numthreads(64, 1, 1)]
void utilityShadeSurface(uint3 id : SV_DispatchThreadID)
{
    const uint count = params.count;

    if (id.x >= count)
        return;

    const bool writesAovs = params.lighting.x == 0;
    const PathState path = pathOf(id.x);

    if (writesAovs && params.bounce.x == 0 && splitsLighting())
        clearLighting(id.x);

    if (params.bounce.x > 0 && !(rays[kRayTMax * count + id.x] >= 0.0)) {
        writeNoShadows(id.x, path);
        endPath(id.x, path);
        return;
    }

    const uint geometryIndex = hitIds[kHitGeometry * count + id.x];

    if (geometryIndex == kNoHit) {
        writeNoShadows(id.x, path);
        if (writesAovs)
            writeBackground(id.x, path);
        endPath(id.x, path);
        return;
    }

    const GeometryRecord geometry = geometries[geometryIndex];
    const MaterialRecord material = materials[geometry.materialIndex];
    const uint primitive = hitIds[kHitPrimitive * count + id.x];
    const uint instance = hitIds[kHitInstance * count + id.x];
    const float t = hitSurface[kHitT * count + id.x];
    const float u = hitSurface[kHitU * count + id.x];
    const float v = hitSurface[kHitV * count + id.x];
    const float3 origin = float3(rays[kRayOriginX * count + id.x], rays[kRayOriginY * count + id.x], rays[kRayOriginZ * count + id.x]);
    const float3 direction = float3(rays[kRayDirectionX * count + id.x], rays[kRayDirectionY * count + id.x], rays[kRayDirectionZ * count + id.x]);
    const float3 worldPosition = origin + t * direction;

    const float time = rayTime(id.x);
    const InstanceFrame frame = instanceFrame(instanceTransforms, instanceMotion, motionRows, instance, time);
    float3 p0;
    float3 p1;
    float3 p2;

    triangleCorners(points, triangles, geometry, primitive, time, frame.o0, frame.o1, frame.o2, frame.o3, p0, p1, p2);

    const float3 outward = normalize(cross(p1 - p0, p2 - p0));
    const float alongRay = t / rays[kRayTMax * count + id.x];
    // Past the first bounce a ray has no pixel footprint, and reads textures at their finest.
    const float width = params.bounce.x == 0 ? pixelWidth(alongRay) : 0.0;
    const float cosine = abs(dot(outward, direction));
    const float3 geometric = dot(outward, direction) > 0.0 ? -outward : outward;

    float4 shaded = kUnsupportedColor;
    float3 albedo = kUnsupportedColor.xyz;
    bool hasShading = false;
    float3 shading = geometric;

    if (material.kind.x == kMaterialProject3D) {

        writeNoShadows(id.x, path);
        if (!evaluateProject3D(projections[material.kind.y], textureBindings, images, texels, worldPosition, outward, direction, width, frame.o0, frame.o1, frame.o2, frame.o3, frame.w0, frame.w1, frame.w2, frame.w3, shaded)) {
            endPath(id.x, path);
            if (writesAovs)
                writeBackground(id.x, path);
            return;
        }
        albedo = shaded.xyz;
        if (writesContinuations() && (material.kind.z & kMaterialPlateTranslucent) != 0) {
            if (!onDeepChain(path))
                continueThroughPlate(id.x, path, shaded.w, worldPosition, direction, outward);
            else if (shaded.w < 1.0)
                continueDeepChain(id.x, path, worldPosition, direction, geometric);
            else
                endPath(id.x, path);
        } else
            endPath(id.x, path);
    } else if (material.kind.x == kMaterialPreviewSurface) {
        const bool hasSt = geometry.stBinding != kStBindingNone;
        float2 st = float2(0.0, 0.0);
        float2 st0 = st;
        float2 st1 = st;
        float2 st2 = st;

        if (hasSt) {
            cornerSts(sts, triangles, geometry, primitive, st0, st1, st2);
            st = (1.0 - u - v) * st0 + u * st1 + v * st2;
        }

        const float footprint = stFootprint(width, p1 - p0, p2 - p0, st1 - st0, st2 - st0, cosine);

        const float4 display = surfaceColor(colors, triangles, geometry, primitive, u, v);
        const uint flags = material.kind.z;
        // An input reading displayColor keeps its reader's fallback in its constant, for geometry without the primvar.
        const bool displayColor = hasDisplayColor(geometry);
        const float3 diffuseConstant = (flags & kMaterialDiffuseFromDisplayColor) != 0 && displayColor ? display.xyz : material.diffuseColor.xyz;
        float opacity = surfaceOpacity(textureBindings, images, texels, material, geometry, display, hasSt, st, footprint);
        const float threshold = material.coverage.y;

        if (threshold > 0.0) {
            if (opacity < threshold) {
                writeNoShadows(id.x, path);
                if (writesAovs)
                    writeBackground(id.x, path);
                endPath(id.x, path);
                return;
            }
            opacity = 1.0;
        }

        const float3 smooth = shadingNormal(surfaceNormal(normals, triangles, geometry, primitive, u, v, time), frame.w0, frame.w1, frame.w2, geometric);
        const float3 normalConstant = float3(material.diffuseColor.w, material.emissiveColor.w, material.coverage.w);
        const float3 tangentNormal = colorInput(material, kSlotNormal, normalConstant, hasSt, st, footprint);
        const float3 normal = applyNormalMap(smooth, tangentNormal, p1 - p0, p2 - p0, st1 - st0, st2 - st0);

        PreviewSurfaceSample surface;
        surface.diffuseColor = colorInput(material, kSlotDiffuseColor, diffuseConstant, hasSt, st, footprint);
        surface.specularColor = colorInput(material, kSlotSpecularColor, material.specularColor.xyz, hasSt, st, footprint);
        const float3 emissiveConstant = (flags & kMaterialEmissiveFromDisplayColor) != 0 && displayColor ? display.xyz : material.emissiveColor.xyz;
        surface.emissiveColor = colorInput(material, kSlotEmissiveColor, emissiveConstant, hasSt, st, footprint);
        surface.normal = normal;
        surface.metallic = floatInput(material, kSlotMetallic, material.surface.x, hasSt, st, footprint);
        surface.roughness = floatInput(material, kSlotRoughness, material.surface.y, hasSt, st, footprint);
        surface.clearcoat = floatInput(material, kSlotClearcoat, material.surface.z, hasSt, st, footprint);
        surface.clearcoatRoughness = floatInput(material, kSlotClearcoatRoughness, material.surface.w, hasSt, st, footprint);
        surface.opacity = opacity;
        surface.ior = floatInput(material, kSlotIor, material.coverage.z, hasSt, st, footprint);
        surface.useSpecularWorkflow = material.specularColor.w != 0.0;
        surface.opacityPresence = (flags & kMaterialOpacityPresence) != 0;

        albedo = surface.diffuseColor;
        hasShading = true;
        shading = normal;

        const float3 radiance = surface.emissiveColor;
        shaded = float4(radiance * opacity, opacity);
        if (opacityOnly())
            writeNoShadows(id.x, path);
        else
            sampleLights(id.x, path, instance, surface, worldPosition, geometric, -direction);
        if (writesContinuations()) {
            // A surface that is neither opaque nor bends light is one the camera ray goes on through.
            if (onDeepChain(path) && saturate(surface.opacity) < 1.0 && !refracts(surface))
                continueDeepChain(id.x, path, worldPosition, direction, geometric);
            else if (opacityOnly())
                endPath(id.x, path);
            else
                continuePath(id.x, path, surface, worldPosition, direction, geometric, dot(outward, direction) < 0.0);
        }
    } else {
        writeNoShadows(id.x, path);
        endPath(id.x, path);
    }

    if (!writesAovs)
        return;
    addColor(id.x, path, shaded);
    addEmitted(path, shaded.xyz, params.aovLayout.z);
    if (params.bounce.x > 0 && !onDeepChain(path))
        return;
    // A deep frame's camera ray writes at every hit, each of which DeepBins.slang takes as a fragment.
    const uint pixel = path.counters.x;

    if (params.bounce.x == 0) {
        depthOut[id.x] = windowDepth(alongRay);
        primIdOut[id.x] = geometry.primId;
        instanceIdOut[id.x] = instanceIds[instance];
    }
    if (params.aovLayout.w != 0) {
        const uint at = lightGroupStart(params.aovs, params.aovLayout.y, params.aovLayout.x) + pixel;

        aovOut[at] = asfloat(geometry.primId);
        aovOut[at + params.aovLayout.x] = asfloat(instanceIds[instance]);
    }
    if (params.aovs != 0)
        writeDataAovs(pixel, geometry, instance, primitive, u, v, time, frame, worldPosition, geometric, hasShading, shading, albedo);
}
