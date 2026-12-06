module AnalyticCoverage;

import UtilityTypes;

// A pixel's shutter is cut into bins time bins, bin b at time (b + 0.5) / bins, and takes kAnalyticJitters rays
// through it, bin b along the ray of jitter b % kAnalyticJitters. Its time mask has bit b set where a triangle
// covers that ray at that time: bits 0 to 31 in x, 32 to 63 in y.
public static const uint kAnalyticJitters = 4;
public static const uint kAnalyticMaxBins = 64;

// KernelAnalyticFrame in UtilityKernels.h mirrors this: what RasterAnalytic's fragments and RasterAnalyticResolve
// share. The six vectors are cameraRay()'s and the window its size in pixels. slots is how many entries each
// pixel's list holds. jitters hold the offsets of the four rays from the pixel's centre, in pixels, the first two in
// jitters01 and the others in jitters23, and jitterWeights the filter weight of each. passBins holds the bin each
// pass of the frame draws, a byte each, pass p's in byte p % 4 of word p / 4.
public struct AnalyticFrame
{
    public float3 nearAtCentre;
    public uint bins;
    public float3 nearPerX;
    public uint slots;
    public float3 nearPerY;
    public int windowWidth;
    public float3 farAtCentre;
    public int windowHeight;
    public float3 farPerX;
    public uint padding0;
    public float3 farPerY;
    public uint padding1;
    public float4 jitters01;
    public float4 jitters23;
    public float4 jitterWeights;
    public uint4 passBins[4];
};

public float2 analyticJitter(AnalyticFrame frame, uint jitter)
{
    switch (jitter) {
    case 0:
        return frame.jitters01.xy;
    case 1:
        return frame.jitters01.zw;
    case 2:
        return frame.jitters23.xy;
    default:
        return frame.jitters23.zw;
    }
}

public float analyticJitterWeight(AnalyticFrame frame, uint jitter)
{
    switch (jitter) {
    case 0:
        return frame.jitterWeights.x;
    case 1:
        return frame.jitterWeights.y;
    case 2:
        return frame.jitterWeights.z;
    default:
        return frame.jitterWeights.w;
    }
}

public float binTime(uint bin, uint bins)
{
    return (float(bin) + 0.5) / float(bins);
}

// The first bin whose time is in span span of spans equal spans of the shutter, or bins past the last span.
// Counted in integers so that a bin time on a span boundary falls in one span only.
public uint firstBinOfSpan(uint span, uint spans, uint bins)
{
    const int numerator = int(2 * span * bins) - int(spans);
    if (numerator <= 0)
        return 0;
    return min((uint(numerator) + 2 * spans - 1) / (2 * spans), bins);
}

// The first bin whose time is at or after time.
public uint firstBinAtOrAfter(float time, uint bins)
{
    return uint(clamp(ceil(time * float(bins) - 0.5), 0.0, float(bins)));
}

uint wordRange(uint first, uint end, uint base)
{
    const uint low = clamp(first, base, base + 32) - base;
    const uint high = clamp(end, base, base + 32) - base;
    if (high <= low)
        return 0;
    const uint below = high == 32 ? 0xffffffffu : (1u << high) - 1u;
    return below & ~((1u << low) - 1u);
}

// The bits of bins first up to but not including end.
public uint2 binRange(uint first, uint end)
{
    return uint2(wordRange(first, end, 0), wordRange(first, end, 32));
}

// The bits of the bins that take the ray of a jitter.
public uint2 jitterBins(uint jitter)
{
    const uint word = 0x11111111u << jitter;
    return uint2(word, word);
}

public bool hasBin(uint2 mask, uint bin)
{
    const uint word = bin < 32 ? mask.x : mask.y;
    return ((word >> (bin & 31)) & 1u) != 0;
}
