import lensflare_mesh;

// Splits the kept triangles between lensflare_raster's two solid draws. A triangle goes to the indexed draw over mesh
// vertices only when lensflareWidenedVertex would leave it unwidened at every sample, by bounds wide enough to cover
// both shaders' float rounding; any doubt sends it to the widened draw, which decides exactly, so the image is the
// same either way and only the cost of drawing it changes.

struct PrimHeader
{
    uint ghostCount;
    uint vertexTotal;
    uint triangleTotal;
    uint wavelengthCount;
    uint instanceCount;
    uint reserved;
    float minArea;
    float minSliver;
};

StructuredBuffer<PrimHeader> header;
StructuredBuffer<GhostJob> ghosts;
// Wavelength w's ray of global vertex v at w * vertexTotal + v.
StructuredBuffer<TracedRay> rays;
StructuredBuffer<uint> counts;
StructuredBuffer<uint> indices;
// Kept triangle t's corners for the indexed draw, or vertexTotal three times when it may widen.
RWStructuredBuffer<uint> drawIndices;
// 3t, 3t + 1 and 3t + 2 for the widened draw when kept triangle t may widen, else 3 * triangleTotal three times.
RWStructuredBuffer<uint> widenIndices;

struct WidenPass
{
    // RasterPass::mapX and mapY.
    float4 mapX;
    float4 mapY;
    uint base;
    uint subWavelengths;
    float lightSize;
    float minFootprint;
};
[[vk::push_constant]] ConstantBuffer<WidenPass> pass;

// Half of lensflare_raster's kGuardPixels: a corner past it may leave the guard band and drop the triangle.
static const float kNearGuard = 1048576.0;
// Relative slack on every compared quantity, far above the few float roundings either side makes.
static const float kSlack = 1e-3;
// Error of a blended, differenced float position, relative to the largest position or edge involved.
static const float kPositionError = 1e-5;

uint ghostOfTriangle(uint t, uint ghostCount)
{
    uint lo = 0;
    uint hi = ghostCount;
    for (int iteration = 0; iteration < 32 && hi - lo > 1; ++iteration)
    {
        const uint mid = (lo + hi) / 2;
        if (ghosts[mid].triangleOffset <= t)
        {
            lo = mid;
        }
        else
        {
            hi = mid;
        }
    }
    return lo;
}

float finiteOrZero(float x)
{
    return isnan(x) || isinf(x) ? 0.0 : x;
}

// True when triangleHealthy keeps the triangle 0, pq, pr, in mm, even with each corner off by up to error.
bool surelyHealthy(float2 pq, float2 pr, float originalArea, float minArea, float minSliver, float error)
{
    const float2 qr = pr - pq;
    const float edges = length(pq) + length(pr) + length(qr);
    const float area = abs(pq.x * pr.y - pq.y * pr.x) / 2.0 - error * (edges + error);
    if (!(area > 0.0) || !(area >= minArea * originalArea * (1.0 + kSlack)))
    {
        return false;
    }
    const float squares = (dot(pq, pq) + dot(pr, pr) + dot(qr, qr)) * (1.0 + kSlack) + 2.0 * error * (edges + error);
    return 4.0 * 1.73205080756887729 * area / squares >= minSliver * (1.0 + kSlack);
}

// False only when lensflareWidenedVertex's widenCorner returns false for triangle corners of job at every sample.
bool mayWiden(GhostJob job, uint3 corners)
{
    if (!(job.triangleArea > 0.0))
    {
        return false;
    }
    const PrimHeader h = header[0];
    const float sx = pass.mapX.x + pass.mapX.y;
    const float sy = pass.mapY.x + pass.mapY.y;
    const float2 scale = float2(sx, sy);
    const float2 offset = float2(pass.mapX.z + pass.mapX.w, pass.mapY.z + pass.mapY.w);
    const float size = max(pass.lightSize, 0.0);
    const float e0 = finiteOrZero(size * sx * job.jacobianXU);
    const float e1 = finiteOrZero(size * sx * job.jacobianXV);
    const float e2 = finiteOrZero(size * sy * job.jacobianYU);
    const float e3 = finiteOrZero(size * sy * job.jacobianYV);
    // The Frobenius norm bounds the light disc's extent across any edge.
    const float across = sqrt(e0 * e0 + e1 * e1 + e2 * e2 + e3 * e3) * (1.0 + kSlack);
    const float footprint = max(pass.minFootprint, 2.0 * across) * (1.0 + kSlack);
    const bool healthyKeeps = !(2.0 * across > pass.minFootprint);
    const float pixelScale = max(abs(sx), abs(sy));

    const uint traced = h.wavelengthCount;
    const uint sub = traced > 1 ? max(pass.subWavelengths, 1u) : 1u;
    for (uint s = 0; s < h.instanceCount; ++s)
    {
        const uint k = s / sub;
        const uint next = min(k + 1, traced - 1);
        const float blend = float(s % sub) / float(sub);
        float2 p[3];
        float magnitude = 0.0;
        for (int i = 0; i < 3; ++i)
        {
            const TracedRay a = rays[k * h.vertexTotal + corners[i]];
            const TracedRay b = rays[next * h.vertexTotal + corners[i]];
            p[i] = float2(a.x, a.y) + (float2(b.x, b.y) - float2(a.x, a.y)) * blend;
            const float2 pixel = scale * p[i] + offset;
            if (!(abs(pixel.x) < kNearGuard) || !(abs(pixel.y) < kNearGuard))
            {
                return true;
            }
            magnitude = max(magnitude, max(abs(p[i].x), abs(p[i].y)));
            magnitude = max(magnitude, max(abs(pixel.x), abs(pixel.y)) / pixelScale);
        }
        const float2 pq = p[1] - p[0];
        const float2 pr = p[2] - p[0];
        const float2 qr = p[2] - p[1];
        const float2 pqPixels = pq * scale;
        const float2 prPixels = pr * scale;
        const float2 qrPixels = qr * scale;
        const float longest = max(dot(pqPixels, pqPixels), max(dot(prPixels, prPixels), dot(qrPixels, qrPixels)));
        const float edge = sqrt(longest) / pixelScale;
        const float error = kPositionError * (magnitude + edge + 1.0);
        const float height = abs(pqPixels.x * prPixels.y - pqPixels.y * prPixels.x) / sqrt(longest)
            - 4.0 * error * pixelScale;
        if (height >= footprint)
        {
            continue;
        }
        if (healthyKeeps && surelyHealthy(pq, pr, job.triangleArea, h.minArea, h.minSliver, error))
        {
            continue;
        }
        return true;
    }
    return false;
}

// Kept triangle base + x of every ghost.
[shader("compute")]
[numthreads(64, 1, 1)]
void lensflare_widen_split(uint3 tid : SV_DispatchThreadID)
{
    const PrimHeader h = header[0];
    const uint t = pass.base + tid.x;
    if (t >= h.triangleTotal)
    {
        return;
    }
    const uint g = ghostOfTriangle(t, h.ghostCount);
    const GhostJob job = ghosts[g];
    if (t - job.triangleOffset >= counts[g])
    {
        return;
    }
    const uint3 corners = uint3(indices[3 * t], indices[3 * t + 1], indices[3 * t + 2]);
    const bool widen = mayWiden(job, corners);
    for (uint i = 0; i < 3; ++i)
    {
        drawIndices[3 * t + i] = widen ? h.vertexTotal : corners[i];
        widenIndices[3 * t + i] = widen ? 3 * t + i : 3 * h.triangleTotal;
    }
}
