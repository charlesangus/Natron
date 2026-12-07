// Spreads one real step of an approximate raster frame along its motion over the step's share of the shutter, from
// the velocity and depth ApproximateVelocity wrote for it, and adds it to the film. The stages run in order, each
// as one dispatch, the film's stages once per band of the film. kept starts the frame at zero, and holds what the
// film's window holds between steps:
//
//   kStageDelta         takes the step's own sum and weight: what the film holds now less what was kept.
//   kStageTileMax       the longest motion of each tile of kTile by kTile pixels, and the longest of all.
//   kStageSpreadX/Y     the longest motion of the tiles whose motion reaches a tile, along x then along y.
//   kStageGather        each pixel's share of the samples along that motion, weighed by depth so that what is in
//                       front covers what is behind, added to what was kept.
//   kStageResolve       writes the sums back to the film, and its means.

// KernelApproximateBlurParams in UtilityKernels.h mirrors this. The window is windowWidth by windowHeight pixels from
// (windowX, windowY) of the film; a film stage binds filmRows rows of filmWidth pixels, from row filmY on.
struct ApproximateBlurParams
{
    uint stage;
    int windowX;
    int windowY;
    int windowWidth;
    int windowHeight;
    uint filmWidth;
    uint filmHeight;
    int filmY;
    uint filmRows;
    uint tilesX;
    uint tilesY;
    uint seed;
};

static const uint kStageDelta = 0;
static const uint kStageTileMax = 1;
static const uint kStageSpreadX = 2;
static const uint kStageSpreadY = 3;
static const uint kStageGather = 4;
static const uint kStageResolve = 5;

// A window has more pixels than one row of groups reaches, so the rows after the first take the pixels after it.
static const uint kDispatchSpan = 65535 * 64;
static const int kTile = 16;
static const int kTaps = 16;
// How far behind another a surface may be, as a fraction of its distance, and still count as level with it.
static const float kDepthSoftness = 0.02;
static const float kFar = 1e30;

[[vk::binding(0, 0)]] RWStructuredBuffer<float4> film;
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> accumulation;
// Two values per window pixel, its sum and its weight in x, as the film's accumulation holds them.
[[vk::binding(2, 0)]] RWStructuredBuffer<float4> kept;
[[vk::binding(3, 0)]] RWStructuredBuffer<float4> step;
// As ApproximateVelocity writes it.
[[vk::binding(4, 0)]] StructuredBuffer<float4> velocity;
// tilesX * tilesY values of the tiles' longest motion in xy and of the spread along x in zw, then as many of the
// spread along both axes in xy.
[[vk::binding(5, 0)]] RWStructuredBuffer<float4> tiles;
// The bits of the longest motion's length, which sizes the spread.
[[vk::binding(6, 0)]] RWStructuredBuffer<uint> longest;
[[vk::push_constant]] ConstantBuffer<ApproximateBlurParams> params;

float2 longer(float2 a, float2 b)
{
    return dot(b, b) > dot(a, a) ? b : a;
}

// Whether a surface at depth a is in front of one at depth b, softly.
float inFront(float a, float b)
{
    return saturate(1.0 - (a - b) / (kDepthSoftness * max(min(a, b), 1e-6)));
}

float cone(float distance, float radius)
{
    return saturate(1.0 - distance / max(radius, 0.5));
}

float cylinder(float distance, float radius)
{
    const float r = max(radius, 0.5);
    return 1.0 - smoothstep(0.95 * r, 1.05 * r, distance);
}

float depthOf(float4 v)
{
    return v.w > 0.0 ? v.z : kFar;
}

