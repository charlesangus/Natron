import resamplecore;
import coordmap;
import edgesample;

// A traced lens's image stages, after stagePassWorker() in Engine/Nodes/Filter/TracedLens.cpp:
// each output pixel resampled with the cubic filter where the lens's radial maps and breathing
// put its source, per colour channel, the alpha or a lone channel following green, then its colour
// channels lit by the illumination curve.
//
// knotBuf holds mapSize knots over field radius 0 .. rhoMax per curve: from 0 the red, green and
// blue radial scales one after another, with kWarps; from 3 * mapSize the illumination, with
// kVignettes; with kPerAxis, from 4 * mapSize the y axis's three scales, which
// otherwise follow the x axis's. With kShaded the front filter's shading follows the curves: the
// vignetting amount, LensStages::shadingExtent(), then the kShadingSize x kShadingSize grid of
// LensStages::shadingKnots(). LensStagesGpuParams in Engine/Nodes/Filter/TracedStagesGpu.cpp mirrors the block.

StructuredBuffer<float> srcBuf;
StructuredBuffer<float> knotBuf;
// outWidth x outHeight pixels at (outX1, outY1), the first at dstOffset.
RWStructuredBuffer<float> outBuf;

struct LensStagesParams
{
    // The source's pixels, the first at srcOffset, read past them by the edge mode.
    int srcX1;
    int srcY1;
    int srcX2;
    int srcY2;
    uint srcOffset;
    uint srcStride;
    int outX1;
    int outY1;
    uint outWidth;
    uint outHeight;
    uint dstOffset;
    uint dstStride;
    uint channels;
    uint flags;
    // Two bits per channel, the curve it follows; from bit 8, a bit per channel that is a colour.
    uint channelMaps;
    uint mapSize;
    float centreX;
    float centreY;
    float halfDiagonal;
    float par;
    float scaleX;
    float scaleY;
    float breathingX;
    float breathingY;
    float rhoMax;
    float spread;
    // tracedStageMaxDisplacement(), in field radii.
    float maxDisplacement;
    float coverage;
    float desqueeze;
    // LensStages::tintGain() per colour channel: the aperture's tint scaled by the vignetting amount.
    float tintR;
    float tintG;
    float tintB;
};
[[vk::push_constant]] ConstantBuffer<LensStagesParams> params;

// Mirrored in Engine/Nodes/Filter/TracedStagesGpu.cpp.
static const uint kWarps = 1;
static const uint kVignettes = 2;
static const uint kEdgeBlackFlag = 4;
static const uint kPerAxis = 8;
static const uint kShaded = 16;
static const uint kShadingSize = 33;

// LensStages::sample(): curve k linearly between its knots, rho clamped to 0 .. rhoMax.
float knots(uint k, float rho)
{
    const uint n = params.mapSize;
    const float f = clamp(rho / params.rhoMax, 0.0, 1.0) * float(n - 1);
    const uint i = min(n - 2, uint(f));
    const uint base = k * n;
    return knotBuf[base + i] + (f - float(i)) * (knotBuf[base + i + 1] - knotBuf[base + i]);
}

// LensStages::shadingAt(), the grid starting at base.
float shadingAt(uint base, float extent, float qx, float qy)
{
    const uint g = kShadingSize;
    const float fx = clamp(0.5 * (qx / extent + 1.0), 0.0, 1.0) * float(g - 1);
    const float fy = clamp(0.5 * (qy / extent + 1.0), 0.0, 1.0) * float(g - 1);
    const uint i = min(g - 2, uint(fx));
    const uint j = min(g - 2, uint(fy));
    const float tx = fx - float(i);
    const float ty = fy - float(j);
    const uint row0 = base + j * g + i;
    const uint row1 = row0 + g;
    const float bottom = knotBuf[row0] + tx * (knotBuf[row0 + 1] - knotBuf[row0]);
    const float top = knotBuf[row1] + tx * (knotBuf[row1 + 1] - knotBuf[row1]);
    return bottom + ty * (top - bottom);
}

