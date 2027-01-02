// Two-dimensional FFT convolution passes for ZDefocus's traced gather, the GPU side of
// Engine/Nodes/Filter/BokehFft.cpp. Transforms follow pocketfft's convention: forward and inverse
// are both unscaled, so a round trip multiplies by the point count, and the scale is applied where
// the caller chooses (the multiply, or a line pass's store).
//
// A spectrum is nx x ny complex values, row by row, from `offset` in specBuf. Two real planes a and
// b of realWidth x realHeight, realStride floats per row, are transformed together as z = a + ib;
// the zero padding up to nx x ny is implied by the loads. split turns such a spectrum into the two
// planes' half spectra, the layout BokehFft keeps: nx / 2 + 1 columns of ny bins, each column
// contiguous, plane p from auxOffset + p * auxPlaneStride in auxBuf. merge rebuilds the packed
// spectrum from two half spectra, and multiply scales a packed spectrum by one half spectrum. As
// convolution with a real kernel is linear, the packed spectrum times the kernel's spectrum is the
// packed spectrum of both planes' convolutions, so an image pair never needs the split.
//
// zdefocus_fft_lines transforms `lines` lines of FFT_N points, kLines of them per workgroup, in
// groupshared memory by a Stockham sequence of radix-4 stages, then a radix-2 stage when FFT_N's
// power of two is odd, then a radix-3 or radix-5 stage when FFT_N has that factor. Point i of line
// l is at offset + l * lineStride + i * elemStride, so the same entry runs the row pass (lineStride
// nx, elemStride 1) and the column pass (lineStride 1, elemStride nx); the column pass loads and
// stores a workgroup's lines side by side, so that neighbouring threads touch neighbouring points.
// Every loop is bounded by constants, as lavapipe miscompiles loops bounded by push constants.

#ifndef FFT_N
#define FFT_N 256
#endif

#if (FFT_N != 64) && (FFT_N != 80) && (FFT_N != 96) && (FFT_N != 128) && (FFT_N != 160) && (FFT_N != 192) && (FFT_N != 256) && (FFT_N != 320) && (FFT_N != 384) && (FFT_N != 512) && (FFT_N != 640) && (FFT_N != 768) && (FFT_N != 1024)
#error "zdefocus_fft.slang supports FFT_N from 64 to 1024 that is a power of two, or 3 or 5 times one"
#endif

RWStructuredBuffer<float> realBuf;
RWStructuredBuffer<float2> specBuf;
RWStructuredBuffer<float2> auxBuf;

struct ZDefocusFftParams
{
    uint lines;
    uint offset;
    uint lineStride;
    uint elemStride;
    uint flags;
    float scale;
    uint realOffsetA;
    uint realOffsetB;
    uint realStride;
    uint realWidth;
    uint realHeight;
    uint nx;
    uint ny;
    uint auxOffset;
    uint auxPlaneStride;
    // With a guardMark other than 0, a pass does nothing unless realBuf[guardOffset] holds it.
    uint guardOffset;
    uint guardMark;
    // A dispatch's z runs over side-by-side transforms: transform z reads and writes every offset,
    // in floats, z * slabFloats past transform 0's, an even count so that float2 runs stay aligned.
    uint slabFloats;
};
[[vk::push_constant]] ConstantBuffer<ZDefocusFftParams> fp;

// Mirrored in Tests/Native/ZDefocusFftGpu_Test.cpp.
static const uint kInverse = 1;
// The lines pass reads the real planes, line l being row l, instead of specBuf.
static const uint kLoadReal = 2;
// The lines pass writes the real and imaginary parts, scaled, to the real planes instead of specBuf.
static const uint kStoreReal = 4;
// Plane b exists; without it the imaginary part is loaded as 0 and dropped on a store.
static const uint kHasB = 8;
// The blocks of one kernel piece share its spectrum: the float after a block's guard holds the
// block whose transforms compute it. The lines pass and split then run for that block alone, and
// multiply reads its half spectrum.
static const uint kSharedKernel = 16;

