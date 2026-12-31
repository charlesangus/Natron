/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Tests/Native/NativeGpuParity.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

// BokehFft.cpp includes pocketfft the same way; a TU built with its thread pool would give the
// shared inline templates two definitions.
#define POCKETFFT_NO_MULTITHREADING
#include "libs/pocketfft/pocketfft_hdronly.h"

NATRON_NAMESPACE_USING

// zdefocus_fft.slang's passes against pocketfft in double: forward transforms of two real planes
// packed as one complex, split into half spectra; round trips; and convolutions with a real kernel.

namespace {

// Mirror zdefocus_fft.slang's flags and ZDefocusFftParams.
const uint32_t kFftInverse = 1;
const uint32_t kFftLoadReal = 2;
const uint32_t kFftStoreReal = 4;
const uint32_t kFftHasB = 8;

struct FftParams {
    uint32_t lines = 0;
    uint32_t offset = 0;
    uint32_t lineStride = 0;
    uint32_t elemStride = 0;
    uint32_t flags = 0;
    float scale = 1.f;
    uint32_t realOffsetA = 0;
    uint32_t realOffsetB = 0;
    uint32_t realStride = 0;
    uint32_t realWidth = 0;
    uint32_t realHeight = 0;
    uint32_t nx = 0;
    uint32_t ny = 0;
    uint32_t auxOffset = 0;
    uint32_t auxPlaneStride = 0;
    uint32_t guardOffset = 0;
    uint32_t guardMark = 0;
    uint32_t slabFloats = 0;
};

enum class FftEntry {
    Lines64,
    Lines80,
    Lines96,
    Lines128,
    Lines160,
    Lines192,
    Lines256,
    Lines320,
    Lines384,
    Lines512,
    Lines640,
    Lines768,
    Lines1024,
    Split,
    Merge,
    Multiply
};

FftEntry
linesEntry(int n)
{
    switch (n) {
    case 64:
        return FftEntry::Lines64;
    case 80:
        return FftEntry::Lines80;
    case 96:
        return FftEntry::Lines96;
    case 128:
        return FftEntry::Lines128;
    case 160:
        return FftEntry::Lines160;
    case 192:
        return FftEntry::Lines192;
    case 320:
        return FftEntry::Lines320;
    case 384:
        return FftEntry::Lines384;
    case 512:
        return FftEntry::Lines512;
    case 640:
        return FftEntry::Lines640;
    case 768:
        return FftEntry::Lines768;
    case 1024:
        return FftEntry::Lines1024;
    default:
        break;
    }

    return FftEntry::Lines256;
}

struct FftShape {
    int nx;
    int ny;
};

std::ostream&
operator<<(std::ostream& s,
           const FftShape& shape)
{
    return s << shape.nx << "x" << shape.ny;
}

std::size_t
points(const FftShape& s)
{
    return (std::size_t)s.nx * (std::size_t)s.ny;
}

std::size_t
halfBins(const FftShape& s)
{
    return ((std::size_t)s.nx / 2 + 1) * (std::size_t)s.ny;
}

FftParams
shapeParams(const FftShape& s)
{
    FftParams p;
    p.nx = (uint32_t)s.nx;
    p.ny = (uint32_t)s.ny;
    p.realStride = (uint32_t)s.nx;
    p.auxPlaneStride = (uint32_t)halfBins(s);

    return p;
}

template <typename Rec>
void
recordLines(Rec& rec,
            int n,
            int lines,
            FftParams p)
{
    p.lines = (uint32_t)lines;
    // zdefocus_fft.slang's kLines: the lines one workgroup transforms side by side.
    const uint32_t perGroup = (n <= 64) ? 16 : (n <= 128) ? 8
        : (n <= 256)                                      ? 4
        : (n <= 512)                                      ? 2
                                                          : 1;
    rec.dispatch(linesEntry(n), p, { perGroup * (uint32_t)n / 4, ((uint32_t)lines + perGroup - 1) / perGroup, 1 });
    rec.barrier();
}

// The packed spectrum, at 0 in specBuf, of the width x height planes at realA and realB.
template <typename Rec>
void
recordForward(Rec& rec,
              const FftShape& s,
              uint32_t realA,
              uint32_t realB,
              bool hasB,
              int width,
              int height)
{
    FftParams p = shapeParams(s);
    p.flags = kFftLoadReal | (hasB ? kFftHasB : 0u);
    p.realOffsetA = realA;
    p.realOffsetB = realB;
    p.realWidth = (uint32_t)width;
    p.realHeight = (uint32_t)height;
    p.lineStride = (uint32_t)s.nx;
    p.elemStride = 1;
    recordLines(rec, s.nx, s.ny, p);
    p.flags = 0;
    p.lineStride = 1;
    p.elemStride = (uint32_t)s.nx;
    recordLines(rec, s.ny, s.nx, p);
}

// The whole nx x ny planes at outA and outB from the packed spectrum at 0, times scale.
template <typename Rec>
void
recordInverse(Rec& rec,
              const FftShape& s,
              uint32_t outA,
              uint32_t outB,
              bool hasB,
              float scale)
{
    FftParams p = shapeParams(s);
    p.flags = kFftInverse;
    p.lineStride = 1;
    p.elemStride = (uint32_t)s.nx;
    recordLines(rec, s.ny, s.nx, p);
    p.flags = kFftInverse | kFftStoreReal | (hasB ? kFftHasB : 0u);
    p.realOffsetA = outA;
    p.realOffsetB = outB;
    p.realWidth = (uint32_t)s.nx;
    p.realHeight = (uint32_t)s.ny;
    p.lineStride = (uint32_t)s.nx;
    p.elemStride = 1;
    p.scale = scale;
    recordLines(rec, s.nx, s.ny, p);
}

template <typename Rec>
void
recordSplit(Rec& rec,
            const FftShape& s,
            bool hasB)
{
    FftParams p = shapeParams(s);
    p.flags = hasB ? kFftHasB : 0u;
    rec.dispatch(FftEntry::Split, p, { (uint32_t)s.nx / 2 + 1, (uint32_t)s.ny, 1 });
    rec.barrier();
}

template <typename Rec>
void
recordMerge(Rec& rec,
            const FftShape& s,
            bool hasB)
{
    FftParams p = shapeParams(s);
    p.flags = hasB ? kFftHasB : 0u;
    rec.dispatch(FftEntry::Merge, p, { (uint32_t)s.nx, (uint32_t)s.ny, 1 });
    rec.barrier();
}

// The packed spectrum at 0 times the half spectrum at auxOffset, times scale.
template <typename Rec>
void
recordMultiply(Rec& rec,
               const FftShape& s,
               uint32_t auxOffset,
               float scale)
{
    FftParams p = shapeParams(s);
    p.auxOffset = auxOffset;
    p.scale = scale;
    rec.dispatch(FftEntry::Multiply, p, { (uint32_t)s.nx, (uint32_t)s.ny, 1 });
    rec.barrier();
}

// An nx x ny plane, row by row, whose first width x height pixels hold values in -0.75 .. 1.25 and
// the rest 0.
std::vector<float>
paddedPlane(const FftShape& s,
            int width,
            int height,
            uint32_t seed)
{
    std::vector<float> plane(points(s), 0.f);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            uint32_t h = (uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u ^ seed * 83492791u;
            h ^= h >> 13;
            h *= 0x5bd1e995u;
            h ^= h >> 15;
            plane[(std::size_t)y * s.nx + x] = (float)(h % 20001u) / 10000.f - 0.75f;
        }
    }

