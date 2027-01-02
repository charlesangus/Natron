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

#ifndef Engine_Nodes_Scene_SceneCurvePath_h
#define Engine_Nodes_Scene_SceneCurvePath_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <map>
#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

/**
 * The first curve of a UsdGeomBasisCurves prim, in world space, as a chain of cubic Bezier
 * segments (linear curves become straight segments, bspline and catmullRom are converted) with an
 * arc-length table. Curve space "u" runs 0..segmentCount(), one unit per segment.
 */
class SceneCurvePath {
public:
    enum Parametrization {
        eNormalizedDistance,
        eNormalizedKnots,
        eDistanceFromStart,
        eDistanceFromEnd,
    };

    struct Sample {
        PXR_NS::GfVec3d position { 0. };
        // Unit length, or zero when the curve is degenerate at the sample.
        PXR_NS::GfVec3d tangent { 0. };
        double u = 0.;
    };

    /**
     * Reads the prim at `time`. Returns false with *error set for a non-BasisCurves prim (a
     * NurbsCurves or HermiteCurves prim is named), an empty or one-point first curve, or a vertex
     * count the basis and wrap cannot form segments from.
     */
    static bool build(const PXR_NS::UsdPrim& prim,
                      PXR_NS::UsdTimeCode time,
                      PXR_NS::UsdGeomXformCache& xforms,
                      SceneCurvePath* path,
                      std::string* error);

    bool periodic() const { return _periodic; }
    int segmentCount() const { return int(_segments.size()); }
    int vertexCount() const { return int(_vertexCount); }
    double length() const { return _length; }

    /// Normalized parametrizations take 0..1; distances take world units. Periodic curves wrap
    /// the value, nonperiodic curves clamp it.
    Sample sample(Parametrization mode, double value) const;
    Sample sampleU(double u) const;

    /**
     * Reads a float, double or float3 (its X) vertex primvar as the distance at each vertex.
     * *notIncreasing is set when any value is lower than the one before it.
     */
    bool loadDistanceAttribute(const PXR_NS::UsdPrim& prim,
                               const std::string& name,
                               PXR_NS::UsdTimeCode time,
                               std::string* error);
    bool distanceAttributeNotIncreasing() const { return _distanceNotIncreasing; }

    /// The first vertex pair whose values bracket `value` wins; a value outside every pair clamps
    /// to the nearest end (*inRange false). Returns false when no distance attribute is loaded.
    bool sampleDistanceAttribute(double value, Sample* sample, bool* inRange = nullptr) const;

    /// Reads a vertex float3 primvar (one value per vertex, or one constant value) as a world-space
    /// direction, interpolated along the curve with the curve's own basis.
    bool loadDirectionPrimvar(const PXR_NS::UsdPrim& prim,
                              const std::string& name,
                              PXR_NS::UsdTimeCode time,
                              std::string* error);
    bool direction(const std::string& name, double u, PXR_NS::GfVec3d* value) const;

private:
    struct Segment {
        PXR_NS::GfVec3d b[4];
    };

    /// The segments the curve's basis and wrap form from one value per vertex.
    std::vector<Segment> toSegments(const std::vector<PXR_NS::GfVec3d>& values) const;
    double vertexToU(double vertex) const;
    double uAtLength(double distance) const;
    double wrapOrClampU(double u) const;

    std::vector<Segment> _segments;
    std::vector<double> _tableU;
    std::vector<double> _tableLength;
    std::map<std::string, std::vector<Segment>> _directions;
    std::vector<double> _distanceValues;
    PXR_NS::GfMatrix4d _localToWorld { 1. };
    size_t _vertexCount = 0;
    double _length = 0.;
    bool _periodic = false;
    bool _linear = false;
    bool _bezier = false;
    bool _catmull = false;
    bool _pinned = false;
    bool _distanceNotIncreasing = false;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneCurvePath_h