static const uint kN = FFT_N;
static const uint kQuarter = kN / 4;
#if FFT_N == 64
static const uint kRadix4Stages = 3;
static const bool kRadix2Stage = false;
static const uint kOddRadix = 1;
#elif FFT_N == 80
static const uint kRadix4Stages = 2;
static const bool kRadix2Stage = false;
static const uint kOddRadix = 5;
#elif FFT_N == 96
static const uint kRadix4Stages = 2;
static const bool kRadix2Stage = true;
static const uint kOddRadix = 3;
#elif FFT_N == 128
static const uint kRadix4Stages = 3;
static const bool kRadix2Stage = true;
static const uint kOddRadix = 1;
#elif FFT_N == 160
static const uint kRadix4Stages = 2;
static const bool kRadix2Stage = true;
static const uint kOddRadix = 5;
#elif FFT_N == 192
static const uint kRadix4Stages = 3;
static const bool kRadix2Stage = false;
static const uint kOddRadix = 3;
#elif FFT_N == 320
static const uint kRadix4Stages = 3;
static const bool kRadix2Stage = false;
static const uint kOddRadix = 5;
#elif FFT_N == 384
static const uint kRadix4Stages = 3;
static const bool kRadix2Stage = true;
static const uint kOddRadix = 3;
#elif FFT_N == 512
static const uint kRadix4Stages = 4;
static const bool kRadix2Stage = true;
static const uint kOddRadix = 1;
#elif FFT_N == 640
static const uint kRadix4Stages = 3;
static const bool kRadix2Stage = true;
static const uint kOddRadix = 5;
#elif FFT_N == 768
static const uint kRadix4Stages = 4;
static const bool kRadix2Stage = false;
static const uint kOddRadix = 3;
#elif FFT_N == 1024
static const uint kRadix4Stages = 5;
static const bool kRadix2Stage = false;
static const uint kOddRadix = 1;
#else
static const uint kRadix4Stages = 4;
static const bool kRadix2Stage = false;
static const uint kOddRadix = 1;
#endif
// The points before the odd stage, its butterflies' spacing.
static const uint kOddSpan = kN / kOddRadix;

// The lines a workgroup transforms: the most, a power of two, whose points and twiddles stay within
// the 16 KiB of groupshared memory every Vulkan device offers. Mirrored in ZDefocus.cpp's
// gpuFftLinesPerGroup() and Tests/Native/ZDefocusFftGpu_Test.cpp.
#if FFT_N <= 64
static const uint kLines = 16;
#elif FFT_N <= 128
static const uint kLines = 8;
#elif FFT_N <= 256
static const uint kLines = 4;
#elif FFT_N <= 512
static const uint kLines = 2;
#else
static const uint kLines = 1;
#endif
static const uint kThreads = kLines * kQuarter;
// One point of padding a line when lines share a workgroup, so that the column pass's side-by-side
// stores into different lines fall in different banks.
static const uint kLineStride = (kLines > 1) ? kN + 1 : kN;

static const float kTwoPi = 6.28318530717958647692;

groupshared float2 lineData[kLines * kLineStride];
// e^(sign 2 pi i j / N), every twiddle a stage takes being one of these.
groupshared float2 twiddles[kN];

bool guardedBy(uint slab, bool sharedKernel)
{
    if (fp.guardMark == 0u) {
        return true;
    }
    const uint at = fp.guardOffset + slab * fp.slabFloats;
    return (realBuf[at] == float(fp.guardMark)) && (!sharedKernel || (realBuf[at + 1] == float(slab)));
}

// Uniform over a workgroup, so every thread still reaches every barrier.
bool guarded(uint slab)
{
    return guardedBy(slab, (fp.flags & kSharedKernel) != 0);
}

uint realBase(uint slab)
{
    return slab * fp.slabFloats;
}

uint complexBase(uint slab)
{
    return slab * (fp.slabFloats / 2u);
}

float2 cmul(float2 a, float2 b)
{
    return float2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x);
}

float2 conjugate(float2 a)
{
    return float2(a.x, -a.y);
}

// a times sign i: forward multiplies by -i, inverse by +i.
float2 timesSignI(float2 a, float sign)
{
    return float2(-sign * a.y, sign * a.x);
}

// e^(sign 2 pi i k / d) for 0 <= k < d, the angle taken within [-pi, pi] where sin and cos are
// most accurate.
float2 twiddle(uint k, uint d, float sign)
{
    const int signedK = (2 * k > d) ? int(k) - int(d) : int(k);
    const float angle = sign * kTwoPi * float(signedK) / float(d);
    float s;
    float c;
    sincos(angle, s, c);
    return float2(c, s);
}

// The twiddle of k over d dividing kN, as twiddle(k kN / d, kN, sign). With kN a power of two that
// is the float twiddle(k, d, sign) gives, as k and d scaled by a power of two give the same angle.
float2 twiddleOf(uint k, uint d)
{
    return twiddles[k * (kN / d)];
}