    return plane;
}

// A kw x kh kernel at the plane's origin, lopsided so that a flipped or transposed transform
// shows.
std::vector<float>
kernelPlane(const FftShape& s,
            int kw,
            int kh)
{
    std::vector<float> plane(points(s), 0.f);
    double sum = 0.;
    for (int y = 0; y < kh; ++y) {
        for (int x = 0; x < kw; ++x) {
            const double dx = (x - 0.3 * kw) / kw;
            const double dy = (y - 0.6 * kh) / kh;
            const double w = std::exp(-6. * (dx * dx + 2. * dy * dy)) * (1. + 0.5 * dx);
            plane[(std::size_t)y * s.nx + x] = (float)w;
            sum += w;
        }
    }
    for (float& v : plane) {
        v = (float)(v / sum);
    }

    return plane;
}

// pocketfft's half spectrum of a real nx x ny plane, nx / 2 + 1 columns of ny bins as the split
// writes it.
std::vector<std::complex<double>>
referenceHalfSpectrum(const FftShape& s,
                      const std::vector<float>& plane)
{
    const std::size_t bins = (std::size_t)s.nx / 2 + 1;
    std::vector<double> in(plane.begin(), plane.end());
    std::vector<std::complex<double>> rows(bins * (std::size_t)s.ny);
    const pocketfft::shape_t shape { (std::size_t)s.ny, (std::size_t)s.nx };
    const pocketfft::stride_t strideIn { (ptrdiff_t)(s.nx * sizeof(double)), (ptrdiff_t)sizeof(double) };
    const pocketfft::stride_t strideOut { (ptrdiff_t)(bins * sizeof(std::complex<double>)), (ptrdiff_t)sizeof(std::complex<double>) };
    pocketfft::r2c(shape, strideIn, strideOut, pocketfft::shape_t { 0, 1 }, true, in.data(), rows.data(), 1.);
    std::vector<std::complex<double>> columns(rows.size());
    for (std::size_t ky = 0; ky < (std::size_t)s.ny; ++ky) {
        for (std::size_t kx = 0; kx < bins; ++kx) {
            columns[kx * (std::size_t)s.ny + ky] = rows[ky * bins + kx];
        }
    }

    return columns;
}

