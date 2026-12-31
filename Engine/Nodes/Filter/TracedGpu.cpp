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

#include "TracedGpu.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

NATRON_NAMESPACE_ENTER

namespace TracedGpu {
namespace {
    const double kPi = 3.14159265358979323846;

    void
    putFloat(std::vector<uint32_t>* w,
             size_t at,
             double v)
    {
        (*w)[at] = std::bit_cast<uint32_t>((float)v);
    }

    double
    unitOr(double v,
           double fallback)
    {
        return std::min(1., std::max(0., std::isfinite(v) ? v : fallback));
    }

    bool
    filterImage(const BokehFrontFilter& f)
    {
        return f.active() && (f.shape == BokehFrontFilter::Shape::Image);
    }
} // namespace

Layout
layout(const Slice& slice,
       size_t count,
       uint32_t slotStride)
{
    Layout l;
    l.mapOffset = kSliceWords;
    l.imageOffset = l.mapOffset + (slice.iris.mask ? 4 * kMapFloats : 0);
    const BokehFrontFilter& f = slice.traced.frontFilter;
    const uint32_t imageFloats = filterImage(f) ? (uint32_t)(f.imageWidth * f.imageHeight) : 0;
    l.maskOffset = l.imageOffset + imageFloats;
    l.slotOffset = l.maskOffset + (uint32_t)count;
    l.slotStride = slotStride;
    l.meshOffset = l.slotOffset + (uint32_t)count * slotStride;
    l.listOffset = l.meshOffset + (uint32_t)count * (kMeshHeaderFloats + kMeshParts * kMeshPartFloats);
    l.words = l.listOffset + 1 + (uint32_t)count;

    return l;
}

uint32_t
meshTiles(int hx,
          int hy)
{
    const uint32_t across = ((uint32_t)(2 * std::max(0, hx) + 1) + kMeshTile - 1) / kMeshTile;
    const uint32_t down = ((uint32_t)(2 * std::max(0, hy) + 1) + kMeshTile - 1) / kMeshTile;

    return across * down;
}

bool
hostBuilds(const BokehShapeParams& iris)
{
    const bool polygon = iris.shape == BokehShape::Blades;
    const bool image = iris.shape == BokehShape::Image;
    // Past the knobs' range, so not worth the device's larger record.
    const bool manyBlades = polygon && (std::max(3, iris.blades) > (int)kMaxBlades);
    // The layers' transmission is rasterised to each kernel's own extent, which the host does.
    const bool layers = bokehApertureHasLayers(iris.aperture) && !image;

    return manyBlades || layers;
}

// The record of makeShapeTest(), makeTexture(), makeApertureExtras() and buildTraced(), as
// BokehKernel.cpp builds them for a traced kernel, whose spherical aberration is always 0.
void
packSlice(const Slice& slice,
          const Layout& l,
          std::vector<uint32_t>* work)
{
    std::vector<uint32_t>& w = *work;
    const BokehShapeParams& iris = slice.iris;
    const BokehTracedParams& t = slice.traced;
    putFloat(work, kSlRadiusX, slice.radiusX);
    putFloat(work, kSlRadiusY, slice.radiusY);
    putFloat(work, kSlCharacter, t.character);
    putFloat(work, kSlSoftness, t.clipSoftness);
    putFloat(work, kSlInfX, t.radiusAtInfinityX);
    putFloat(work, kSlInfY, t.radiusAtInfinityY);
    w[kSlCapX] = (uint32_t)std::max(0, t.maxHaloX);
    w[kSlCapY] = (uint32_t)std::max(0, t.maxHaloY);
    uint32_t flags = (t.beyondFocus ? kSlBeyondFocus : 0) | (t.flipInternals ? kSlFlip : 0);

    const bool polygon = iris.shape == BokehShape::Blades;
    const int blades = std::max(3, iris.blades);
    const double roundness = polygon ? unitOr(iris.roundness, 0.) : 1.;
    const double apothem = polygon ? std::cos(kPi / blades) : 1.;
    w[kSlBlades] = polygon ? (uint32_t)blades : 0;
    if (polygon) {
        flags |= kSlPolygon;
        const double sector = 2. * kPi / blades;
        const double angle0 = kPi / 2. + (std::isfinite(iris.rotation) ? iris.rotation : 0.) * kPi / 180.;
        for (int k = 0; k < std::min(blades, (int)kMaxBlades); ++k) {
            putFloat(work, kSlMids + 2 * k, std::cos(angle0 + (k + 0.5) * sector));
            putFloat(work, kSlMids + 2 * k + 1, std::sin(angle0 + (k + 0.5) * sector));
        }
    }
    putFloat(work, kSlRoundness, roundness);
    putFloat(work, kSlApothem, apothem);
    putFloat(work, kSlInner, polygon ? (1. - roundness) * apothem + roundness : 1.);

    const double discMix = unitOr(iris.filterShape, 1.);
    flags |= (discMix < 1.) ? kSlGaussian : 0;
    putFloat(work, kSlDiscMix, discMix);
    putFloat(work, kSlGaussScale, 4.5);
    const double holeSize = std::isfinite(iris.catadioptricSize) ? iris.catadioptricSize : 0.;
    const bool hole = iris.catadioptric && (holeSize > 0.);
    flags |= hole ? kSlHole : 0;
    putFloat(work, kSlHoleRadius, hole ? unitOr(iris.catadioptricSize, 0.) : 0.);
    const double brightness = std::max(0., std::isfinite(iris.innerBrightness) ? iris.innerBrightness : 1.);
    const bool ring = brightness != 1.;
    double ringInner = 0.;
    double ringOuter = 0.;
    if (ring) {
        flags |= kSlRing;
        const double size = unitOr(iris.innerSize, 0.8);
        const double feather = unitOr(iris.innerFeather, 0.5);
        ringInner = (feather < 0.5) ? 2. * feather * size : size;
        ringOuter = (feather > 0.5) ? size + (2. * feather - 1.) * (1. - size) : size;
    }
    flags |= (hole || ring) ? kSlTexture : 0;
    putFloat(work, kSlRingInner, ringInner);
    putFloat(work, kSlRingOuter, ringOuter);
    putFloat(work, kSlRingBrightness, ring ? brightness : 1.);
    putFloat(work, kSlSpherical, 0.);

    const bool image = iris.shape == BokehShape::Image;
    flags |= hostBuilds(iris) ? kSlHost : 0;
    uint32_t blocked = 0;
    uint32_t read = 0;
    if (iris.mask && !image) {
        for (int c = 0; c < 4; ++c) {
            blocked |= iris.mask->blocked[c] ? (1u << c) : 0u;
            read |= iris.mask->open[c] ? 0u : (1u << c);
            std::memcpy(w.data() + l.mapOffset + c * kMapFloats, iris.mask->planes[c].data(), kMapFloats * sizeof(float));
        }
    }
    w[kSlBlocked] = blocked;
    w[kSlMapRead] = read;
    w[kSlMapOffset] = l.mapOffset;

    const BokehFrontFilter& f = t.frontFilter;
    uint32_t shape = 0;
    if (f.active()) {
        shape = (f.shape == BokehFrontFilter::Shape::Image) ? 1 : ((f.shape == BokehFrontFilter::Shape::Round) ? 2 : 3);
        flags |= f.atStop ? kSlFilterAtStop : 0;
    }
    w[kSlFilterShape] = shape;
    putFloat(work, kSlFilterSize, f.size);
    putFloat(work, kSlFilterParallax, f.parallax);
    putFloat(work, kSlFilterSoftness, f.softness);
    w[kSlFilterImage] = l.imageOffset;
    w[kSlFilterWidth] = (uint32_t)f.imageWidth;
    w[kSlFilterHeight] = (uint32_t)f.imageHeight;
    if (filterImage(f)) {
        std::memcpy(w.data() + l.imageOffset, f.image->data(), (size_t)f.imageWidth * f.imageHeight * sizeof(float));
    }
    w[kSlFlags] = flags;
} // packSlice

uint32_t
runStride(uint32_t slotStride)
{
    const uint32_t taps = (slotStride > kSlotHeader) ? slotStride - kSlotHeader : 1u;

    return kRunHeader + 4u * taps;
}

bool
readSlotRuns(const uint32_t* words,
             size_t wordCount,
             uint32_t runSlot,
             SlotRuns* out)
{
    *out = SlotRuns();
    if ((size_t)runSlot + kRunHeader > wordCount) {
        return false;
    }
    const uint32_t* e = words + runSlot;
    if (e[1] == kRunsLeftToHost) {
        out->leftToHost = true;

        return true;
    }
    const size_t first = e[0];
    const size_t count = e[1];
    if ((first > wordCount) || (count > (wordCount - first) / 4)) {
        return false;
    }
    out->centreX = std::bit_cast<float>(e[2]);
    out->centreY = std::bit_cast<float>(e[3]);
    out->loX = std::bit_cast<int32_t>(e[4]);
    out->hiX = std::bit_cast<int32_t>(e[5]);
    out->loY = std::bit_cast<int32_t>(e[6]);
    out->hiY = std::bit_cast<int32_t>(e[7]);
    out->runs.resize(count);
    for (size_t r = 0; r < count; ++r) {
        const uint32_t* w = words + first + 4 * r;
        BokehRun& run = out->runs[r];
        run.dy = std::bit_cast<int32_t>(w[0]);
        run.dx0 = std::bit_cast<int32_t>(w[1]);
        run.length = std::bit_cast<int32_t>(w[2]);
        run.weight = std::bit_cast<float>(w[3]);
    }

    return true;
}
} // namespace TracedGpu

NATRON_NAMESPACE_EXIT