float2 loadPoint(uint slab, uint line, uint i, bool valid)
{
    float2 v = float2(0.0, 0.0);
    if (valid) {
        if ((fp.flags & kLoadReal) != 0) {
            if ((line < fp.realHeight) && (i < fp.realWidth)) {
                const uint at = realBase(slab) + line * fp.realStride + i;
                v.x = realBuf[fp.realOffsetA + at];
                if ((fp.flags & kHasB) != 0) {
                    v.y = realBuf[fp.realOffsetB + at];
                }
            }
        } else {
            v = specBuf[fp.offset + complexBase(slab) + line * fp.lineStride + i * fp.elemStride];
        }
    }
    return v;
}

void storePoint(uint slab, uint line, uint i, bool valid, float2 v)
{
    const float2 scaled = v * fp.scale;
    if (valid) {
        if ((fp.flags & kStoreReal) != 0) {
            if ((line < fp.realHeight) && (i < fp.realWidth)) {
                const uint at = realBase(slab) + line * fp.realStride + i;
                realBuf[fp.realOffsetA + at] = scaled.x;
                if ((fp.flags & kHasB) != 0) {
                    realBuf[fp.realOffsetB + at] = scaled.y;
                }
            }
        } else {
            specBuf[fp.offset + complexBase(slab) + line * fp.lineStride + i * fp.elemStride] = scaled;
        }
    }
}

// Point e of the workgroup's kLines * kN: with neighbouring lines neighbours in memory, as in the
// column pass, the lines vary fastest, and otherwise the points do.
void pointOf(uint e, bool across, out uint c, out uint i)
{
    if (across) {
        c = e % kLines;
        i = e / kLines;
    } else {
        c = e / kN;
        i = e % kN;
    }
}

// One radix-4 stage of thread t of line c after ns points: reads t + r N/4, writes its four outputs
// ns apart.
void radix4Stage(uint c, uint t, uint ns, float sign)
{
    const uint at = c * kLineStride;
    const uint k = t % ns;
    const uint d = ns * 4;
    const float2 v0 = lineData[at + t];
    const float2 v1 = cmul(lineData[at + t + kQuarter], twiddleOf(k, d));
    const float2 v2 = cmul(lineData[at + t + 2 * kQuarter], twiddleOf(2 * k, d));
    const float2 v3 = cmul(lineData[at + t + 3 * kQuarter], twiddleOf(3 * k, d));
    GroupMemoryBarrierWithGroupSync();
    const float2 a0 = v0 + v2;
    const float2 a1 = v0 - v2;
    const float2 a2 = v1 + v3;
    const float2 a3 = timesSignI(v1 - v3, sign);
    const uint base = at + (t / ns) * d + k;
    lineData[base] = a0 + a2;
    lineData[base + ns] = a1 + a3;
    lineData[base + 2 * ns] = a0 - a2;
    lineData[base + 3 * ns] = a1 - a3;
    GroupMemoryBarrierWithGroupSync();
}

// The radix-2 stage after ns points: N / 2 butterflies, two per thread, each reading j and
// j + N / 2.
void radix2Stage(uint c, uint t, uint ns)
{
    const uint at = c * kLineStride;
    const uint half = kN / 2;
    const uint j0 = t;
    const uint j1 = t + kQuarter;
    const uint k0 = j0 % ns;
    const uint k1 = j1 % ns;
    const float2 a0 = lineData[at + j0];
    const float2 b0 = cmul(lineData[at + j0 + half], twiddleOf(k0, 2 * ns));
    const float2 a1 = lineData[at + j1];
    const float2 b1 = cmul(lineData[at + j1 + half], twiddleOf(k1, 2 * ns));
    GroupMemoryBarrierWithGroupSync();
    const uint base0 = at + (j0 / ns) * 2 * ns + k0;
    const uint base1 = at + (j1 / ns) * 2 * ns + k1;
    lineData[base0] = a0 + b0;
    lineData[base0 + ns] = a0 - b0;
    lineData[base1] = a1 + b1;
    lineData[base1 + ns] = a1 - b1;
    GroupMemoryBarrierWithGroupSync();
}