// The circular convolution of plane with kernel over nx x ny, through pocketfft.
std::vector<double>
referenceConvolution(const FftShape& s,
                     const std::vector<float>& plane,
                     const std::vector<float>& kernel)
{
    const std::size_t bins = (std::size_t)s.nx / 2 + 1;
    std::vector<double> in(plane.begin(), plane.end());
    std::vector<double> k(kernel.begin(), kernel.end());
    std::vector<std::complex<double>> a(bins * (std::size_t)s.ny);
    std::vector<std::complex<double>> b(a.size());
    const pocketfft::shape_t shape { (std::size_t)s.ny, (std::size_t)s.nx };
    const pocketfft::shape_t axes { 0, 1 };
    const pocketfft::stride_t realStride { (ptrdiff_t)(s.nx * sizeof(double)), (ptrdiff_t)sizeof(double) };
    const pocketfft::stride_t specStride { (ptrdiff_t)(bins * sizeof(std::complex<double>)), (ptrdiff_t)sizeof(std::complex<double>) };
    pocketfft::r2c(shape, realStride, specStride, axes, true, in.data(), a.data(), 1.);
    pocketfft::r2c(shape, realStride, specStride, axes, true, k.data(), b.data(), 1.);
    for (std::size_t i = 0; i < a.size(); ++i) {
        a[i] *= b[i];
    }
    std::vector<double> out(points(s));
    pocketfft::c2r(shape, specStride, realStride, axes, false, a.data(), out.data(), 1. / (double)points(s));

    return out;
}

// The largest difference over the largest reference magnitude.
double
relativeError(const std::vector<std::complex<double>>& reference,
              const float* got)
{
    double largest = 0.;
    double worst = 0.;
    for (std::size_t i = 0; i < reference.size(); ++i) {
        const std::complex<double> g((double)got[2 * i], (double)got[2 * i + 1]);
        if (!std::isfinite(g.real()) || !std::isfinite(g.imag())) {
            return HUGE_VAL;
        }
        largest = std::max(largest, std::abs(reference[i]));
        worst = std::max(worst, std::abs(reference[i] - g));
    }

    return (largest > 0.) ? worst / largest : worst;
}

