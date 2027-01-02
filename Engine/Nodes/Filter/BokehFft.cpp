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

#include "BokehFft.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>

// The renders already run one block per worker thread; pocketfft's own pool would oversubscribe them.
#define POCKETFFT_NO_MULTITHREADING
#include "pocketfft_hdronly.h"

NATRON_NAMESPACE_ENTER

namespace {

using RealPlan = pocketfft::detail::pocketfft_r<double>;
using ComplexPlan = pocketfft::detail::pocketfft_c<double>;
using Complex = pocketfft::detail::cmplx<double>;

} // anonymous namespace

struct BokehFftScratch::Impl {
    std::map<std::size_t, std::unique_ptr<RealPlan>> realPlans;
    std::map<std::size_t, std::unique_ptr<ComplexPlan>> complexPlans;
    std::vector<double> row;
    // nx / 2 + 1 columns of ny bins, each column contiguous for its transform.
    std::vector<Complex> spec;

    const RealPlan& realPlan(std::size_t n)
    {
        std::unique_ptr<RealPlan>& plan = realPlans[n];
        if (!plan) {
            plan.reset(new RealPlan(n));
        }

        return *plan;
    }

    const ComplexPlan& complexPlan(std::size_t n)
    {
        std::unique_ptr<ComplexPlan>& plan = complexPlans[n];
        if (!plan) {
            plan.reset(new ComplexPlan(n));
        }

        return *plan;
    }

    /**
     * Leaves in spec the forward transform of an nx x ny block whose first rows rows fill(r, row)
     * writes into a zeroed row of nx, the other rows 0.
     **/
    template <typename Fill>
    void forward(int nx,
                 int ny,
                 int rows,
                 Fill fill)
    {
        const std::size_t width = (std::size_t)nx;
        const std::size_t height = (std::size_t)ny;
        const std::size_t bins = width / 2 + 1;
        // reserve() takes exactly what is asked where resize() may take twice it, which
        // bufferBytes() would then count.
        row.reserve(width);
        row.resize(width);
        spec.reserve(bins * height);
        spec.resize(bins * height);
        const RealPlan& rowPlan = realPlan(width);
        const ComplexPlan& columnPlan = complexPlan(height);
        for (int r = 0; r < rows; ++r) {
            std::fill(row.begin(), row.end(), 0.);
            fill(r, row.data());
            rowPlan.exec(row.data(), 1., true);
            // pocketfft's real transform leaves r0, r1, i1, r2, i2, ..., and r(n/2) for an even n.
            spec[(std::size_t)r] = Complex(row[0], 0.);
            std::size_t i = 1;
            std::size_t k = 1;
            for (; i + 1 < width; i += 2, ++k) {
                spec[k * height + (std::size_t)r] = Complex(row[i], row[i + 1]);
            }
            if (i < width) {
                spec[k * height + (std::size_t)r] = Complex(row[i], 0.);
            }
        }
        for (std::size_t k = 0; k < bins; ++k) {
            Complex* const column = spec.data() + k * height;
            std::fill(column + rows, column + height, Complex(0., 0.));
            columnPlan.exec(column, 1., true);
        }
    }
};

BokehFftScratch::BokehFftScratch()
    : _imp(new Impl())
{
}

BokehFftScratch::~BokehFftScratch() = default;

std::size_t
BokehFftScratch::planCount() const
{
    return _imp->realPlans.size() + _imp->complexPlans.size();
}

std::size_t
BokehFftScratch::bufferBytes() const
{
    return _imp->row.capacity() * sizeof(double) + _imp->spec.capacity() * sizeof(Complex);
}

RectI
bokehFftMovedRect(const RectI& blend,
                  const LensCellCentre& centre)
{
    return RectI(blend.x1 - centre.hiX, blend.y1 - centre.hiY, blend.x2 - centre.loX, blend.y2 - centre.loY);
}

std::vector<BokehRun>
bokehDenseRuns(const BokehDenseKernel& kernel)
{
    std::vector<BokehRun> out;
    const int w = kernel.width();
    const int h = 2 * kernel.haloY + 1;
    if (kernel.weights.size() < (std::size_t)w * (std::size_t)h) {
        return out;
    }
    for (int dy = -kernel.haloY; dy <= kernel.haloY; ++dy) {
        const float* const row = &kernel.weights[(std::size_t)(dy + kernel.haloY) * (std::size_t)w];
        int k = 0;
        while (k < w) {
            const float weight = row[k];
            if (weight == 0.f) {
                ++k;
                continue;
            }
            const int start = k;
            while ((k < w) && (row[k] == weight)) {
                ++k;
            }
            BokehRun run;
            run.dy = dy;
            run.dx0 = start - kernel.haloX;
            run.length = k - start;
            run.weight = weight;
            out.push_back(run);
        }
    }

    return out;
}

int
bokehFftBlockSide(int extent,
                  int halo)
{
    const int kernel = 2 * std::max(0, halo) + 1;

    return std::max(1, std::min(std::max(0, extent), std::max(128, 2 * kernel)));
}

