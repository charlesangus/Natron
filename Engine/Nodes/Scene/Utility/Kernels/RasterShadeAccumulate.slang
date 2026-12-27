import UtilityTypes;
import RasterDraw;
import RasterPoint;
import Surface;
import ShadeHit;
import FilmIdsTable;
import Lights;

// Raster passes that nothing lights, shadows or bounces, drawn straight into the film: for each of the passes, whose
// visibility buffers lie one after the other, each thread turns a texel into its camera ray's hit as RasterHits.slang
// does, shades it as ShadeSurface.slang does a camera ray's, and adds it to the film as FilmScatter.slang and
// FilmPick.slang do, so that none of the batch's rays, hits or colours go through memory.

// KernelRasterShadeFrame in UtilityKernels.h mirrors this, read from a storage buffer because it outgrows the push
// constants. The camera vectors are RasterHitsParams', their w the pass's time, its sample weight, its jitter and
// the view z of the near and far planes. projection and pixelFootprint are ShadeParams'. window: the window's width
// and height, the batch's first row in it, and the film column of the window's first. scene: the address of
// GpuTracer::RasterScene::hitTables, the scene's light count and kFrame* flags. picks: FilmPickParams' first,
// fresh and pixels, then the batch's width, which its rays' rows have; pickPlanes and pickMisses its planes and miss
// values.
struct RasterShadeFrame
{
    float4 nearAtCentre;
    float4 nearPerX;
    float4 nearPerY;
    float4 farAtCentre;
    float4 farPerX;
    float4 farPerY;
    float4 projection;
    float4 pixelFootprint;
    uint4 clearValue;
    int4 window;
    uint4 scene;
    uint4 picks;
    uint4 pickPlanes;
    uint4 pickMisses;
};

static const uint kFrameBackground = 1;
static const uint kFrameConstantPlate = 2;

// KernelRasterShadeParams in UtilityKernels.h mirrors this. One dispatch covers one tile of the batch, as
// RasterHitsParams' do, and one band of the film: filmRows rows of filmWidth pixels, the batch's first row filmY
// rows into it. writes holds kWrites* flags. layers is how many passes the dispatch shades, at most kMaxLayers.
struct RasterShadeParams
{
    int tileX;
    int tileY;
    int tileWidth;
    int tileHeight;
    uint filmWidth;
    uint filmRows;
    int filmY;
    uint writes;
    uint layers;
};

static const uint kWritesFilm = 1;
static const uint kWritesPicks = 2;
// kKernelRasterShadeMaxLayers in UtilityKernels.h mirrors this.
static const uint kMaxLayers = 8;

// One per layer, each pass's camera, time and weight.
[[vk::binding(0, 0)]] StructuredBuffer<RasterShadeFrame> frames;
// Layer after layer, the tile's texels in rows, two words each: the placement and the triangle or point, or kNoHit where
// nothing was drawn.
[[vk::binding(1, 0)]] StructuredBuffer<uint> visibility;
[[vk::binding(2, 0)]] StructuredBuffer<uint2> tableAddresses;
[[vk::binding(3, 0)]] StructuredBuffer<MaterialRecord> materials;
[[vk::binding(4, 0)]] StructuredBuffer<TextureBinding> textureBindings;
[[vk::binding(5, 0)]] StructuredBuffer<uint4> images;
[[vk::binding(6, 0)]] StructuredBuffer<ProjectionRecord> projections;
[[vk::binding(7, 0)]] StructuredBuffer<LightRecord> lights;
[[vk::binding(8, 0)]] RWStructuredBuffer<float4> film;
[[vk::binding(9, 0)]] RWStructuredBuffer<float4> accumulation;
[[vk::binding(10, 0)]] RWStructuredBuffer<uint> picks;
[[vk::push_constant]] ConstantBuffer<RasterShadeParams> params;

// What a camera ray sees where no surface shows: every dome light behind the scene, opaque as Storm's sky dome
// draws it, or nothing.
float4 background(uint lightCount, float3 direction)
{
    const float3 toward = normalize(direction);
    const TexelTable texels = TexelTable(tableAddresses[kTableTexels]);
    float3 radiance = float3(0.0);
    bool dome = false;

    for (uint l = 0; l < lightCount; ++l) {
        const LightRecord light = lights[l];

        if (light.kind.x == kLightDome) {
            dome = true;
            radiance += domeBackground(light, textureBindings, images, texels, toward);
        }
    }
    return dome ? float4(radiance, 1.0) : float4(0.0);
}

