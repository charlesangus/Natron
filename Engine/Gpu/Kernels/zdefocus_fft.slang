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
// zdefocus_fft_lines transforms `lines` lines of FFT_N points, one workgroup each, in groupshared
// memory by a Stockham radix-4 sequence with one radix-2 stage when log2(FFT_N) is odd. Point i of
// line l is at offset + l * lineStride + i * elemStride, so the same entry runs the row pass
// (lineStride nx, elemStride 1) and the column pass (lineStride 1, elemStride nx). Every loop is
// bounded by FFT_N, as lavapipe miscompiles loops bounded by push constants.

#ifndef FFT_N
#define FFT_N 256
#endif

#if (FFT_N != 64) && (FFT_N != 128) && (FFT_N != 256) && (FFT_N != 512) && (FFT_N != 1024)
#error "zdefocus_fft.slang supports FFT_N of 64, 128, 256, 512 or 1024"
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

static const uint kN = FFT_N;
static const uint kQuarter = kN / 4;
#if FFT_N == 64
static const uint kRadix4Stages = 3;
static const bool kRadix2Stage = false;
#elif FFT_N == 128
static const uint kRadix4Stages = 3;
static const bool kRadix2Stage = true;
#elif FFT_N == 512
static const uint kRadix4Stages = 4;
static const bool kRadix2Stage = true;
#elif FFT_N == 1024
static const uint kRadix4Stages = 5;
static const bool kRadix2Stage = false;
#else
static const uint kRadix4Stages = 4;
static const bool kRadix2Stage = false;
#endif

static const float kTwoPi = 6.28318530717958647692;

groupshared float2 lineData[kN];

// Uniform over a workgroup, so every thread still reaches every barrier.
bool guarded(uint slab)
{
    return (fp.guardMark == 0u) || (realBuf[fp.guardOffset + slab * fp.slabFloats] == float(fp.guardMark));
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

// One radix-4 stage of thread t after ns points: reads t + r N/4, writes its four outputs ns apart.
void radix4Stage(uint t, uint ns, float sign)
{
    const uint k = t % ns;
    const uint d = ns * 4;
    const float2 v0 = lineData[t];
    const float2 v1 = cmul(lineData[t + kQuarter], twiddle(k, d, sign));
    const float2 v2 = cmul(lineData[t + 2 * kQuarter], twiddle(2 * k, d, sign));
    const float2 v3 = cmul(lineData[t + 3 * kQuarter], twiddle(3 * k, d, sign));
    GroupMemoryBarrierWithGroupSync();
    const float2 a0 = v0 + v2;
    const float2 a1 = v0 - v2;
    const float2 a2 = v1 + v3;
    const float2 diff = v1 - v3;
    // diff times sign i: forward multiplies by -i, inverse by +i.
    const float2 a3 = float2(-sign * diff.y, sign * diff.x);
    const uint base = (t / ns) * d + k;
    lineData[base] = a0 + a2;
    lineData[base + ns] = a1 + a3;
    lineData[base + 2 * ns] = a0 - a2;
    lineData[base + 3 * ns] = a1 - a3;
    GroupMemoryBarrierWithGroupSync();
}

// The last stage when log2(N) is odd: N / 2 butterflies, two per thread, ns being N / 2, so each
// output pair lands at j and j + N / 2.
void radix2Stage(uint t, float sign)
{
    const uint half = kN / 2;
    const uint j0 = t;
    const uint j1 = t + kQuarter;
    const float2 a0 = lineData[j0];
    const float2 b0 = cmul(lineData[j0 + half], twiddle(j0, kN, sign));
    const float2 a1 = lineData[j1];
    const float2 b1 = cmul(lineData[j1 + half], twiddle(j1, kN, sign));
    GroupMemoryBarrierWithGroupSync();
    lineData[j0] = a0 + b0;
    lineData[j0 + half] = a0 - b0;
    lineData[j1] = a1 + b1;
    lineData[j1 + half] = a1 - b1;
    GroupMemoryBarrierWithGroupSync();
}

[shader("compute")]
[numthreads(kQuarter, 1, 1)]
void zdefocus_fft_lines(uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint t = gtid.x;
    const uint line = gid.y;
    const uint slab = gid.z;
    // Every thread reaches every barrier, so lines past the end only skip their loads and stores.
    const bool valid = (line < fp.lines) && guarded(slab);
    const float sign = ((fp.flags & kInverse) != 0) ? 1.0 : -1.0;
    lineData[t] = loadPoint(slab, line, t, valid);
    lineData[t + kQuarter] = loadPoint(slab, line, t + kQuarter, valid);
    lineData[t + 2 * kQuarter] = loadPoint(slab, line, t + 2 * kQuarter, valid);
    lineData[t + 3 * kQuarter] = loadPoint(slab, line, t + 3 * kQuarter, valid);
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint s = 0; s < kRadix4Stages; ++s) {
        radix4Stage(t, 1u << (2 * s), sign);
    }
    if (kRadix2Stage) {
        radix2Stage(t, sign);
    }
    storePoint(slab, line, t, valid, lineData[t]);
    storePoint(slab, line, t + kQuarter, valid, lineData[t + kQuarter]);
    storePoint(slab, line, t + 2 * kQuarter, valid, lineData[t + 2 * kQuarter]);
    storePoint(slab, line, t + 3 * kQuarter, valid, lineData[t + 3 * kQuarter]);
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

// Over nx by ny threads: the packed spectrum times plane 0's half spectrum in auxBuf, times scale.
[shader("compute")]
[numthreads(16, 16, 1)]
void zdefocus_fft_multiply(uint3 tid : SV_DispatchThreadID)
{
    const uint kx = tid.x;
    const uint ky = tid.y;
    const uint slab = tid.z;
    if ((kx < fp.nx) && (ky < fp.ny) && guarded(slab)) {
        const uint at = fp.offset + complexBase(slab) + ky * fp.nx + kx;
        specBuf[at] = cmul(specBuf[at], halfSpectrumAt(slab, 0, kx, ky)) * fp.scale;
    }
}
