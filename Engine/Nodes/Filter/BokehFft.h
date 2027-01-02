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

#ifndef Engine_Nodes_Filter_BokehFft_h
#define Engine_Nodes_Filter_BokehFft_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <memory>
#include <vector>

#include "Engine/Nodes/Filter/LensAberration.h"
#include "Engine/RectI.h"
#include "Global/EdgeMode.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The rect of a cell kernel's unmoved gather that lensBlendGatherRow() reads for the
 * pixels of blend: a pixel moves the kernel by loX .. hiX and loY .. hiY whole pixels of centre,
 * so it reads the gather that many pixels back.
 **/
RectI bokehFftMovedRect(const RectI& blend, const LensCellCentre& centre) WARN_UNUSED_RETURN;

/// What BokehKernel::runs() gives of the same weights: each row's spans of one nonzero weight.
std::vector<BokehRun> bokehDenseRuns(const BokehDenseKernel& kernel) WARN_UNUSED_RETURN;

/**
 * @brief The side of the square blocks a gather of a kernel 2 halo + 1 pixels across cuts an
 * output of extent pixels into: twice the kernel or more, so that the transform's overlap stays
 * below about half of it, and never past extent.
 **/
int bokehFftBlockSide(int extent, int halo) WARN_UNUSED_RETURN;

/**
 * @brief The estimated cost, per output pixel and plane, of the FFT gather over blocks of
 * blockWidth x blockHeight with a kernel of the halos, in the units of one run that
 * bokehGatherRow() reads per pixel, the spectrum's own transform shared over a few planes.
 **/
double bokehFftCostPerPixel(int blockWidth, int blockHeight, int haloX, int haloY) WARN_UNUSED_RETURN;

/**
 * @brief The equal blocks of at most bokehFftBlockSide() a side that the FFT gather of a kernel
 * with the halos cuts a width x height rect into, columns x rows of blockWidth x blockHeight, so
 * that one spectrum serves them all.
 **/
void bokehFftBlocks(int width, int height, int haloX, int haloY, int* columns, int* rows, int* blockWidth, int* blockHeight);

/**
 * @brief The estimated cost, per plane, of the FFT gather over all of a width x height rect cut by
 * bokehFftBlocks(): bokehFftCostPerPixel() times the pixels of its blocks, which cover the rect and
 * a little more.
 **/
double bokehFftRectCost(int width, int height, int haloX, int haloY) WARN_UNUSED_RETURN;

/// The bytes of BokehFftScratch's buffers that a block of outWidth x outHeight with the halos needs.
std::size_t bokehFftBlockBytes(int outWidth, int outHeight, int haloX, int haloY) WARN_UNUSED_RETURN;

/**
 * @brief The FFT plans and buffers of the FFT gather, kept by one worker across blocks: a plan is
 * built once per transform length and the buffers keep their room, so that a block of a size seen
 * before allocates nothing. Not for two threads at once.
 **/
class BokehFftScratch {
public:
    BokehFftScratch();
    ~BokehFftScratch();
    BokehFftScratch(const BokehFftScratch&) = delete;
    BokehFftScratch& operator=(const BokehFftScratch&) = delete;

    /// Transform plans built so far, for every length together.
    std::size_t planCount() const WARN_UNUSED_RETURN;

    /// The bytes the buffers hold room for.
    std::size_t bufferBytes() const WARN_UNUSED_RETURN;

    struct Impl;

private:
    std::unique_ptr<Impl> _imp;

    friend class BokehFftKernel;
};

/**
 * @brief A dense kernel's spectrum for output blocks of one size, which every plane of a block
 * shares: prepare() it once, then convolve() each plane.
 *
 * convolve() writes what bokehGatherRow() gives each pixel of out over runs of the same weights,
 * to rounding: out(x, y) = sum over offsets of w(dx, dy) src(x - dx, y - dy), a source pixel outside
 * the plane read as 0 under EdgeMode::Black and as the plane's nearest pixel under
 * EdgeMode::Stretch, a NaN or an infinity read as 0. out may reach past the plane.
 **/
class BokehFftKernel {
public:
    /**
     * @brief The spectrum of weights, (2 haloY + 1) rows of 2 haloX + 1 from dy = -haloY, each
     * from dx = -haloX, for blocks of outWidth x outHeight pixels.
     **/
    void prepare(const float* weights,
                 int haloX,
                 int haloY,
                 int outWidth,
                 int outHeight,
                 BokehFftScratch* scratch);

    void prepare(const BokehDenseKernel& kernel,
                 int outWidth,
                 int outHeight,
                 BokehFftScratch* scratch)
    {
        prepare(kernel.weights.data(), kernel.haloX, kernel.haloY, outWidth, outHeight, scratch);
    }

    /**
     * @brief The gather over out, whose size must be the prepared one, of the width x height plane
     * src, rowStride floats a row, into dst, out's rows bottom to top, dstStride floats apart.
     **/
    void convolve(const float* src,
                  int width,
                  int height,
                  std::size_t rowStride,
                  const RectI& out,
                  EdgeMode edgeMode,
                  BokehFftScratch* scratch,
                  float* dst,
                  std::size_t dstStride) const;

    /**
     * @brief convolve() of the plane whose pixels are the differences of the width x height
     * prefix table tables, (width + 1) doubles a row as bokehPrefixRow() writes them: what
     * bokehGatherRow() reads of the same table, Stretch's edge pixels among them.
     **/
    void convolvePrefix(const double* tables,
                        int width,
                        int height,
                        const RectI& out,
                        EdgeMode edgeMode,
                        BokehFftScratch* scratch,
                        float* dst,
                        std::size_t dstStride) const;

    /// The transform's size for a block of outWidth x outHeight with the halos.
    static void transformSize(int outWidth,
                              int outHeight,
                              int haloX,
                              int haloY,
                              int* nx,
                              int* ny);

    int transformWidth() const
    {
        return _nx;
    }

    int transformHeight() const
    {
        return _ny;
    }

private:
    template <typename Value>
    void convolveWith(const Value& value,
                      int width,
                      int height,
                      const RectI& out,
                      EdgeMode edgeMode,
                      BokehFftScratch* scratch,
                      float* dst,
                      std::size_t dstStride) const;

    int _haloX = 0;
    int _haloY = 0;
    // The sum of the weights' magnitudes, which bounds what the transform's rounding leaves where
    // the true gather is 0.
    double _sumAbs = 0.;
    int _outWidth = 0;
    int _outHeight = 0;
    int _nx = 0;
    int _ny = 0;
    // The kernel's spectrum over the transform, scaled by its inverse's 1 / (nx ny): nx / 2 + 1
    // columns of ny complex values, real and imaginary parts interleaved.
    std::vector<double> _spectrum;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_BokehFft_h
