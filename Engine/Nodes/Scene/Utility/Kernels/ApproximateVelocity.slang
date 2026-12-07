import UtilityTypes;
import RasterDraw;

// KernelApproximateVelocityFrame in UtilityKernels.h mirrors this, read from a storage buffer because it outgrows the
// push constants. The camera vectors are RasterHitsParams' at the step's time, their w the step's time, the start
// and end of its share of the shutter, its jitter and the window's width. stepStart and stepEnd are the rows of the
// row-vector matrices taking world space to clip space at the start and the end of the share. window: its width and
// height. tables: the address of GpuTracer::RasterScene::hitTables.
struct ApproximateVelocityFrame
{
    float4 nearAtCentre;
    float4 nearPerX;
    float4 nearPerY;
    float4 farAtCentre;
    float4 farPerX;
    float4 farPerY;
    float4 stepStart[4];
    float4 stepEnd[4];
    int4 window;
    uint4 tables;
};

// KernelApproximateVelocityParams in UtilityKernels.h mirrors this. One dispatch covers one tile of a batch's
// visibility buffer, as RasterHitsParams' do.
struct ApproximateVelocityParams
{
    int tileX;
    int tileY;
    int tileWidth;
    int tileHeight;
    int batchRow;
    int padding0;
    int padding1;
    int padding2;
};

[[vk::binding(0, 0)]] StructuredBuffer<ApproximateVelocityFrame> frames;
[[vk::binding(1, 0)]] StructuredBuffer<uint> visibility;
// One value per pixel of the window, in rows: the motion in pixels over the step's share of the shutter, the camera
// ray's distance to the hit, and 1 for a hit; zero where nothing was hit.
[[vk::binding(2, 0)]] RWStructuredBuffer<float4> velocity;
[[vk::push_constant]] ConstantBuffer<ApproximateVelocityParams> params;

float2 clipToPixels(float4 rows[4], float3 p, float2 halfWindow)
{
    const float4 clip = p.x * rows[0] + p.y * rows[1] + p.z * rows[2] + rows[3];
    if (abs(clip.w) < 1e-20)
        return float2(0.0);
    return clip.xy / clip.w * halfWindow;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void utilityApproximateVelocity(uint3 id : SV_DispatchThreadID)
{
    const uint width = uint(params.tileWidth);
    if (id.x >= width * uint(params.tileHeight))
        return;
    const ApproximateVelocityFrame frame = frames[0];
    const int2 window = frame.window.xy;
    const int column = params.tileX + int(id.x % width);
    const int row = params.batchRow + params.tileY + int(id.x / width);
    const uint pixel = uint(row) * uint(window.x) + uint(column);
    const uint drawnPlacement = visibility[2 * id.x];

    if (drawnPlacement == kNoHit) {
        velocity[pixel] = float4(0.0);
        return;
    }

    float3 origin;
    float3 direction;
    float tMax;
    cameraRay(frame.nearAtCentre.xyz, frame.nearPerX.xyz, frame.nearPerY.xyz, frame.farAtCentre.xyz, frame.farPerX.xyz,
              frame.farPerY.xyz, float2(frame.farAtCentre.w, frame.farPerX.w), window, int2(column, row), origin, direction,
              tMax);

    const Uint4Table tables = Uint4Table(frame.tables.xy);
    const uint drawnPrimitive = visibility[2 * id.x + 1];
    const uint4 placement = tables[1 + drawnPlacement];
    float3 corners[3];
    worldCorners(tables, frame.nearAtCentre.w, placement, drawnPrimitive, corners);

    float t;
    float2 uv;
    if (!planeHit(origin, direction, tMax, corners[0], corners[1], corners[2], t, uv)) {
        velocity[pixel] = float4(0.0);
        return;
    }

    float3 start[3];
    float3 end[3];
    worldCorners(tables, frame.nearPerX.w, placement, drawnPrimitive, start);
    worldCorners(tables, frame.nearPerY.w, placement, drawnPrimitive, end);
    const float3 from = start[0] + uv.x * (start[1] - start[0]) + uv.y * (start[2] - start[0]);
    const float3 to = end[0] + uv.x * (end[1] - end[0]) + uv.y * (end[2] - end[0]);
    const float2 halfWindow = 0.5 * float2(window);
    const float2 motion = clipToPixels(frame.stepEnd, to, halfWindow) - clipToPixels(frame.stepStart, from, halfWindow);

    velocity[pixel] = float4(all(isfinite(motion)) ? motion : float2(0.0), t, 1.0);
}