// The last stage when kN is 3 times a power of two, kOddSpan points before it: kN / 3 butterflies,
// up to two per thread, each reading j + r kN / 3.
void radix3Stage(uint c, uint t, float sign)
{
    const uint at = c * kLineStride;
    const uint ns = kOddSpan;
    const float halfRoot3 = 0.866025403784438646764;
    float2 y0[2];
    float2 y1[2];
    float2 y2[2];
    [ForceUnroll]
    for (uint q = 0; q < 2; ++q) {
        const uint j = min(t + q * kQuarter, ns - 1);
        const float2 v0 = lineData[at + j];
        const float2 v1 = cmul(lineData[at + j + ns], twiddleOf(j, 3 * ns));
        const float2 v2 = cmul(lineData[at + j + 2 * ns], twiddleOf(2 * j, 3 * ns));
        const float2 s = v1 + v2;
        const float2 m = v0 - 0.5 * s;
        const float2 r = timesSignI(v1 - v2, sign) * halfRoot3;
        y0[q] = v0 + s;
        y1[q] = m + r;
        y2[q] = m - r;
    }
    GroupMemoryBarrierWithGroupSync();
    [ForceUnroll]
    for (uint q = 0; q < 2; ++q) {
        const uint j = t + q * kQuarter;
        if (j < ns) {
            lineData[at + j] = y0[q];
            lineData[at + j + ns] = y1[q];
            lineData[at + j + 2 * ns] = y2[q];
        }
    }
    GroupMemoryBarrierWithGroupSync();
}

// The last stage when kN is 5 times a power of two, kOddSpan points before it: kN / 5 butterflies,
// at most one per thread, each reading j + r kN / 5.
void radix5Stage(uint c, uint t, float sign)
{
    const uint at = c * kLineStride;
    const uint ns = kOddSpan;
    const float c1 = 0.309016994374947424102;
    const float c2 = -0.809016994374947424102;
    const float s1 = 0.951056516295153572116;
    const float s2 = 0.587785252292473129169;
    const uint j = min(t, ns - 1);
    const float2 v0 = lineData[at + j];
    const float2 v1 = cmul(lineData[at + j + ns], twiddleOf(j, 5 * ns));
    const float2 v2 = cmul(lineData[at + j + 2 * ns], twiddleOf(2 * j, 5 * ns));
    const float2 v3 = cmul(lineData[at + j + 3 * ns], twiddleOf(3 * j, 5 * ns));
    const float2 v4 = cmul(lineData[at + j + 4 * ns], twiddleOf(4 * j, 5 * ns));
    const float2 a1 = v1 + v4;
    const float2 a2 = v2 + v3;
    const float2 b1 = v1 - v4;
    const float2 b2 = v2 - v3;
    const float2 m1 = v0 + c1 * a1 + c2 * a2;
    const float2 m2 = v0 + c2 * a1 + c1 * a2;
    const float2 r1 = timesSignI(s1 * b1 + s2 * b2, sign);
    const float2 r2 = timesSignI(s2 * b1 - s1 * b2, sign);
    GroupMemoryBarrierWithGroupSync();
    if (t < ns) {
        lineData[at + j] = v0 + a1 + a2;
        lineData[at + j + ns] = m1 + r1;
        lineData[at + j + 2 * ns] = m2 + r2;
        lineData[at + j + 3 * ns] = m2 - r2;
        lineData[at + j + 4 * ns] = m1 - r1;
    }
    GroupMemoryBarrierWithGroupSync();
}

[shader("compute")]
[numthreads(kThreads, 1, 1)]
void zdefocus_fft_lines(uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint slab = gid.z;
    // Uniform over the workgroup: a skipped block's workgroups end before any barrier.
    if (guarded(slab)) {
        const uint t = gtid.x;
        const uint first = gid.y * kLines;
        const float sign = ((fp.flags & kInverse) != 0) ? 1.0 : -1.0;
        const bool across = fp.lineStride == 1u;
        [ForceUnroll]
        for (uint q = 0; q < (kN + kThreads - 1) / kThreads; ++q) {
            const uint j = t + q * kThreads;
            if (j < kN) {
                twiddles[j] = twiddle(j, kN, sign);
            }
        }
        [ForceUnroll]
        for (uint q = 0; q < 4; ++q) {
            uint c;
            uint i;
            pointOf(t + q * kThreads, across, c, i);
            lineData[c * kLineStride + i] = loadPoint(slab, first + c, i, first + c < fp.lines);
        }
        GroupMemoryBarrierWithGroupSync();
        const uint c = t / kQuarter;
        const uint u = t % kQuarter;
        uint ns = 1u;
        [ForceUnroll]
        for (uint s = 0; s < kRadix4Stages; ++s) {
            radix4Stage(c, u, ns, sign);
            ns *= 4u;
        }
        if (kRadix2Stage) {
            radix2Stage(c, u, ns);
            ns *= 2u;
        }
        if (kOddRadix == 3) {
            radix3Stage(c, u, sign);
        } else if (kOddRadix == 5) {
            radix5Stage(c, u, sign);
        }
        [ForceUnroll]
        for (uint q = 0; q < 4; ++q) {
            uint c;
            uint i;
            pointOf(t + q * kThreads, across, c, i);
            storePoint(slab, first + c, i, first + c < fp.lines, lineData[c * kLineStride + i]);
        }
    }
}

