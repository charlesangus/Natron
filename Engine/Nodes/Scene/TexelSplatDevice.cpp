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

#include "TexelSplatDevice.h"

#ifdef NATRON_HAVE_GPU

#include <algorithm>
#include <atomic>
#include <cmath>

#include "Engine/PoolParallelFor.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace TexelSplatDevice {
Paint::Camera
camera(const TexelSplat::PaintView& view,
       std::uint32_t mapSize)
{
    Paint::Camera out;

    std::copy(view.worldToCamera.data(), view.worldToCamera.data() + 16, out.worldToCamera.begin());
    std::copy(view.viewProjection.data(), view.viewProjection.data() + 16, out.viewProjection.begin());
    out.perspective = view.perspective;
    const GfVec3d eye = view.frustum.GetPosition();
    const GfVec3d toward = -view.frustum.ComputeViewDirection();
    out.eye = { eye[0], eye[1], eye[2] };
    out.towardCamera = { toward[0], toward[1], toward[2] };
    out.viewWidth = view.width;
    out.viewHeight = view.height;
    out.worldPerUnit = (view.height > 0.) ? view.viewHeight / view.height : 0.;
    const double longer = std::max(view.width, view.height);
    const auto side = [mapSize, longer](double extent) {
        return (std::uint32_t)std::max(1., std::round((double)mapSize * extent / longer));
    };
    out.mapWidth = side(view.width);
    out.mapHeight = side(view.height);

    return out;
}

Paint::Dab
dab(const RotoStrokeDabs::Dab& walked,
    bool surface,
    const GfVec3d* centre,
    double worldPerUnit)
{
    Paint::Dab out;

    out.centerX = walked.center.x;
    out.centerY = walked.center.y;
    out.internalRadius = walked.internalRadius;
    out.externalRadius = walked.externalRadius;
    out.opacity = walked.opacity;
    out.opacityStops = walked.opacityStops;
    if (surface) {
        out.valid = centre != nullptr;
        if (centre) {
            out.centre = { (*centre)[0], (*centre)[1], (*centre)[2] };
            out.worldPerUnit = worldPerUnit;
        }
    }

    return out;
}

std::vector<Paint::Dab>
dabs(const std::vector<RotoStrokeDabs::Dab>& walked,
     const PaintMeshIndex& index,
     const TexelSplat::PaintView& view,
     bool surface)
{
    std::vector<Paint::Dab> out;

    out.reserve(walked.size());
    for (const RotoStrokeDabs::Dab& from : walked) {
        GfVec3d centre(0.);
        double worldPerUnit = 0.;
        const bool centred = surface && TexelSplat::surfaceCentre(index, view, from.center.x, from.center.y, &centre, &worldPerUnit);
        out.push_back(dab(from, surface, centred ? &centre : nullptr, worldPerUnit));
    }

    return out;
}

Mesh::Mesh(const SceneRaster::TriangulatedMesh& mesh)
    : hasSt(mesh.hasSt)
{
    points.reserve(mesh.worldPoints.size() * 3);
    for (const GfVec3f& p : mesh.worldPoints) {
        points.insert(points.end(), { p[0], p[1], p[2] });
    }
    triangles.reserve(mesh.triangles.size() * 3);
    for (const GfVec3i& t : mesh.triangles) {
        triangles.insert(triangles.end(), { t[0], t[1], t[2] });
    }
    normals.reserve(mesh.normals.size() * 3);
    for (const GfVec3f& n : mesh.normals) {
        normals.insert(normals.end(), { n[0], n[1], n[2] });
    }
    st.reserve(mesh.st.size() * 2);
    for (const GfVec2f& uv : mesh.st) {
        st.insert(st.end(), { uv[0], uv[1] });
    }
}

Paint::Mesh
Mesh::view() const
{
    return Paint::Mesh { points, triangles, normals, st, hasSt };
}

Paint::PageKey
pageKey(const TexelPages::PageKey& key)
{
    return Paint::PageKey { key.tile, key.plane, key.px, key.py };
}

TexelPages::PageKey
pageKey(const Paint::PageKey& key)
{
    TexelPages::PageKey out;
    out.tile = key.tile;
    out.plane = key.plane;
    out.px = key.px;
    out.py = key.py;

    return out;
}

Paint::Image
image(const TexelSplat::ThroughImage& image)
{
    Paint::Image out;
    switch (image.kind) {
    case TexelSplat::ThroughImage::eKindPlaced:
        out.kind = Paint::Image::Kind::placed;
        break;
    case TexelSplat::ThroughImage::eKindProjected:
        out.kind = Paint::Image::Kind::projected;
        break;
    default:
        out.kind = Paint::Image::Kind::none;
        break;
    }
    out.owner = image.owner;
    if (image.rgba && (image.width > 0) && (image.height > 0)) {
        out.rgba = std::span<const float>(image.rgba, (std::size_t)image.width * (std::size_t)image.height * 4);
    }
    out.width = image.width;
    out.height = image.height;
    std::copy_n(image.paintToImage, 6, out.paintToImage.begin());
    std::copy_n(image.worldToImage, 16, out.worldToImage.begin());
    std::copy_n(image.worldToView, 16, out.worldToView.begin());

    return out;
}

void
toFloats(const TexelPages::PageData& page,
         float* data)
{
    std::copy(page.rgba.begin(), page.rgba.end(), data);
    std::copy(page.touched.begin(), page.touched.end(), data + 4 * Paint::kPageTexels);
}

void
fromFloats(const float* data,
           TexelPages::PageData* page)
{
    std::copy(data, data + 4 * Paint::kPageTexels, page->rgba.begin());
    std::copy(data + 4 * Paint::kPageTexels, data + Paint::kPageFloats, page->touched.begin());
}

bool
readRows(std::span<const Paint::PageKey> keys,
         float* data,
         int threads,
         const std::function<bool()>& cancelled,
         const ReadPage& read,
         std::string* error)
{
    std::vector<std::size_t> rows;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if ((i == 0) || (keys[i].tile != keys[i - 1].tile) || (keys[i].plane != keys[i - 1].plane) || (keys[i].py != keys[i - 1].py)) {
            rows.push_back(i);
        }
    }
    rows.push_back(keys.size());
    const int rowCount = (int)rows.size() - 1;
    std::vector<std::string> errors(rowCount);
    std::vector<std::uint8_t> failed(rowCount, 0);
    std::atomic<bool> stop(false);
    std::atomic<bool> stopped(false);
    parallelForOnGlobalPool(rowCount, threads, [&](int r) {
        const TexelPages::BandHold hold;
        for (std::size_t i = rows[r]; i < rows[r + 1]; ++i) {
            if (stop.load()) {
                return;
            }
            if (cancelled && cancelled()) {
                stopped = true;
                stop = true;

                return;
            }
            TexelPages::PageData page;
            if (!read(pageKey(keys[i]), &page, &errors[r])) {
                failed[r] = 1;
                stop = true;

                return;
            }
            toFloats(page, data + i * (std::size_t)Paint::kPageFloats);
        }
    });
    for (int r = 0; r < rowCount; ++r) {
        if (failed[r]) {
            *error = errors[r].empty() ? std::string("A page could not be read.") : errors[r];

            return false;
        }
    }
    error->clear();

    return !stopped.load();
}
} // namespace TexelSplatDevice

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_GPU
