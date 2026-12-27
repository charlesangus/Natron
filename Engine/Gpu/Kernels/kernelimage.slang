import edgesample;
import resamplecore;

// Resampler::interpolate and imageKernelLimitPosition for GLSL generated from an image kernel:
// slang_add_glsl_functions keeps kernelImageSample, kernelImageLimit and what they call, renamed
// kImageSample and kImageLimit, and drops the entry. The generated shader defines
//
//   float kImageWord(uint index)
//
// after them, returning float `index` of the buffer bound for input kImageSlot. lavapipe inlines it
// too, so it must also have a single return. kImageSample is large and is inlined at every call: a
// shader with several reads should call it from one place, or drivers take long to compile it.

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> kernelImageSink;
[[vk::binding(1, 0)]] StructuredBuffer<float> kernelImageSource;

static uint kernelImageSlot;

// Resampler::interpolate without clamping, at (x, y) in the pixels of the image in `slot`. That image
// covers `bounds` (x1, y1, x2, y2), with (x1, y1) at float `offset` of its buffer and rows `stride`
// floats apart. Zero in the components it does not have, everywhere when it has no pixels, and for a
// position that is not finite, where interpolate would read the edge.
float4
kernelImageSample(uint slot, int4 bounds, uint offset, uint stride, uint nComps, float x, float y, uint filter, int lobes, float B, float C, uint edgeMode)
{
    kernelImageSlot = slot;

    ResampleSource src;
    src.buf = kernelImageSource;
    src.offset = offset;
    src.stride = stride;
    src.x1 = bounds.x;
    src.y1 = bounds.y;
    src.x2 = bounds.z;
    src.y2 = bounds.w;
    src.nComps = nComps;
    src.valid = nComps > 0 && bounds.x < bounds.z && bounds.y < bounds.w && isFiniteBits(x) && isFiniteBits(y);
    src.edgeMode = edgeMode;

    FilterSpec spec;
    spec.filter = filter;
    spec.lobes = lobes;
    spec.B = B;
    spec.C = C;

    const FF px = ffMake(x, 0.0);
    const FF py = ffMake(y, 0.0);
    float4 result = float4(0.0, 0.0, 0.0, 0.0);
    if (filter <= kFilterBox) {
        cellPixel(src, int2(toPos(px).i, toPos(py).i), result);
    } else {
        const FF one = ffMake(1.0, 0.0);
        kernelSample(src, spec, false, tapAxis(spec, px, one), tapAxis(spec, py, one), result);
    }
    return result;
}

// imageKernelLimitPosition's kSlack.
static const float kLimitSlack = 1.0 / 256.0;

// imageKernelLimitPosition on one axis: where a read at `position`, in a kernel run at `centre` that
// declares `radius`, takes place. Infinity, which kernelImageSample reads as zero, where that
// function finds the read black.
float
kernelImageLimit(float centre, float radius, uint edgeMode, float position)
{
    const FF distance = ffTwoSum(position, -centre);
    const FF magnitude = distance.hi < 0.0 ? ffNeg(distance) : distance;
    const bool past = ffLess(ffTwoSum(radius, kLimitSlack), magnitude);
    float limited = asfloat(0x7f800000u);
    if (isFiniteBits(position) && !(edgeMode == kEdgeBlack && past)) {
        limited = min(max(position, centre - radius), centre + radius);
    }
    return limited;
}

// Every argument comes from the buffer so that slangc cannot specialise the functions on a constant.
[shader("compute")]
[numthreads(1, 1, 1)]
void
kernelimage_glsl(uint3 tid : SV_DispatchThreadID)
{
    const int4 bounds = int4(int(kernelImageSink[1]), int(kernelImageSink[2]), int(kernelImageSink[3]), int(kernelImageSink[4]));
    const float4 v = kernelImageSample(kernelImageSink[0], bounds, kernelImageSink[5], kernelImageSink[6], kernelImageSink[7],
                                       asfloat(kernelImageSink[8]), asfloat(kernelImageSink[9]), kernelImageSink[10],
                                       int(kernelImageSink[11]), asfloat(kernelImageSink[12]), asfloat(kernelImageSink[13]),
                                       kernelImageSink[14]);
    kernelImageSink[15] = asuint(v.x);
    kernelImageSink[16] = asuint(v.y);
    kernelImageSink[17] = asuint(v.z);
    kernelImageSink[18] = asuint(v.w);
    kernelImageSink[19] = kernelImageSlot;
    const float limited = kernelImageLimit(asfloat(kernelImageSink[20]), asfloat(kernelImageSink[21]), kernelImageSink[22],
                                           asfloat(kernelImageSink[23]));
    kernelImageSink[24] = asuint(limited);
}
