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

#ifndef Engine_Nodes_Scene_TexelSplatDevice_h
#define Engine_Nodes_Scene_TexelSplatDevice_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#ifdef NATRON_HAVE_GPU

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "Engine/Gpu/GpuTexelPaint.h"
#include "Engine/Nodes/Scene/PaintMeshIndex.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/TexelPages.h"
#include "Engine/Nodes/Scene/TexelSplat.h"
#include "Engine/RotoStrokeDabs.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What gpu::GpuTexelPaint takes, made from what TexelSplat lays strokes with, so that the
 * device lays the stroke TexelSplat would.
 **/
namespace TexelSplatDevice {
typedef gpu::GpuTexelPaint Paint;

// The device camera of view, its depth map mapSize texels on its longer side.
Paint::Camera camera(const TexelSplat::PaintView& view, std::uint32_t mapSize);

// A walked dab. On the Surface footprint it is centred on centre, worldPerUnit world units to a
// paint-space unit there, and lays nothing when centre is null.
Paint::Dab dab(const RotoStrokeDabs::Dab& walked, bool surface, const PXR_NS::GfVec3d* centre, double worldPerUnit);

// The dabs as walked, each with the surface point the Surface footprint centres it on when surface is set.
std::vector<Paint::Dab> dabs(const std::vector<RotoStrokeDabs::Dab>& walked,
                             const PaintMeshIndex& index,
                             const TexelSplat::PaintView& view,
                             bool surface);

// A mesh's arrays flattened as Paint::Mesh views them; it must outlive the views.
struct Mesh {
    std::vector<float> points;
    std::vector<std::int32_t> triangles;
    std::vector<float> normals;
    std::vector<float> st;
    std::vector<std::uint8_t> hasSt;

    explicit Mesh(const SceneRaster::TriangulatedMesh& mesh);

    Paint::Mesh view() const;
};

Paint::PageKey pageKey(const TexelPages::PageKey& key);
TexelPages::PageKey pageKey(const Paint::PageKey& key);

// A through sampler's image as the device takes it; it points into image's rgba.
Paint::Image image(const TexelSplat::ThroughImage& image);

// A page as the device lays it out, Paint::kPageFloats floats, and back.
void toFloats(const TexelPages::PageData& page, float* data);
void fromFloats(const float* data, TexelPages::PageData* page);

typedef std::function<bool(const TexelPages::PageKey& key, TexelPages::PageData* page, std::string* error)> ReadPage;

/**
 * Reads the page of each key, sorted row by row, into data as toFloats() lays it out. A row's pages
 * share their file's bands, so each row is read on a thread of its own, at most threads at once,
 * under a TexelPages::BandHold, and a band is decoded once however many pages it serves. False with
 * error set when a page could not be read; false with error empty when cancelled() returned true.
 **/
bool readRows(std::span<const Paint::PageKey> keys, float* data, int threads, const std::function<bool()>& cancelled,
              const ReadPage& read, std::string* error);
} // namespace TexelSplatDevice

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_GPU

#endif // Engine_Nodes_Scene_TexelSplatDevice_h