uint hash(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

// The longest motion among the tiles in a line through a tile, along x or y, whose half reaches it.
float2 spread(int2 at, int2 axis, bool fromSpreadX)
{
    const float reach = 0.5 * asfloat(longest[0]);
    const int line = axis.x != 0 ? int(params.tilesX) : int(params.tilesY);
    const int radius = min(int(ceil(reach / float(kTile))) + 1, line);
    const int along = axis.x != 0 ? at.x : at.y;
    float2 best = float2(0.0);

    for (int k = -radius; k <= radius; ++k) {
        const int position = along + k;
        if (position < 0 || position >= line)
            continue;
        const int2 other = at + k * axis;
        const float4 value = tiles[uint(other.y) * params.tilesX + uint(other.x)];
        const float2 candidate = fromSpreadX ? value.zw : value.xy;
        if (0.5 * length(candidate) >= float(max(abs(k) - 1, 0) * kTile))
            best = longer(best, candidate);
    }
    return best;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void utilityApproximateBlur(uint3 thread : SV_DispatchThreadID)
{
    const uint index = thread.y * kDispatchSpan + thread.x;
    const uint stage = params.stage;

    if (stage == kStageTileMax || stage == kStageSpreadX || stage == kStageSpreadY) {
        const uint tileCount = params.tilesX * params.tilesY;
        if (index >= tileCount)
            return;
        const int2 at = int2(int(index % params.tilesX), int(index / params.tilesX));

        if (stage == kStageTileMax) {
            float2 best = float2(0.0);
            for (int y = 0; y < kTile; ++y) {
                const int row = at.y * kTile + y;
                if (row >= params.windowHeight)
                    break;
                for (int x = 0; x < kTile; ++x) {
                    const int column = at.x * kTile + x;
                    if (column >= params.windowWidth)
                        break;
                    best = longer(best, velocity[uint(row) * uint(params.windowWidth) + uint(column)].xy);
                }
            }
            tiles[index] = float4(best, 0.0, 0.0);
            InterlockedMax(longest[0], asuint(length(best)));
        } else if (stage == kStageSpreadX) {
            tiles[index].zw = spread(at, int2(1, 0), false);
        } else {
            tiles[tileCount + index] = float4(spread(at, int2(0, 1), true), 0.0, 0.0);
        }
        return;
    }

    const uint pixelCount = uint(params.windowWidth) * uint(params.windowHeight);
    if (index >= pixelCount)
        return;
    const int2 at = int2(int(index % uint(params.windowWidth)), int(index / uint(params.windowWidth)));

    if (stage == kStageGather) {
        const float4 centre = velocity[index];
        const float2 tileMotion = tiles[params.tilesX * params.tilesY + uint(at.y / kTile) * params.tilesX + uint(at.x / kTile)].xy;
        const float tileRadius = 0.5 * length(tileMotion);
        float4 sum = step[2 * index];
        float weight = step[2 * index + 1].x;

        if (tileRadius >= 0.5) {
            const float centreRadius = 0.5 * length(centre.xy);
            const float centreDepth = depthOf(centre);
            const float centreShare = 1.0 / max(centreRadius, 0.5);
            const float jitter = float(hash(index ^ hash(params.seed)) & 0xffffu) / 65536.0 - 0.5;
            float total = centreShare;

            sum *= centreShare;
            weight *= centreShare;
            for (int i = 0; i < kTaps; ++i) {
                // Every other tap follows the pixel's own motion, which the tile's longest misses where they differ.
                const float2 direction = ((i & 1) != 0 && centreRadius >= 0.5) ? centre.xy : tileMotion;
                const float along = (float(i) + 0.5 + jitter) / float(kTaps) - 0.5;
                const float2 offset = along * direction;
                const int2 tap = clamp(int2(round(float2(at) + offset)), int2(0), int2(params.windowWidth - 1, params.windowHeight - 1));
                const uint other = uint(tap.y) * uint(params.windowWidth) + uint(tap.x);
                const float4 motion = velocity[other];
                const float distance = length(offset);
                const float radius = 0.5 * length(motion.xy);
                const float depth = depthOf(motion);
                const float share = inFront(depth, centreDepth) * cone(distance, radius)
                    + inFront(centreDepth, depth) * cone(distance, centreRadius)
                    + 2.0 * cylinder(distance, radius) * cylinder(distance, centreRadius);

                sum += share * step[2 * other];
                weight += share * step[2 * other + 1].x;
                total += share;
            }
            sum /= total;
            weight /= total;
        }
        kept[2 * index] += sum;
        kept[2 * index + 1].x += weight;
        return;
    }

    const int fx = params.windowX + at.x;
    const int fy = params.windowY + at.y;
    const bool inFilm = fx >= 0 && fy >= 0 && uint(fx) < params.filmWidth && uint(fy) < params.filmHeight;
    const bool inBand = inFilm && fy >= params.filmY && uint(fy - params.filmY) < params.filmRows;

    if (!inBand) {
        if (!inFilm && params.filmY == 0 && stage == kStageDelta) {
            step[2 * index] = float4(0.0);
            step[2 * index + 1] = float4(0.0);
        }
        return;
    }
    const uint pixel = uint(fy - params.filmY) * params.filmWidth + uint(fx);

    if (stage == kStageDelta) {
        step[2 * index] = accumulation[2 * pixel] - kept[2 * index];
        step[2 * index + 1] = float4(accumulation[2 * pixel + 1].x - kept[2 * index + 1].x, 0.0, 0.0, 0.0);
    } else if (stage == kStageResolve) {
        const float4 sum = kept[2 * index];
        const float total = kept[2 * index + 1].x;
        accumulation[2 * pixel] = sum;
        accumulation[2 * pixel + 1] = float4(total, 0.0, 0.0, 0.0);
        if (total > 0.0)
            film[pixel] = sum / total;
    }
}
