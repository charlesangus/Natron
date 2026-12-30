/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#ifndef NATRON_ENGINE_OPTICS_TRACEDELTA_H
#define NATRON_ENGINE_OPTICS_TRACEDELTA_H

/*
 * Rays from one object point traced in single precision, as differences from a chief ray traced in
 * double precision. Every equation is written so that what the two rays share cancels before anything
 * is rounded: a ray keeps about 1e-6 mm at the sensor however far away its object point is, where
 * single-precision coordinates would keep about 1e-2 mm.
 */

#include <cstdint>
#include <vector>

#include "Engine/Optics/Trace.h"

namespace Natron {
namespace Optics {

    enum class DeltaSurfaceKind : std::int32_t {
        Plane,
        // Sphere or circular cylinder.
        Quadric,
        Asphere,
        Biconic,
    };

    enum DeltaSurfaceFlag : std::int32_t {
        kDeltaStop = 1,
        kDeltaRefracts = 2,
        // A plane that may lie behind the surface before it (see TraceSystem::intersect()).
        kDeltaVirtual = 4,
        kDeltaRim = 8,
        // The asphere's terms are powers of the radius, not of its square.
        kDeltaOddTerms = 16,
    };

    // The chief ray at one surface, in mm from the surface's vertex, and what the surface's equations
    // need of it. Only 32-bit members in groups of four, so a shader can read the same array.
    struct DeltaSurface {
        DeltaSurfaceKind kind = DeltaSurfaceKind::Plane;
        std::int32_t flags = 0;
        // Into DeltaChief::terms: termCount coefficients of the sag's change, then as many of its
        // slope's, both by rising powers from 0 of the terms' variable, over the variable's change.
        std::int32_t firstTerm = 0;
        std::int32_t termCount = 0;

        float point[3] = { 0.f, 0.f, 0.f };
        // Path length from the surface before, or from the front vertex plane.
        float travel = 0.f;

        // Of the arriving ray, and its dot product with the normal.
        float direction[3] = { 0.f, 0.f, 0.f };
        float cosine = 0.f;

        // Unit length, facing the arriving ray.
        float normal[3] = { 0.f, 0.f, 0.f };
        // The length of (dsag/dx, dsag/dy, -1).
        float gradientLength = 1.f;

        // Index ratio; the refracted ray is eta * direction - bend * normal.
        float eta = 1.f;
        float refractedCosine = 0.f;
        float bend = 0.f;
        // Squared distance from the axis minus the squared semi-diameter.
        float rimExcess = 0.f;

        // 1 / semi-diameter, or 1 without one.
        float perSemi = 1.f;
        // Curvatures in x-z and y-z; equal for a surface of revolution.
        float curvatureX = 0.f;
        float curvatureY = 0.f;
        // The base conic is curvatureX x^2 + curvatureY y^2 + curvatureZ z^2 = 2 z.
        float curvatureZ = 0.f;

        // Quadric: 1 along a cylinder's flat axis.
        float flatX = 0.f;
        float flatY = 0.f;
        // (1 + conic) curvature^2 for x^2 and y^2.
        float conicX = 0.f;
        float conicY = 0.f;

        // At the chief ray's hit: the conic's square root, its numerator (the squared radius for an
        // asphere) and the sag's gradient divided by x and by y.
        float root = 1.f;
        float numerator = 0.f;
        float slopeX = 0.f;
        float slopeY = 0.f;

        // The terms' variable runs from -1 on the axis to 1 just past the rim: its change is that of the
        // radius, or of its square, times termScale, and termOrigin its value at the chief ray's hit.
        float radius = 0.f;
        float termScale = 1.f;
        float termOrigin = 0.f;
        float padding = 0.f;
    };
    static_assert(sizeof(DeltaSurface) == 144, "read as tightly packed groups of four");

    struct DeltaChief {
        std::vector<DeltaSurface> surfaces;
        std::vector<float> terms;
        // From the object point, and 1 / its distance to the front vertex plane along the ray.
        float direction[3] = { 0.f, 0.f, 0.f };
        float perDistance = 0.f;
        // Leaving the last surface, and the path length from there to the sensor plane.
        float exitDirection[3] = { 0.f, 0.f, 0.f };
        float exitTravel = 0.f;
        float exitSlope[2] = { 0.f, 0.f };

        // The ray itself: where it crosses the front vertex plane and lands on the sensor plane (mm),
        // dx / dz and dy / dz there, and its crossings of the stop and of the first surface in their
        // semi-diameters.
        double front[2] = { 0., 0. };
        double landing[2] = { 0., 0. };
        double slope[2] = { 0., 0. };
        double stop[2] = { 0., 0. };
        double firstSurface[2] = { 0., 0. };
    };

    // Traces and records the ray from origin through (frontX, frontY) on the front vertex plane to the
    // plane z = sensorZ. False when it does not get through, or crosses a surface traceDeltas() has no
    // equations for: a toroid, an odd asphere with a term in r, whose slope jumps on the axis, or an
    // asphere whose terms are too large for single precision wherever they are taken about.
    bool recordChiefRay(const TraceSystem& system,
                        int wavelengthIndex,
                        const Vec3& origin,
                        double frontX,
                        double frontY,
                        double sensorZ,
                        DeltaChief* chief);

    constexpr int kDeltaLanes = 8;

    // Differences from the chief ray's values in DeltaChief.
    struct DeltaHits {
        alignas(32) float landingX[kDeltaLanes];
        float landingY[kDeltaLanes];
        float slopeX[kDeltaLanes];
        float slopeY[kDeltaLanes];
        float stopX[kDeltaLanes];
        float stopY[kDeltaLanes];
        float firstSurfaceX[kDeltaLanes];
        float firstSurfaceY[kDeltaLanes];
        // Non-zero for a ray that crosses some rim's plane outside it, and for one that reaches the
        // sensor plane; the rest of a ray that does not is undefined.
        std::int32_t blocked[kDeltaLanes];
        std::int32_t valid[kDeltaLanes];
    };

    enum class DeltaCode {
        // The fastest this machine runs. All of them give the same bits.
        Best,
        Baseline,
        Avx2,
    };

    bool deltaCodeSupported(DeltaCode code);

    // Traces kDeltaLanes rays from the chief ray's object point, through the front vertex plane at
    // offsets (x, y) from it, in mm.
    void traceDeltas(const DeltaChief& chief,
                     const float x[kDeltaLanes],
                     const float y[kDeltaLanes],
                     DeltaHits* hits,
                     DeltaCode code = DeltaCode::Best);

} // namespace Optics
} // namespace Natron

#endif // NATRON_ENGINE_OPTICS_TRACEDELTA_H
