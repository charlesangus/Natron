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

#ifndef Engine_Nodes_Transform_SplineWarp_SplineWarpGpu_h
#define Engine_Nodes_Transform_SplineWarp_SplineWarpGpu_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>

#include "Engine/Nodes/Transform/SplineWarp/SplineWarpField.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The parameter block of splinewarp.slang, word for word: the sampling settings, the
 * field's window and the layout of its tables (SplineWarpField::getGpuTables()), where the
 * image sampled lies in its buffer, the Map view (setSplineWarpGpuMap()) and a data plane's
 * settings (setSplineWarpGpuData()).
 **/
struct SplineWarpGpuParams {
    uint32_t filter = 0;
    uint32_t flags = 0;
    int32_t x1 = 0;
    int32_t y1 = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t nx = 0;
    uint32_t nodes = 0;
    uint32_t columns = 0;
    uint32_t rows = 0;
    uint32_t feathers = 0;
    uint32_t featherStride = 0;
    // With motion blur, the number of fields averaged. The bound buffer then starts with one
    // kSplineWarpGpuSubFrameWords entry per field (setSplineWarpGpuSubFrame()), which replaces the
    // field words above, and the field flags, for that field.
    uint32_t subFrames = 0;
    // The image sampled, in floats from the start of its buffer, nComps floats per pixel of
    // [sampleX1, sampleX2) x [sampleY1, sampleY2).
    uint32_t sampleOffset = 0;
    uint32_t sampleStride = 0;
    int32_t sampleX1 = 0;
    int32_t sampleY1 = 0;
    int32_t sampleX2 = 0;
    int32_t sampleY2 = 0;
    uint32_t sampleNComps = 0;
    // The Map's pixels, in floats from the start of their buffer, mapComps floats per pixel of
    // [mapX1, mapX2) x [mapY1, mapY2), of which component mapComponent is read.
    uint32_t mapOffset = 0;
    uint32_t mapStride = 0;
    int32_t mapX1 = 0;
    int32_t mapY1 = 0;
    int32_t mapX2 = 0;
    int32_t mapY2 = 0;
    uint32_t mapComps = 1;
    int32_t mapComponent = -1;
    float mapExponent = 1.f;
    int32_t lobes = 4;
    float bicubicB = 1.f / 3.f;
    float bicubicC = 1.f / 3.f;
    // For a data plane (setSplineWarpGpuData()): the rect the UVs span from 0 to 1, the crop's
    // format in pixels, and the render scale the vectors are divided by.
    int32_t dataX1 = 0;
    int32_t dataY1 = 0;
    int32_t dataX2 = 0;
    int32_t dataY2 = 0;
    int32_t cropX1 = 0;
    int32_t cropY1 = 0;
    int32_t cropX2 = 0;
    int32_t cropY2 = 0;
    float scaleX = 1.f;
    float scaleY = 1.f;
};

static_assert(sizeof(SplineWarpGpuParams) == 42 * 4, "splinewarp.slang reads 42 words");

inline constexpr uint32_t kSplineWarpGpuSubFrameWords = 11;

// Set only for the filters Resampler::filterHonoursClamp() names.
inline constexpr uint32_t kSplineWarpGpuClamp = 1;
inline constexpr uint32_t kSplineWarpGpuEdgeBlack = 2;
inline constexpr uint32_t kSplineWarpGpuJacobian = 4;
// The Source is bound; without it every pixel is black.
inline constexpr uint32_t kSplineWarpGpuSample = 8;
// The field's tables are bound; without them every pixel is its own source.
inline constexpr uint32_t kSplineWarpGpuField = 16;
inline constexpr uint32_t kSplineWarpGpuFeathers = 32;
// The Map is connected: its value scales the field. Without kSplineWarpGpuMapRead it reads as a
// black pixel everywhere.
inline constexpr uint32_t kSplineWarpGpuMapConnected = 64;
inline constexpr uint32_t kSplineWarpGpuMapRead = 128;
inline constexpr uint32_t kSplineWarpGpuMapInvert = 256;
inline constexpr uint32_t kSplineWarpGpuMapSmooth = 512;
inline constexpr uint32_t kSplineWarpGpuMapEdgeBlack = 1024;
// The Source is upstream of concatenated nodes, whose chain the fourth bound buffer holds after
// kSplineWarpGpuChainCropWords words of format crop: warpchain.slang's crop flags, then the rect.
inline constexpr uint32_t kSplineWarpGpuChain = 2048;
inline constexpr uint32_t kSplineWarpGpuChainCropWords = 5;
// A data plane: each pixel's source coordinate, through the field, the Map and the crop, written
// in place of a sample, as normalised UVs or as the backward displacement.
inline constexpr uint32_t kSplineWarpGpuOutUV = 4096;
inline constexpr uint32_t kSplineWarpGpuOutVector = 8192;
// The data plane's coordinates are tested against the crop rect. Under kSplineWarpGpuCropBlack
// the UVs' alpha is 0 where the averaged coordinate lies outside its half-open pixel rect;
// otherwise each sub-frame's coordinate is clamped into it.
inline constexpr uint32_t kSplineWarpGpuCrop = 16384;
inline constexpr uint32_t kSplineWarpGpuCropBlack = 32768;

