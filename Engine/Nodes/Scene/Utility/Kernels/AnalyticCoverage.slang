module AnalyticCoverage;

import UtilityTypes;

// A pixel's shutter is cut into bins time bins, bin b at time (b + 0.5) / bins, and takes jitterCount rays through
// it, bin b along the ray of jitter binJitters' byte b. Its time mask has bit b set where a triangle covers that ray
// at that time: bits 0 to 31 in x, 32 to 63 in y.
public static const uint kAnalyticMaxBins = 64;
public static const uint kAnalyticMaxJitters = 64;

// KernelAnalyticFrame in UtilityKernels.h mirrors this: what RasterAnalytic's fragments and RasterAnalyticResolve
// share. The six vectors are cameraRay()'s and the window its size in pixels. slots is how many entries each
// pixel's list holds. staticJitters is how many jitters the statics hold a visibility buffer for: jitterCount, or 1
// for a frame whose statics are all empty. passBins holds the bin each pass of the frame draws, a byte each, pass p's
// in byte p % 4 of word p / 4.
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
    public uint jitterCount;
    public float3 farPerY;
    public uint staticJitters;
    public uint4 passBins[4];
};

// The frame and its jitter tables, as the kernels' frames buffer holds them. The kernels copy only frame and read
// the tables from the buffer, which spares each thread a copy of them. jitters hold the offsets of the rays from the
// pixel's centre, in pixels, and jitterWeights the filter weight of each. binJitters holds the jitter of each bin, a
// byte each, bin b's in byte b % 4 of word b / 4, and jitterMasks the bits of the bins that take each jitter's ray.
public struct AnalyticFrameTables
{
    public AnalyticFrame frame;
    public float2 jitters[kAnalyticMaxJitters];
    public float jitterWeights[kAnalyticMaxJitters];
    public uint binJitters[kAnalyticMaxBins / 4];
    public uint2 jitterMasks[kAnalyticMaxJitters];
};

public uint packedByte(uint word, uint index)
{
    return (word >> (8 * (index % 4))) & 0xffu;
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

public bool hasBin(uint2 mask, uint bin)
{
    const uint word = bin < 32 ? mask.x : mask.y;
    return ((word >> (bin & 31)) & 1u) != 0;
}