double
bokehFftCostPerPixel(int blockWidth,
                     int blockHeight,
                     int haloX,
                     int haloY)
{
    // Against bokehGatherRow()'s run, about two table reads, a subtraction and a multiply-add, a
    // point of the forward and inverse transforms is taken to cost about 1.4 of those per halving,
    // and filling, multiplying and reading it back about 4.
    const double kLogCost = 1.4;
    const double kPointCost = 4.;
    const int bw = std::max(1, blockWidth);
    const int bh = std::max(1, blockHeight);
    int nx = 0;
    int ny = 0;
    BokehFftKernel::transformSize(bw, bh, haloX, haloY, &nx, &ny);
    const double points = (double)nx * (double)ny;

    return points * (kLogCost * std::log2(std::max(2., points)) + kPointCost) / ((double)bw * (double)bh);
}

void
bokehFftBlocks(int width,
               int height,
               int haloX,
               int haloY,
               int* columns,
               int* rows,
               int* blockWidth,
               int* blockHeight)
{
    const int w = std::max(1, width);
    const int h = std::max(1, height);
    const int sideX = bokehFftBlockSide(w, haloX);
    const int sideY = bokehFftBlockSide(h, haloY);
    *columns = (w + sideX - 1) / sideX;
    *rows = (h + sideY - 1) / sideY;
    *blockWidth = (w + *columns - 1) / *columns;
    *blockHeight = (h + *rows - 1) / *rows;
}

double
bokehFftRectCost(int width,
                 int height,
                 int haloX,
                 int haloY)
{
    int columns = 0;
    int rows = 0;
    int bw = 0;
    int bh = 0;
    bokehFftBlocks(width, height, haloX, haloY, &columns, &rows, &bw, &bh);

    return bokehFftCostPerPixel(bw, bh, haloX, haloY) * (double)bw * (double)bh * (double)columns * (double)rows;
}

std::size_t
bokehFftBlockBytes(int outWidth,
                   int outHeight,
                   int haloX,
                   int haloY)
{
    int nx = 0;
    int ny = 0;
    BokehFftKernel::transformSize(outWidth, outHeight, haloX, haloY, &nx, &ny);

    return (std::size_t)nx * sizeof(double) + ((std::size_t)nx / 2 + 1) * (std::size_t)ny * sizeof(Complex);
}

void
BokehFftKernel::transformSize(int outWidth,
                              int outHeight,
                              int haloX,
                              int haloY,
                              int* nx,
                              int* ny)
{
    const int kw = 2 * std::max(0, haloX) + 1;
    const int kh = 2 * std::max(0, haloY) + 1;
    // A circular convolution of at least the block's size wraps nothing into the pixels kept.
    *nx = (int)pocketfft::detail::util::good_size_real((std::size_t)(std::max(1, outWidth) + kw - 1));
    *ny = (int)pocketfft::detail::util::good_size_cmplx((std::size_t)(std::max(1, outHeight) + kh - 1));
}

void
BokehFftKernel::prepare(const float* weights,
                        int haloX,
                        int haloY,
                        int outWidth,
                        int outHeight,
                        BokehFftScratch* scratch)
{
    _haloX = std::max(0, haloX);
    _haloY = std::max(0, haloY);
    _outWidth = std::max(1, outWidth);
    _outHeight = std::max(1, outHeight);
    const int kw = 2 * _haloX + 1;
    const int kh = 2 * _haloY + 1;
    transformSize(_outWidth, _outHeight, _haloX, _haloY, &_nx, &_ny);

    _sumAbs = 0.;
    for (std::size_t k = 0; k < (std::size_t)kw * (std::size_t)kh; ++k) {
        if (std::isfinite(weights[k])) {
            _sumAbs += std::abs((double)weights[k]);
        }
    }
    BokehFftScratch::Impl& s = *scratch->_imp;
    s.forward(_nx, _ny, kh, [weights, kw](int r, double* row) {
        const float* const src = weights + (std::size_t)r * (std::size_t)kw;
        for (int x = 0; x < kw; ++x) {
            row[x] = src[x];
        }
    });
    const double scale = 1. / ((double)_nx * (double)_ny);
    _spectrum.resize(2 * s.spec.size());
    for (std::size_t k = 0; k < s.spec.size(); ++k) {
        _spectrum[2 * k] = s.spec[k].r * scale;
        _spectrum[2 * k + 1] = s.spec[k].i * scale;
    }
}

/**
 * value(line, x) is pixel x of row line of the plane, line and x within it; the block reads the
 * plane's nearest pixel past its edges under EdgeMode::Stretch and 0 under EdgeMode::Black.
 **/