double
relativeError(const std::vector<double>& reference,
              const float* got)
{
    double largest = 0.;
    double worst = 0.;
    for (std::size_t i = 0; i < reference.size(); ++i) {
        if (!std::isfinite(got[i])) {
            return HUGE_VAL;
        }
        largest = std::max(largest, std::abs(reference[i]));
        worst = std::max(worst, std::abs(reference[i] - (double)got[i]));
    }

    return (largest > 0.) ? worst / largest : worst;
}

const double kTolerance = 1e-5;

// The real buffer's planes, each nx x ny floats.
enum RealPlane {
    kPlaneA = 0,
    kPlaneB,
    kPlaneKernel,
    kPlaneOutA,
    kPlaneOutB,
    kRealPlanes
};

uint32_t
planeOffset(const FftShape& s,
            RealPlane plane)
{
    return (uint32_t)(points(s) * (std::size_t)plane);
}

#ifdef NATRON_HAVE_GPU

gpu::GpuKernelId
kernelId(FftEntry entry)
{
    switch (entry) {
    case FftEntry::Lines64:
        return gpu::GpuKernelId::zdefocus_fft_lines_64;
    case FftEntry::Lines80:
        return gpu::GpuKernelId::zdefocus_fft_lines_80;
    case FftEntry::Lines96:
        return gpu::GpuKernelId::zdefocus_fft_lines_96;
    case FftEntry::Lines128:
        return gpu::GpuKernelId::zdefocus_fft_lines_128;
    case FftEntry::Lines160:
        return gpu::GpuKernelId::zdefocus_fft_lines_160;
    case FftEntry::Lines192:
        return gpu::GpuKernelId::zdefocus_fft_lines_192;
    case FftEntry::Lines256:
        return gpu::GpuKernelId::zdefocus_fft_lines_256;
    case FftEntry::Lines320:
        return gpu::GpuKernelId::zdefocus_fft_lines_320;
    case FftEntry::Lines384:
        return gpu::GpuKernelId::zdefocus_fft_lines_384;
    case FftEntry::Lines512:
        return gpu::GpuKernelId::zdefocus_fft_lines_512;
    case FftEntry::Lines640:
        return gpu::GpuKernelId::zdefocus_fft_lines_640;
    case FftEntry::Lines768:
        return gpu::GpuKernelId::zdefocus_fft_lines_768;
    case FftEntry::Lines1024:
        return gpu::GpuKernelId::zdefocus_fft_lines_1024;
    case FftEntry::Split:
        return gpu::GpuKernelId::zdefocus_fft_split;
    case FftEntry::Merge:
        return gpu::GpuKernelId::zdefocus_fft_merge;
    case FftEntry::Multiply:
        break;
    }

    return gpu::GpuKernelId::zdefocus_fft_multiply;
}

bool
transfer(gpu::GpuRuntime& runtime,
         gpu::GpuBuffer& buffer,
         void* data,
         std::size_t bytes,
         bool toDevice)
{
    gpu::TimelineValue done;
    const gpu::HostRange range { data, bytes };
    gpu::GpuStatus s = toDevice ? runtime.upload(range, buffer, 0, done) : runtime.download(buffer, 0, range, done);
    if (s) {
        s = runtime.wait(done);
    }
    EXPECT_TRUE(bool(s)) << s.message;

    return bool(s);
}

struct GpuFftRecorder {
    gpu::GpuRecordContext* context = nullptr;
    std::array<gpu::GpuBuffer*, 3> buffers {};
    bool ok = true;

    void dispatch(FftEntry entry,
                  const FftParams& p,
                  std::array<uint32_t, 3> threads)
    {
        if (!ok) {
            return;
        }
        const gpu::GpuStatus s = context->dispatch(kernelId(entry), { buffers[0], buffers[1], buffers[2] }, p, threads);
        EXPECT_TRUE(bool(s)) << s.message;
        ok = bool(s);
    }

    void barrier()
    {
        context->computeBarrier();
    }
};