// The image sampled: offset and stride in floats, bounds in pixels.
inline void
setSplineWarpGpuSample(uint64_t offsetFloats,
                       int strideFloats,
                       const RectI& bounds,
                       int nComps,
                       SplineWarpGpuParams* params)
{
    params->sampleOffset = (uint32_t)offsetFloats;
    params->sampleStride = (uint32_t)strideFloats;
    params->sampleX1 = bounds.x1;
    params->sampleY1 = bounds.y1;
    params->sampleX2 = bounds.x2;
    params->sampleY2 = bounds.y2;
    params->sampleNComps = (uint32_t)nComps;
}

// A data plane: uv selects the UVs over the vectors, normalised to uvDomain. With crop the
// coordinates are cropped to cropRect: under blackCrop one outside it keeps its place with a zero
// alpha, otherwise it is clamped into it.
inline void
setSplineWarpGpuData(bool uv,
                     const RectI& uvDomain,
                     bool crop,
                     const RectI& cropRect,
                     bool blackCrop,
                     double scaleX,
                     double scaleY,
                     SplineWarpGpuParams* params)
{
    params->flags |= uv ? kSplineWarpGpuOutUV : kSplineWarpGpuOutVector;
    params->dataX1 = uvDomain.x1;
    params->dataY1 = uvDomain.y1;
    params->dataX2 = uvDomain.x2;
    params->dataY2 = uvDomain.y2;
    if (crop) {
        params->flags |= kSplineWarpGpuCrop | (blackCrop ? kSplineWarpGpuCropBlack : 0u);
    }
    params->cropX1 = cropRect.x1;
    params->cropY1 = cropRect.y1;
    params->cropX2 = cropRect.x2;
    params->cropY2 = cropRect.y2;
    params->scaleX = (float)scaleX;
    params->scaleY = (float)scaleY;
}

// The Map's pixels: offset and stride in floats, bounds in pixels, and the component read.
inline void
setSplineWarpGpuMap(uint64_t offsetFloats,
                    int strideFloats,
                    const RectI& bounds,
                    int nComps,
                    int component,
                    SplineWarpGpuParams* params)
{
    params->flags |= kSplineWarpGpuMapRead;
    params->mapOffset = (uint32_t)offsetFloats;
    params->mapStride = (uint32_t)strideFloats;
    params->mapX1 = bounds.x1;
    params->mapY1 = bounds.y1;
    params->mapX2 = bounds.x2;
    params->mapY2 = bounds.y2;
    params->mapComps = (uint32_t)nComps;
    params->mapComponent = component;
}

inline void
setSplineWarpGpuField(const SplineWarpFieldGpuLayout& layout,
                      const RectI& window,
                      SplineWarpGpuParams* params)
{
    params->flags |= kSplineWarpGpuField | ((layout.featherStride > 0) ? kSplineWarpGpuFeathers : 0u);
    params->x1 = window.x1;
    params->y1 = window.y1;
    params->width = (uint32_t)window.width();
    params->height = (uint32_t)window.height();
    params->nx = layout.nx;
    params->nodes = layout.nodes;
    params->columns = layout.columns;
    params->rows = layout.rows;
    params->feathers = layout.feathers;
    params->featherStride = layout.featherStride;
}

// One sub-frame entry: the field flags, window and table offsets of a field whose tables start
// at word `base` of the bound buffer. A null layout leaves every pixel its own source.
inline void
setSplineWarpGpuSubFrame(const SplineWarpFieldGpuLayout* layout,
                         const RectI& window,
                         uint32_t base,
                         uint32_t entry[kSplineWarpGpuSubFrameWords])
{
    for (uint32_t k = 0; k < kSplineWarpGpuSubFrameWords; ++k) {
        entry[k] = 0;
    }
    if (!layout) {
        return;
    }
    entry[0] = kSplineWarpGpuField | ((layout->featherStride > 0) ? kSplineWarpGpuFeathers : 0u);
    entry[1] = (uint32_t)window.x1;
    entry[2] = (uint32_t)window.y1;
    entry[3] = (uint32_t)window.width();
    entry[4] = (uint32_t)window.height();
    entry[5] = layout->nx;
    entry[6] = base + layout->nodes;
    entry[7] = base + layout->columns;
    entry[8] = base + layout->rows;
    entry[9] = (layout->featherStride > 0) ? base + layout->feathers : 0u;
    entry[10] = layout->featherStride;
}

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Transform_SplineWarp_SplineWarpGpu_h
