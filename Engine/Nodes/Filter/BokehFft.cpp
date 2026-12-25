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
        row.resize(width);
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
    // A circular convolution of at least the block's size wraps nothing into the pixels kept.
    _nx = (int)pocketfft::detail::util::good_size_real((std::size_t)(_outWidth + kw - 1));
    _ny = (int)pocketfft::detail::util::good_size_cmplx((std::size_t)(_outHeight + kh - 1));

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
    const auto value = [](float v) {
        return std::isfinite(v) ? (double)v : 0.;
    };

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
        const float* const line = src + (std::size_t)sy * rowStride;
        const int inLo = std::clamp(-x0, 0, blockWidth);
        const int inHi = std::clamp(width - x0, inLo, blockWidth);
        for (int b = inLo; b < inHi; ++b) {
            row[b] = value(line[x0 + b]);
        }
        if (stretch) {
            const double first = value(line[0]);
            const double last = value(line[width - 1]);
            std::fill(row, row + inLo, first);
            std::fill(row + inHi, row + blockWidth, last);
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
            line[x] = (float)row[kw - 1 + x];
        }
    }
} // BokehFftKernel::convolve

NATRON_NAMESPACE_EXIT