// Uploads `real` (kRealPlanes planes), records `passes` on a GpuFftRecorder, submits and downloads
// the real planes into `real` and the half spectra into `aux`.
template <typename Passes>
bool
runGpu(GpuParityRuntime& runtime,
       const FftShape& s,
       std::vector<float>* real,
       std::vector<float>* aux,
       const Passes& passes)
{
    gpu::GpuRuntime& vk = runtime.runtime();
    aux->assign(2 * 2 * halfBins(s), 0.f);
    std::vector<float> spec(2 * points(s), 0.f);
    gpu::GpuBuffer* realBuffer = runtime.buffer(0, real->size());
    gpu::GpuBuffer* specBuffer = runtime.buffer(1, spec.size());
    gpu::GpuBuffer* auxBuffer = runtime.buffer(2, aux->size());
    if (!realBuffer || !specBuffer || !auxBuffer) {
        return false;
    }
    if (!transfer(vk, *realBuffer, real->data(), real->size() * sizeof(float), true) || !transfer(vk, *specBuffer, spec.data(), spec.size() * sizeof(float), true)
        || !transfer(vk, *auxBuffer, aux->data(), aux->size() * sizeof(float), true)) {
        return false;
    }
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    EXPECT_TRUE(bool(created)) << created.message;
    if (!created) {
        return false;
    }
    GpuFftRecorder rec;
    rec.context = context.get();
    rec.buffers = { realBuffer, specBuffer, auxBuffer };
    passes(rec);
    if (!rec.ok) {
        return false;
    }
    const gpu::GpuStatus submitted = context->submitAndWait();
    EXPECT_TRUE(bool(submitted)) << submitted.message;
    context.reset();

    return submitted && transfer(vk, *realBuffer, real->data(), real->size() * sizeof(float), false)
        && transfer(vk, *auxBuffer, aux->data(), aux->size() * sizeof(float), false);
}

#endif // NATRON_HAVE_GPU

// Data that pads up to the transform size by amounts that are not powers of two.
int
validWidth(const FftShape& s)
{
    return s.nx - 37;
}

int
validHeight(const FftShape& s)
{
    return s.ny - 61;
}

std::vector<float>
inputPlanes(const FftShape& s)
{
    std::vector<float> real(points(s) * kRealPlanes, 0.f);
    const std::vector<float> a = paddedPlane(s, validWidth(s), validHeight(s), 1);
    const std::vector<float> b = paddedPlane(s, validWidth(s), validHeight(s), 2);
    std::copy(a.begin(), a.end(), real.begin() + planeOffset(s, kPlaneA));
    std::copy(b.begin(), b.end(), real.begin() + planeOffset(s, kPlaneB));

    return real;
}

std::vector<float>
planeOf(const FftShape& s,
        const std::vector<float>& real,
        RealPlane plane)
{
    return std::vector<float>(real.begin() + planeOffset(s, plane), real.begin() + planeOffset(s, plane) + points(s));
}

class ZDefocusFftGpu : public ::testing::TestWithParam<FftShape> {
};

} // namespace

// The split of the packed forward transform gives each plane's half spectrum, as pocketfft's r2c.
TEST_P(ZDefocusFftGpu, ForwardMatchesPocketfft)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const FftShape s = GetParam();
    std::vector<float> real = inputPlanes(s);
    const std::vector<float> a = planeOf(s, real, kPlaneA);
    const std::vector<float> b = planeOf(s, real, kPlaneB);
    std::vector<float> aux;
    ASSERT_TRUE(runGpu(*runtime, s, &real, &aux, [&](GpuFftRecorder& rec) {
        recordForward(rec, s, planeOffset(s, kPlaneA), planeOffset(s, kPlaneB), true, validWidth(s), validHeight(s));
        recordSplit(rec, s, true);
    })) << s;
    EXPECT_LE(relativeError(referenceHalfSpectrum(s, a), aux.data()), kTolerance) << s << " plane a";
    EXPECT_LE(relativeError(referenceHalfSpectrum(s, b), aux.data() + 2 * halfBins(s)), kTolerance) << s << " plane b";
#endif
}

