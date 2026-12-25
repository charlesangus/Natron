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

#include "Engine/Nodes/Fluid/Fluid2DGrid.h"

#include <algorithm>
#include <utility>

#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/RectD.h"

NATRON_NAMESPACE_ENTER

Fluid2DGrid::Fluid2DGrid(int w,
                         int h)
    : width(std::max(0, w))
    , height(std::max(0, h))
    , density(cellCount(), 0.f)
    , temperature(cellCount(), 0.f)
    , fuel(cellCount(), 0.f)
    , flame(cellCount(), 0.f)
    , u(uCount(), 0.f)
    , v(vCount(), 0.f)
{
}

bool
Fluid2DGrid::operator==(const Fluid2DGrid& other) const
{
    return width == other.width && height == other.height && density == other.density
        && temperature == other.temperature && fuel == other.fuel && flame == other.flame && u == other.u
        && v == other.v;
}

RectI
fluid2DPackedBounds(int width,
                    int height,
                    int originX,
                    int originY,
                    bool withFire)
{
    return RectI(originX, originY, originX + width + 1, originY + (withFire ? 2 : 1) * (height + 1));
}

namespace {
bool
anyNonZero(const std::vector<float>& values)
{
    for (float value : values) {
        if (value != 0.f) {
            return true;
        }
    }

    return false;
}

// The lower block's top-right pixel holds no face in its A channel, so it can flag the upper block.
bool
firePresentAt(const Image::ReadAccess& access,
              const RectI& bounds,
              int w,
              int h)
{
    const float* corner = (const float*)access.pixelAt(bounds.x1 + w, bounds.y1 + h);

    return corner && (corner[3] == 1.f);
}
} // anon namespace

ImagePtr
fluid2DPack(const Fluid2DGrid& grid,
            int originX,
            int originY)
{
    if ((grid.width <= 0) || (grid.height <= 0)) {
        return ImagePtr();
    }
    const bool withFire = anyNonZero(grid.fuel) || anyNonZero(grid.flame);
    const RectI bounds = fluid2DPackedBounds(grid.width, grid.height, originX, originY, withFire);
    const RectD rod(bounds.x1, bounds.y1, bounds.x2, bounds.y2);
    const ImagePtr image = std::make_shared<Image>(ImageLayerDesc::getRGBAComponents(), rod, bounds, 0 /*mipmapLevel*/, 1. /*par*/,
                                                   eImageBitDepthFloat, eImageFieldingOrderNone, false /*useBitmap*/);
    Image::WriteAccess access(image.get());
    for (int j = 0; j <= grid.height; ++j) {
        float* row = (float*)access.pixelAt(originX, originY + j);
        for (int i = 0; i <= grid.width; ++i) {
            const bool cell = (i < grid.width) && (j < grid.height);
            row[4 * i + 0] = cell ? grid.density[(std::size_t)j * grid.cellStride() + i] : 0.f;
            row[4 * i + 1] = cell ? grid.temperature[(std::size_t)j * grid.cellStride() + i] : 0.f;
            row[4 * i + 2] = (j < grid.height) ? grid.u[(std::size_t)j * grid.uStride() + i] : 0.f;
            row[4 * i + 3] = (i < grid.width) ? grid.v[(std::size_t)j * grid.vStride() + i] : 0.f;
        }
        if (!withFire) {
            continue;
        }
        if (j == grid.height) {
            row[4 * grid.width + 3] = 1.f;
        }
        float* upper = (float*)access.pixelAt(originX, originY + grid.height + 1 + j);
        for (int i = 0; i <= grid.width; ++i) {
            const bool cell = (i < grid.width) && (j < grid.height);
            upper[4 * i + 0] = cell ? grid.fuel[(std::size_t)j * grid.cellStride() + i] : 0.f;
            upper[4 * i + 1] = cell ? grid.flame[(std::size_t)j * grid.cellStride() + i] : 0.f;
            upper[4 * i + 2] = 0.f;
            upper[4 * i + 3] = 0.f;
        }
    }

    return image;
}

bool
fluid2DUnpack(const Image& image,
              Fluid2DGrid* grid)
{
    if (image.getComponentsCount() != 4 || image.getBitDepth() != eImageBitDepthFloat) {
        return false;
    }
    const RectI bounds = image.getBounds();
    const int w = bounds.width() - 1;
    if ((w < 1) || (bounds.height() < 2)) {
        return false;
    }
    Image::ReadAccess access(&image);
    const int fireHeight = bounds.height() / 2 - 1;
    const bool withFire = (bounds.height() % 2 == 0) && (fireHeight >= 1) && firePresentAt(access, bounds, w, fireHeight);
    const int h = withFire ? fireHeight : bounds.height() - 1;
    Fluid2DGrid out(w, h);
    {
        for (int j = 0; j <= h; ++j) {
            const float* row = (const float*)access.pixelAt(bounds.x1, bounds.y1 + j);
            for (int i = 0; i <= w; ++i) {
                if ((i < w) && (j < h)) {
                    out.density[(std::size_t)j * out.cellStride() + i] = row[4 * i + 0];
                    out.temperature[(std::size_t)j * out.cellStride() + i] = row[4 * i + 1];
                }
                if (j < h) {
                    out.u[(std::size_t)j * out.uStride() + i] = row[4 * i + 2];
                }
                if (i < w) {
                    out.v[(std::size_t)j * out.vStride() + i] = row[4 * i + 3];
                }
            }
            if (withFire && (j < h)) {
                const float* upper = (const float*)access.pixelAt(bounds.x1, bounds.y1 + h + 1 + j);
                for (int i = 0; i < w; ++i) {
                    out.fuel[(std::size_t)j * out.cellStride() + i] = upper[4 * i + 0];
                    out.flame[(std::size_t)j * out.cellStride() + i] = upper[4 * i + 1];
                }
            }
        }
    }
    *grid = std::move(out);

    return true;
}

NATRON_NAMESPACE_EXIT