template <typename Value>
void
BokehFftKernel::convolveWith(const Value& value,
                             int width,
                             int height,
                             const RectI& out,
                             EdgeMode edgeMode,
                             BokehFftScratch* scratch,
                             float* dst,
                             std::size_t dstStride) const
{
    if ((out.width() != _outWidth) || (out.height() != _outHeight) || (_nx <= 0) || (_ny <= 0)) {
        return;
    }
    const int kw = 2 * _haloX + 1;
    const int kh = 2 * _haloY + 1;
    const int blockWidth = _outWidth + kw - 1;
    const int blockHeight = _outHeight + kh - 1;
    const int x0 = out.x1 - _haloX;
    const int y0 = out.y1 - _haloY;
    const bool stretch = (edgeMode == EdgeMode::Stretch) && (width > 0) && (height > 0);
    const bool empty = (width <= 0) || (height <= 0);
    double largest = 0.;

    BokehFftScratch::Impl& s = *scratch->_imp;
    s.forward(_nx, _ny, blockHeight, [&](int r, double* row) {
        if (empty) {
            return;
        }
        int sy = y0 + r;
        if ((sy < 0) || (sy >= height)) {
            if (!stretch) {
                return;
            }
            sy = std::clamp(sy, 0, height - 1);
        }
        const int inLo = std::clamp(-x0, 0, blockWidth);
        const int inHi = std::clamp(width - x0, inLo, blockWidth);
        for (int b = inLo; b < inHi; ++b) {
            row[b] = value(sy, x0 + b);
            largest = std::max(largest, std::abs(row[b]));
        }
        if (stretch) {
            const double first = value(sy, 0);
            const double last = value(sy, width - 1);
            std::fill(row, row + inLo, first);
            std::fill(row + inHi, row + blockWidth, last);
            if (inLo > 0) {
                largest = std::max(largest, std::abs(first));
            }
            if (inHi < blockWidth) {
                largest = std::max(largest, std::abs(last));
            }
        }
    });

    const std::size_t columns = (std::size_t)_nx / 2 + 1;
    const std::size_t rows = (std::size_t)_ny;
    for (std::size_t k = 0; k < columns * rows; ++k) {
        const double a = s.spec[k].r;
        const double b = s.spec[k].i;
        const double c = _spectrum[2 * k];
        const double d = _spectrum[2 * k + 1];
        s.spec[k] = Complex(a * c - b * d, a * d + b * c);
    }
    const ComplexPlan& columnPlan = s.complexPlan(rows);
    for (std::size_t k = 0; k < columns; ++k) {
        columnPlan.exec(s.spec.data() + k * rows, 1., false);
    }
    const RealPlan& rowPlan = s.realPlan((std::size_t)_nx);
    const std::size_t nx = (std::size_t)_nx;
    // A gather that reads only zeros gives exactly 0, as bokehGatherRow()'s does, so that what a
    // render skips and what it gathers agree; the transform leaves rounding of about the epsilon
    // times the block's largest value and the weights' sum there.
    const double flush = largest * _sumAbs * 64. * std::numeric_limits<double>::epsilon() * std::sqrt((double)_nx * (double)_ny);
    double* const row = s.row.data();
    for (int o = 0; o < _outHeight; ++o) {
        const std::size_t r = (std::size_t)(kh - 1 + o);
        row[0] = s.spec[r].r;
        std::size_t i = 1;
        std::size_t k = 1;
        for (; i + 1 < nx; i += 2, ++k) {
            const Complex& c = s.spec[k * rows + r];
            row[i] = c.r;
            row[i + 1] = c.i;
        }
        if (i < nx) {
            row[i] = s.spec[k * rows + r].r;
        }
        rowPlan.exec(row, 1., false);
        float* const line = dst + (std::size_t)o * dstStride;
        for (int x = 0; x < _outWidth; ++x) {
            const double v = row[kw - 1 + x];
            line[x] = (std::abs(v) <= flush) ? 0.f : (float)v;
        }
    }
} // BokehFftKernel::convolveWith

void
BokehFftKernel::convolve(const float* src,
                         int width,
                         int height,
                         std::size_t rowStride,
                         const RectI& out,
                         EdgeMode edgeMode,
                         BokehFftScratch* scratch,
                         float* dst,
                         std::size_t dstStride) const
{
    const auto value = [src, rowStride](int y, int x) {
        const float v = src[(std::size_t)y * rowStride + (std::size_t)x];

        return std::isfinite(v) ? (double)v : 0.;
    };
    convolveWith(value, width, height, out, edgeMode, scratch, dst, dstStride);
}

void
BokehFftKernel::convolvePrefix(const double* tables,
                               int width,
                               int height,
                               const RectI& out,
                               EdgeMode edgeMode,
                               BokehFftScratch* scratch,
                               float* dst,
                               std::size_t dstStride) const
{
    const std::size_t stride = (std::size_t)width + 1;
    const auto value = [tables, stride](int y, int x) {
        const double* const table = tables + (std::size_t)y * stride + (std::size_t)x;

        return table[1] - table[0];
    };
    convolveWith(value, width, height, out, edgeMode, scratch, dst, dstStride);
}

NATRON_NAMESPACE_EXIT
