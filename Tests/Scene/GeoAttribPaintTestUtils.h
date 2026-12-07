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

#ifndef Tests_Scene_GeoAttribPaintTestUtils_h
#define Tests_Scene_GeoAttribPaintTestUtils_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <array>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoPaintMesh.h"
#include "Engine/Nodes/Scene/SceneRaster.h"

NATRON_NAMESPACE_ENTER

namespace GeoAttribPaintTest {
/**
 * Appends a grid of nx x ny quads with cells of size step. Its point (i, j), i along x and j
 * along y, is at origin + (i * step, j * step, 0), or at origin + (i * step, 0, -j * step) when
 * upY is set; points are numbered row by row from the first new point, i fastest, and so are the
 * quads. The quads face +Z, or +Y with upY, and the other way with flip. With withUv, each new
 * point gets uv (i / nx, j / ny).
 **/
inline void
appendGrid(GeoDetailBuilder& b,
           int nx,
           int ny,
           double step = 1.,
           std::array<double, 3> origin = { 0., 0., 0. },
           bool upY = false,
           bool withUv = true,
           bool flip = false)
{
    const GeoOffset first = b.appendPoints(GeoIndex((nx + 1) * (ny + 1)));
    GeoAttribute* uv = nullptr;
    if (withUv) {
        uv = b.attributeForWriting(eGeoAttribClassPoint, "uv");
        if (!uv) {
            GeoAttributeDesc desc;
            desc.name = "uv";
            desc.storage = eGeoStorageFloat32;
            desc.tupleSize = 3;
            uv = &b.addAttribute(eGeoAttribClassPoint, desc);
        }
    }
    for (int j = 0; j <= ny; ++j) {
        for (int i = 0; i <= nx; ++i) {
            const GeoOffset p = first + GeoOffset(j * (nx + 1) + i);
            if (upY) {
                b.setPointPosition(p, origin[0] + i * step, origin[1], origin[2] - j * step);
            } else {
                b.setPointPosition(p, origin[0] + i * step, origin[1] + j * step, origin[2]);
            }
            if (uv) {
                const float value[3] = { float(i) / float(nx), float(j) / float(ny), 0.f };
                uv->setTuple<float>(std::size_t(p), std::span<const float>(value, 3));
            }
        }
    }
    for (int j = 0; j < ny; ++j) {
        for (int i = 0; i < nx; ++i) {
            const GeoOffset p00 = first + GeoOffset(j * (nx + 1) + i);
            GeoOffset corners[4] = { p00, p00 + 1, p00 + 1 + GeoOffset(nx + 1), p00 + GeoOffset(nx + 1) };
            if (flip) {
                std::swap(corners[1], corners[3]);
            }
            b.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(corners, 4));
        }
    }
}

inline GeoDetail
makeGrid(int nx,
         int ny,
         double step = 1.,
         std::array<double, 3> origin = { 0., 0., 0. },
         bool upY = false,
         bool withUv = true)
{
    GeoDetailBuilder b;
    appendGrid(b, nx, ny, step, origin, upY, withUv);

    return b.finish();
}

// The cube [x0, x0 + 1] x [0, 1] x [0, 1], six quads facing out over eight shared points.
inline void
appendBox(GeoDetailBuilder& b,
          double x0)
{
    const GeoOffset first = b.appendPoints(8);
    for (int k = 0; k < 8; ++k) {
        b.setPointPosition(first + k, x0 + (k & 1), (k >> 1) & 1, (k >> 2) & 1);
    }
    const int faces[6][4] = { { 0, 2, 3, 1 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 4, 6, 2 }, { 1, 3, 7, 5 } };
    for (const auto& face : faces) {
        const GeoOffset corners[4] = { first + face[0], first + face[1], first + face[2], first + face[3] };
        b.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(corners, 4));
    }
}

/**
 * An orthographic camera at eye looking down -Z, +Y up, whose view spans height world units
 * (and as many across): view (u, v) looks along -Z through eye + ((u - 0.5) * height,
 * (v - 0.5) * height, 0).
 **/
inline SceneRaster::ExplicitCamera
orthoDownZ(const std::array<double, 3>& eye,
           double height)
{
    SceneRaster::ExplicitCamera camera;
    camera.cameraToWorld[12] = eye[0];
    camera.cameraToWorld[13] = eye[1];
    camera.cameraToWorld[14] = eye[2];
    camera.viewHeight = height;
    camera.aspect = 1.;
    camera.orthographic = true;
    camera.nearClip = 0.01;
    camera.farClip = 1000.;

    return camera;
}

/**
 * An orthographic camera at eye looking down -Y with -Z up on screen: view (u, v) looks along -Y
 * through eye + ((u - 0.5) * height, 0, -(v - 0.5) * height).
 **/
inline SceneRaster::ExplicitCamera
orthoDownY(const std::array<double, 3>& eye,
           double height)
{
    SceneRaster::ExplicitCamera camera = orthoDownZ(eye, height);
    const double rotation[9] = { 1., 0., 0., 0., 0., -1., 0., 1., 0. };
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            camera.cameraToWorld[r * 4 + c] = rotation[r * 3 + c];
        }
    }

    return camera;
}

inline GeoPaintMesh
buildMesh(const GeoDetail& detail)
{
    GeoPaintMesh mesh;
    std::string error;
    if (!buildGeoPaintMesh(detail, std::function<bool()>(), &mesh, &error)) {
        mesh = GeoPaintMesh();
    }

    return mesh;
}
} // namespace GeoAttribPaintTest

NATRON_NAMESPACE_EXIT

#endif // Tests_Scene_GeoAttribPaintTestUtils_h