// LensStages::illumination(), or illuminationAt() with kShaded, at the desqueezed field position
// (fieldX, fy) of radius rho. The knots carry the amount: k = 1 + a (curve - 1), so
// 1 + a (curve s - 1) is k + (k - 1 + a) (s - 1).
float illumination(float fieldX, float fy, float rho)
{
    const float r = min(max(1.0, params.coverage), params.coverage * max(0.0, rho));
    const float eff = params.spread > 0.0 ? pow(r, 1.0 / (1.0 + params.spread)) : r;
    const float k = knots(3, eff);
    if ((params.flags & kShaded) == 0u)
        return k;
    const uint head = (((params.flags & kPerAxis) != 0u) ? 7u : 4u) * params.mapSize;
    const float amount = knotBuf[head];
    const float extent = knotBuf[head + 1];
    const float toEff = rho > 0.0 ? eff / rho : 0.0;
    const float s = shadingAt(head + 2, extent, fieldX * toEff, fy * toEff);
    return k + (k - 1.0 + amount) * (s - 1.0);
}

float tintGain(uint colour)
{
    return colour == 0u ? params.tintR : (colour == 1u ? params.tintG : params.tintB);
}

ResampleSource stageSource()
{
    ResampleSource src;
    src.buf = srcBuf;
    src.offset = params.srcOffset;
    src.stride = params.srcStride;
    src.x1 = params.srcX1;
    src.y1 = params.srcY1;
    src.x2 = params.srcX2;
    src.y2 = params.srcY2;
    src.nComps = params.channels;
    src.valid = params.srcX2 > params.srcX1 && params.srcY2 > params.srcY1;
    src.edgeMode = edgeModeFromFlags(params.flags, kEdgeBlackFlag);
    return src;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void lensstages_main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= params.outWidth || tid.y >= params.outHeight)
        return;
    const uint n = params.channels;
    const uint dst = params.dstOffset + tid.y * params.dstStride + tid.x * n;
    const int x = params.outX1 + int(tid.x);
    const int y = params.outY1 + int(tid.y);
    const float fx = ((float(x) + 0.5) / params.scaleX - params.centreX) * params.par / params.halfDiagonal;
    const float fy = ((float(y) + 0.5) / params.scaleY - params.centreY) / params.halfDiagonal;
    const float fieldX = fx / params.desqueeze;
    const float rho = sqrt(fieldX * fieldX + fy * fy);
    const ResampleSource src = stageSource();
    float4 sampled[3];
    if ((params.flags & kWarps) != 0u) {
        FilterSpec spec;
        spec.filter = kFilterCubic;
        spec.lobes = 4;
        spec.B = 1.0 / 3.0;
        spec.C = 1.0 / 3.0;
        uint used = 0u;
        for (uint c = 0; c < n && c < 4; ++c)
            used |= 1u << ((params.channelMaps >> (2 * c)) & 3u);
        for (uint k = 0; k < 3; ++k) {
            sampled[k] = float4(0.0, 0.0, 0.0, 0.0);
            if ((used & (1u << k)) == 0u)
                continue;
            const float s = knots(k, rho);
            float dx = fx * params.breathingX * s - fx;
            const float scaleY = ((params.flags & kPerAxis) != 0u) ? knots(4 + k, rho) : s;
            float dy = fy * params.breathingY * scaleY - fy;
            const float d = sqrt(dx * dx + dy * dy);
            if (d > params.maxDisplacement) {
                dx *= params.maxDisplacement / d;
                dy *= params.maxDisplacement / d;
            }
            const float sx = (params.centreX + (fx + dx) * params.halfDiagonal / params.par) * params.scaleX;
            const float sy = (params.centreY + (fy + dy) * params.halfDiagonal) * params.scaleY;
            sampled[k] = sampleAt(src, sx, sy, float4(0.0, 0.0, 0.0, 0.0), false, spec, false, kWrapNone, kWrapNone, int4(0, 0, 0, 0));
        }
    } else {
        float4 v = float4(0.0, 0.0, 0.0, 0.0);
        int2 at;
        if (src.valid && edgePixel(int2(x, y), int4(src.x1, src.y1, src.x2, src.y2), src.edgeMode, at)) {
            const uint base = src.offset + uint(at.y - src.y1) * src.stride + uint(at.x - src.x1) * n;
            for (uint c = 0; c < n && c < 4; ++c)
                v[c] = srcBuf[base + c];
        }
        sampled[0] = v;
        sampled[1] = v;
        sampled[2] = v;
    }
    const bool vignettes = (params.flags & kVignettes) != 0u;
    const float gain = vignettes ? illumination(fieldX, fy, rho) : 1.0;
    for (uint c = 0; c < n && c < 4; ++c) {
        const uint map = (params.channelMaps >> (2 * c)) & 3u;
        float v = sampled[map][c];
        if (vignettes && (params.channelMaps & (1u << (8 + c))) != 0u)
            v *= gain * tintGain(map);
        outBuf[dst + c] = v;
    }
}