// Forward then inverse, scaled by 1 / (nx ny), gives the planes back, padding included, directly and
// through the split and merge.
TEST_P(ZDefocusFftGpu, RoundTripRestoresThePlanes)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const FftShape s = GetParam();
    const float scale = (float)(1. / (double)points(s));
    for (bool viaHalfSpectra : { false, true }) {
        for (bool hasB : { true, false }) {
            std::vector<float> real = inputPlanes(s);
            const std::vector<float> a = planeOf(s, real, kPlaneA);
            const std::vector<float> b = planeOf(s, real, kPlaneB);
            std::vector<float> aux;
            ASSERT_TRUE(runGpu(*runtime, s, &real, &aux, [&](GpuFftRecorder& rec) {
                recordForward(rec, s, planeOffset(s, kPlaneA), planeOffset(s, kPlaneB), hasB, validWidth(s), validHeight(s));
                if (viaHalfSpectra) {
                    recordSplit(rec, s, hasB);
                    recordMerge(rec, s, hasB);
                }
                recordInverse(rec, s, planeOffset(s, kPlaneOutA), planeOffset(s, kPlaneOutB), hasB, scale);
            })) << s;
            const std::vector<double> refA(a.begin(), a.end());
            EXPECT_LE(relativeError(refA, real.data() + planeOffset(s, kPlaneOutA)), kTolerance) << s << " via half spectra " << viaHalfSpectra << " hasB " << hasB;
            if (hasB) {
                const std::vector<double> refB(b.begin(), b.end());
                EXPECT_LE(relativeError(refB, real.data() + planeOffset(s, kPlaneOutB)), kTolerance) << s << " via half spectra " << viaHalfSpectra;
            } else {
                const std::vector<double> zeros(points(s), 0.);
                EXPECT_EQ(0., relativeError(zeros, real.data() + planeOffset(s, kPlaneOutB))) << s << " plane b written without kHasB";
            }
        }
    }
#endif
}

// Both planes convolved with one kernel spectrum match pocketfft's circular convolution.
TEST_P(ZDefocusFftGpu, ConvolutionMatchesPocketfft)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const FftShape s = GetParam();
    const float scale = (float)(1. / (double)points(s));
    const int kw = 2 * 17 + 1;
    const int kh = 2 * 11 + 1;
    std::vector<float> real = inputPlanes(s);
    const std::vector<float> kernel = kernelPlane(s, kw, kh);
    std::copy(kernel.begin(), kernel.end(), real.begin() + planeOffset(s, kPlaneKernel));
    const std::vector<float> a = planeOf(s, real, kPlaneA);
    const std::vector<float> b = planeOf(s, real, kPlaneB);
    std::vector<float> aux;
    ASSERT_TRUE(runGpu(*runtime, s, &real, &aux, [&](GpuFftRecorder& rec) {
        recordForward(rec, s, planeOffset(s, kPlaneKernel), 0, false, kw, kh);
        recordSplit(rec, s, false);
        recordForward(rec, s, planeOffset(s, kPlaneA), planeOffset(s, kPlaneB), true, validWidth(s), validHeight(s));
        recordMultiply(rec, s, 0, scale);
        recordInverse(rec, s, planeOffset(s, kPlaneOutA), planeOffset(s, kPlaneOutB), true, 1.f);
    })) << s;
    EXPECT_LE(relativeError(referenceConvolution(s, a, kernel), real.data() + planeOffset(s, kPlaneOutA)), kTolerance) << s << " plane a";
    EXPECT_LE(relativeError(referenceConvolution(s, b, kernel), real.data() + planeOffset(s, kPlaneOutB)), kTolerance) << s << " plane b";
#endif
}

INSTANTIATE_TEST_CASE_P(Sizes,
                        ZDefocusFftGpu,
                        ::testing::Values(FftShape { 64, 64 }, FftShape { 128, 128 }, FftShape { 128, 64 }, FftShape { 256, 256 }, FftShape { 512, 512 }, FftShape { 1024, 1024 }, FftShape { 512, 256 }, FftShape { 256, 1024 }, FftShape { 256, 64 }, FftShape { 64, 256 }, FftShape { 80, 96 },
                                          FftShape { 160, 192 }, FftShape { 320, 64 }, FftShape { 96, 384 }, FftShape { 640, 80 }, FftShape { 768, 160 }));