// Each layer is a pass, shaded and added to the pixel's sums and picks in pass order as a dispatch of its own
// would, so that only the passes' one read and one write of the film and picks remain.
[shader("compute")]
[numthreads(64, 1, 1)]
void utilityRasterShadeAccumulate(uint3 id : SV_DispatchThreadID)
{
    const uint width = uint(params.tileWidth);
    const uint texels = width * uint(params.tileHeight);
    if (id.x >= texels)
        return;

    const RasterShadeFrame first = frames[0];
    const int column = params.tileX + int(id.x % width);
    const int row = params.tileY + int(id.x / width);
    const int fx = first.window.w + column;
    const int fy = params.filmY + row;
    const bool onFilm = (params.writes & kWritesFilm) != 0 && fx >= 0 && fy >= 0 && uint(fx) < params.filmWidth && uint(fy) < params.filmRows;
    const bool picking = (params.writes & kWritesPicks) != 0;

    if (!onFilm && !picking)
        return;

    const uint pixel = onFilm ? uint(fy) * params.filmWidth + uint(fx) : 0;
    const uint sumAt = 2 * pixel;
    const uint weightAt = sumAt + 1;
    float4 sum = onFilm ? accumulation[sumAt] : float4(0.0);
    float total = onFilm ? accumulation[weightAt].x : 0.0;

    const uint n = first.picks.z;
    const uint at = first.picks.x + uint(row) * first.picks.w + uint(column);
    bool fresh = picking && first.picks.y != 0;
    float heaviest = (picking && !fresh) ? asfloat(picks[at]) : -1.0;
    bool picked = false;
    bool keptPick = false;
    float pickedDepth = 1.0;
    int pickedPrimId = -1;
    int pickedInstanceId = -1;

    // Bounded by a constant rather than by layers, as lavapipe miscompiles a loop bounded by a push constant that
    // reads storage buffers; the body is too large for the compiler to unroll.
    for (uint layer = 0; layer < kMaxLayers; ++layer) {
        if (layer < params.layers) {
            const RasterShadeFrame frame = frames[layer];
            const float time = frame.nearAtCentre.w;
            const float weight = frame.nearPerX.w;
            const uint texel = layer * texels + id.x;
            float3 origin;
            float3 direction;
            float tMax;

            cameraRay(frame.nearAtCentre.xyz, frame.nearPerX.xyz, frame.nearPerY.xyz, frame.farAtCentre.xyz, frame.farPerX.xyz, frame.farPerY.xyz,
                      float2(frame.nearPerY.w, frame.farAtCentre.w), frame.window.xy, int2(column, frame.window.z + row), origin, direction, tMax);

            const uint drawnPlacement = visibility[2 * texel];
            const uint drawnPrimitive = visibility[2 * texel + 1];
            bool hit = false;
            bool shows = false;
            float4 color = float4(0.0);
            float depth = 1.0;
            int primId = -1;
            int instanceId = -1;

            if (drawnPlacement != kNoHit) {
                const Uint4Table hitTables = Uint4Table(frame.scene.xy);
                const uint4 placement = hitTables[1 + drawnPlacement];
                const ShadingTables tables = shadingTables(tableAddresses);
                float t;
                float2 barycentrics;
                bool crossed;

                if (placement.z == kNoHit) {
                    const InstanceFrame placed = instanceFrame(tables.instanceTransforms, tables.instanceMotion, tables.motionRows, drawnPlacement, time);
                    const float4 centre = pointAt(tables.points, tables.geometries[placement.x], drawnPrimitive, time);
                    const RasterPointHit point = rasterPointHit(hitTables[0].z, centre, placed, origin, direction, tMax);

                    t = point.t;
                    barycentrics = point.normal;
                    crossed = true;
                } else {
                    float3 corners[3];

                    worldCorners(hitTables, time, placement, drawnPrimitive, corners);
                    crossed = planeHit(origin, direction, tMax, corners[0], corners[1], corners[2], t, barycentrics);
                }
                if (crossed) {
                    const GeometryRecord geometry = tables.geometries[placement.x];
                    const ShadedHit shaded = shadeHit<false>(tables, textureBindings, images, projections, geometry, materials[geometry.materialIndex], drawnPlacement,
                                                      drawnPrimitive, t, barycentrics.x, barycentrics.y, origin, direction, tMax, time,
                                                      frame.pixelFootprint.xy, (frame.scene.w & kFrameConstantPlate) != 0);

                    hit = true;
                    shows = shaded.shows;
                    if (shows) {
                        color = shaded.color;
                        depth = windowDepth(frame.projection, frame.farPerX.w, frame.farPerY.w, shaded.alongRay);
                        primId = geometry.primId;
                        instanceId = IntTable(tableAddresses[kTableInstanceIds])[drawnPlacement];
                    }
                }
            }

            if (onFilm) {
                // A miss is the clear value as on the host, unless a background shows; a hit with no surface shows
                // the background or nothing, whatever the clear value.
                const bool clears = !hit && (frame.scene.w & kFrameBackground) == 0;

                if (!shows && !clears)
                    color = background(frame.scene.z, direction);

                const float4 sample = clears ? asfloat(frame.clearValue) : color;

                sum = sum + weight * sample;
                total = total + weight;
            }

            // The pass's sample is kept when it outweighs what the pixel holds, or when the picks are fresh and so
            // hold nothing yet; a lighter one leaves them as they are.
            if (picking && (fresh || weight > heaviest)) {
                const bool taken = weight > heaviest;

                heaviest = taken ? weight : -1.0;
                keptPick = taken && hit;
                pickedDepth = depth;
                pickedPrimId = primId;
                pickedInstanceId = instanceId;
                picked = true;
                fresh = false;
            }
        }
    }

    if (onFilm) {
        accumulation[sumAt] = sum;
        accumulation[weightAt] = float4(total, 0.0, 0.0, 0.0);
        if (total > 0.0)
            film[pixel] = sum / total;
    }

    if (picked) {
        picks[at] = asuint(heaviest);
        picks[n + at] = keptPick ? 1u : 0u;
        if (first.pickPlanes.x != kPickNoPlane)
            picks[first.pickPlanes.x * n + at] = keptPick ? asuint(pickedDepth) : first.pickMisses.x;
        if (first.pickPlanes.y != kPickNoPlane)
            picks[first.pickPlanes.y * n + at] = keptPick ? asuint(pickedPrimId) : first.pickMisses.y;
        if (first.pickPlanes.z != kPickNoPlane)
            picks[first.pickPlanes.z * n + at] = keptPick ? asuint(pickedInstanceId) : first.pickMisses.z;
    }
}