// Bin (kx, ky) of the half spectrum of plane p, for any kx of the full spectrum: past nx / 2 it is
// the conjugate of the mirrored bin, as the plane is real.
float2 halfSpectrumAt(uint slab, uint plane, uint kx, uint ky)
{
    const uint bins = fp.nx / 2 + 1;
    const bool mirrored = kx >= bins;
    const uint hx = mirrored ? fp.nx - kx : kx;
    const uint hy = (mirrored && (ky != 0)) ? fp.ny - ky : ky;
    const float2 v = auxBuf[fp.auxOffset + complexBase(slab) + plane * fp.auxPlaneStride + hx * fp.ny + hy];
    return mirrored ? conjugate(v) : v;
}

// Over nx / 2 + 1 by ny threads: A = (Z(k) + conj(Z(-k))) / 2 and B = (Z(k) - conj(Z(-k))) / 2i.
[shader("compute")]
[numthreads(16, 16, 1)]
void zdefocus_fft_split(uint3 tid : SV_DispatchThreadID)
{
    const uint kx = tid.x;
    const uint ky = tid.y;
    const uint slab = tid.z;
    if ((kx < fp.nx / 2 + 1) && (ky < fp.ny) && guarded(slab)) {
        const uint mx = (kx == 0) ? 0 : fp.nx - kx;
        const uint my = (ky == 0) ? 0 : fp.ny - ky;
        const float2 z = specBuf[fp.offset + complexBase(slab) + ky * fp.nx + kx];
        const float2 zm = conjugate(specBuf[fp.offset + complexBase(slab) + my * fp.nx + mx]);
        const uint at = fp.auxOffset + complexBase(slab) + kx * fp.ny + ky;
        auxBuf[at] = (z + zm) * (0.5 * fp.scale);
        if ((fp.flags & kHasB) != 0) {
            const float2 d = z - zm;
            auxBuf[at + fp.auxPlaneStride] = float2(d.y, -d.x) * (0.5 * fp.scale);
        }
    }
}

// Over nx by ny threads: Z = A + iB from the half spectra, B taken as 0 without kHasB.
[shader("compute")]
[numthreads(16, 16, 1)]
void zdefocus_fft_merge(uint3 tid : SV_DispatchThreadID)
{
    const uint kx = tid.x;
    const uint ky = tid.y;
    const uint slab = tid.z;
    if ((kx < fp.nx) && (ky < fp.ny) && guarded(slab)) {
        float2 z = halfSpectrumAt(slab, 0, kx, ky);
        if ((fp.flags & kHasB) != 0) {
            const float2 b = halfSpectrumAt(slab, 1, kx, ky);
            z += float2(-b.y, b.x);
        }
        specBuf[fp.offset + complexBase(slab) + ky * fp.nx + kx] = z * fp.scale;
    }
}

// Over nx by ny threads: the packed spectrum times plane 0's half spectrum in auxBuf, times scale;
// with kSharedKernel, the half spectrum of the block the float after the guard names.
[shader("compute")]
[numthreads(16, 16, 1)]
void zdefocus_fft_multiply(uint3 tid : SV_DispatchThreadID)
{
    const uint kx = tid.x;
    const uint ky = tid.y;
    const uint slab = tid.z;
    if ((kx < fp.nx) && (ky < fp.ny) && guardedBy(slab, false)) {
        const uint kernelSlab = ((fp.flags & kSharedKernel) != 0) ? uint(realBuf[fp.guardOffset + slab * fp.slabFloats + 1]) : slab;
        const uint at = fp.offset + complexBase(slab) + ky * fp.nx + kx;
        specBuf[at] = cmul(specBuf[at], halfSpectrumAt(kernelSlab, 0, kx, ky)) * fp.scale;
    }
}
