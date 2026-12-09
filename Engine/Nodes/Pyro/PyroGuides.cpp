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

#include "PyroGuides.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoTopology.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Pyro/PyroCombustion.h"
#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroFields.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr std::array<float, 3> kVoxelSizeColor = { 0.3f, 1.f, 0.3f };
constexpr std::array<float, 3> kBoundingBoxColor = { 1.f, 1.f, 1.f };
constexpr std::array<float, 3> kActiveRegionColor = { 1.f, 0.75f, 0.2f };

// Points are indexed from 0 here and moved to the builder's offsets when appended.
struct GuideGeometry {
    std::vector<SparseTileVec3d> points;
    std::vector<std::array<float, 3>> colors;
    std::vector<float> values;
    std::vector<std::int32_t> polygonCounts;
    std::vector<GeoOffset> polygonPoints;
    std::vector<std::int32_t> lineCounts;
    std::vector<GeoOffset> linePoints;
    // Above 0, the points get this pscale, so the loose points of the 3D guide have a size.
    float pscale = 0.f;

    GeoOffset addPoint(const SparseTileVec3d& p,
                       const std::array<float, 3>& color,
                       float value)
    {
        points.push_back(p);
        colors.push_back(color);
        values.push_back(value);

        return (GeoOffset)points.size() - 1;
    }
};

bool
isCancelled(const std::atomic<bool>* cancelled)
{
    return cancelled && cancelled->load(std::memory_order_relaxed);
}

struct WorldBox {
    SparseTileVec3d lo;
    SparseTileVec3d hi;
};

int
floorDiv(int a,
         int b)
{
    return (a >= 0) ? (a / b) : -((-a + b - 1) / b);
}

// A tile's voxel centres lie on the integers 8t to 8t + 7, so its cells reach half a voxel past them.
WorldBox
tileBox(const SparseTileField& field,
        const SparseTileCoord& lo,
        const SparseTileCoord& hi)
{
    const double half = 0.5;
    WorldBox box;
    box.lo = field.indexToWorld({ lo.x * (double)kSparseTileDim - half, lo.y * (double)kSparseTileDim - half, lo.z * (double)kSparseTileDim - half });
    box.hi = field.indexToWorld({ (hi.x + 1) * (double)kSparseTileDim - half, (hi.y + 1) * (double)kSparseTileDim - half, (hi.z + 1) * (double)kSparseTileDim - half });

    return box;
}

bool
activeBounds(const SparseTileField& field,
             WorldBox* box)
{
    const std::vector<SparseTileCoord>& coords = field.topology().coords();
    if (coords.empty()) {
        return false;
    }
    SparseTileCoord lo = coords.front();
    SparseTileCoord hi = coords.front();
    for (const SparseTileCoord& c : coords) {
        lo = { std::min(lo.x, c.x), std::min(lo.y, c.y), std::min(lo.z, c.z) };
        hi = { std::max(hi.x, c.x), std::max(hi.y, c.y), std::max(hi.z, c.z) };
    }
    *box = tileBox(field, lo, hi);

    return true;
}

void
addBox(GuideGeometry& g,
       const WorldBox& box,
       const std::array<float, 3>& color)
{
    GeoOffset corner[8];
    for (int i = 0; i < 8; ++i) {
        const SparseTileVec3d p = { (i & 1) ? box.hi[0] : box.lo[0], (i & 2) ? box.hi[1] : box.lo[1], (i & 4) ? box.hi[2] : box.lo[2] };
        corner[i] = g.addPoint(p, color, 0.f);
    }
    const int bottom[] = { 0, 1, 3, 2, 0 };
    const int top[] = { 4, 5, 7, 6, 4 };
    for (const int* loop : { bottom, top }) {
        g.lineCounts.push_back(5);
        for (int i = 0; i < 5; ++i) {
            g.linePoints.push_back(corner[loop[i]]);
        }
    }
    for (int i = 0; i < 4; ++i) {
        g.lineCounts.push_back(2);
        g.linePoints.push_back(corner[bottom[i]]);
        g.linePoints.push_back(corner[top[i]]);
    }
}

float
length(const SparseTileVec3f& v)
{
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

// The value a guide draws at a world position.
using GuideSampler = std::function<float(const SparseTileVec3d&)>;

const char*
scalarFieldOf(PyroFieldGuide guide)
{
    switch (guide) {
    case PyroFieldGuide::eDensity:
        return kPyroDensityField;
    case PyroFieldGuide::eTemperature:
        return kPyroTemperatureField;
    case PyroFieldGuide::eFlame:
        return kPyroFlameField;
    case PyroFieldGuide::eSpeed:
        return kPyroSpeedField;
    case PyroFieldGuide::eDivergence:
        return kPyroDivergenceField;
    case PyroFieldGuide::ePressure:
        return kPyroPressureField;
    case PyroFieldGuide::eCollision:
        return kPyroCollisionField;
    default:
        return nullptr;
    }
}

std::string
missingFieldNote(PyroFieldGuide guide)
{
    switch (guide) {
    case PyroFieldGuide::eFlame:
        return "the Flame guide draws nothing: the simulation has no flame field; turn on Create Flame Field.";
    case PyroFieldGuide::eDivergence:
        return "the Divergence guide draws nothing: the simulation has no divergence field; turn on Add Expansion.";
    case PyroFieldGuide::ePressure:
        return "the Pressure guide draws nothing: solved frames do not keep the pressure, only a field named pressure.";
    case PyroFieldGuide::eCollision:
        return "the Collision guide draws nothing: the simulation has no collision field; connect a collider to Volumes Or Geometry For Collision with Build Collision Mask on, or close a ground plane.";
    default:
        return std::string("the guide draws nothing: the simulation has no ") + scalarFieldOf(guide) + " field.";
    }
}

// The scalar field a field guide reads, -1 for the length of the velocity: speed reads the speed
// field when the simulation keeps one, the length of the velocity otherwise.
bool
fieldScalarFor(const SparseTileField& field,
               PyroFieldGuide guide,
               int* scalar)
{
    *scalar = -1;
    if (guide == PyroFieldGuide::eVelocity) {
        return true;
    }
    const char* name = scalarFieldOf(guide);
    if (!name) {
        return false;
    }
    *scalar = field.scalarFieldIndex(name);

    return (*scalar >= 0) || (guide == PyroFieldGuide::eSpeed);
}

GuideSampler
fieldSampler(const SparseTileField& field,
             int scalar)
{
    if (scalar >= 0) {
        return [&field, scalar](const SparseTileVec3d& p) { return field.sampleScalar(scalar, p); };
    }

    return [&field](const SparseTileVec3d& p) { return length(field.sampleVelocity(p)); };
}

// The amount times the hourglass filter's strength at @p p, from the velocity faces half a velocity
// voxel either side of it along each axis.
float
hourglassWeight(const SparseTileField& field,
                const PyroHourglassSettings& settings,
                const SparseTileVec3d& p)
{
    if (!(settings.amount > 0.)) {
        return 0.f;
    }
    const double half = 0.5 * field.velocityVoxelSize();
    float div = 0.f;
    float speed2 = 0.f;
    for (int a = 0; a < 3; ++a) {
        SparseTileVec3d lo = p;
        SparseTileVec3d hi = p;
        lo[a] -= half;
        hi[a] += half;
        const float l = field.sampleVelocity(lo)[a];
        const float h = field.sampleVelocity(hi)[a];
        div += h - l;
        const float mid = 0.5f * (l + h);
        speed2 += mid * mid;
    }

    return (float)settings.amount * pyroHourglassStrength(settings, div, speed2, (float)(1. / field.velocityVoxelSize()));
}

GuideSampler
shapeSampler(const SparseTileField& field,
             PyroShapeGuide guide,
             const std::shared_ptr<const PyroShapeProbe>& probe,
             const PyroHourglassSettings& hourglass)
{
    switch (guide) {
    case PyroShapeGuide::eDisturbance:
        return [probe](const SparseTileVec3d& p) { return probe->strength(PyroShapeForceKind::eDisturbance, p); };
    case PyroShapeGuide::eTurbulence:
        return [probe](const SparseTileVec3d& p) { return probe->strength(PyroShapeForceKind::eTurbulence, p); };
    case PyroShapeGuide::eShredding:
        return [probe](const SparseTileVec3d& p) { return probe->strength(PyroShapeForceKind::eShredding, p); };
    case PyroShapeGuide::eHourglass:
        return [&field, hourglass](const SparseTileVec3d& p) { return hourglassWeight(field, hourglass, p); };
    case PyroShapeGuide::eNone:
        break;
    }

    return GuideSampler();
}

// The plane and 3D layout of a shape guide; guide stays No Guide, so no velocity lines are drawn.
PyroGuideSettings
layoutOf(const PyroShapeGuideSettings& s)
{
    PyroGuideSettings g;
    g.visualizeAs = s.visualizeAs;
    g.plane = s.plane;
    g.planePosition = s.planePosition;
    g.range = s.range;
    g.divisions = s.divisions;

    return g;
}

// The threshold field and the control field, when used, of the force @p guide draws.
std::vector<std::string>
shapeFieldsOf(PyroShapeGuide guide,
              const PyroShapeSettings& shape)
{
    const auto fields = [](const std::string& threshold, const PyroControlSettings& control) {
        std::vector<std::string> names = { threshold };
        if (control.use && (control.field != threshold)) {
            names.push_back(control.field);
        }

        return names;
    };
    switch (guide) {
    case PyroShapeGuide::eDisturbance:
        return fields(shape.disturbance.thresholdField, shape.disturbance.control);
    case PyroShapeGuide::eTurbulence:
        return fields(shape.turbulence.thresholdField, shape.turbulence.control);
    case PyroShapeGuide::eShredding:
        return fields(shape.shredding.thresholdField, shape.shredding.control);
    case PyroShapeGuide::eHourglass:
    case PyroShapeGuide::eNone:
        break;
    }

    return std::vector<std::string>();
}

const char*
shapeGuideName(PyroShapeGuide guide)
{
    switch (guide) {
    case PyroShapeGuide::eDisturbance:
        return "Disturbance";
    case PyroShapeGuide::eTurbulence:
        return "Turbulence";
    case PyroShapeGuide::eShredding:
        return "Shredding";
    case PyroShapeGuide::eHourglass:
        return "Hourglass Filtering";
    case PyroShapeGuide::eNone:
        break;
    }

    return "";
}

bool
insideActiveTile(const SparseTileField& field,
                 const SparseTileVec3d& world)
{
    const SparseTileVec3d index = field.worldToIndex(world);
    SparseTileCoord tile;
    std::int32_t* axes[] = { &tile.x, &tile.y, &tile.z };
    for (int a = 0; a < 3; ++a) {
        if (!std::isfinite(index[a]) || (std::abs(index[a]) > (double)std::numeric_limits<std::int32_t>::max() / 2)) {
            return false;
        }
        *axes[a] = floorDiv((int)std::floor(index[a] + 0.5), kSparseTileDim);
    }

    return field.isTileActive(tile);
}

void
addVelocityLine(GuideGeometry& g,
                const SparseTileField& field,
                const PyroGuideSettings& s,
                const SparseTileVec3d& p,
                float speed)
{
    if (speed <= 0.f) {
        return;
    }
    const SparseTileVec3f v = field.sampleVelocity(p);
    const std::array<float, 3> color = pyroGuideColor(pyroGuideRampPosition(speed, s.range));
    const SparseTileVec3d end = { p[0] + v[0] * s.lineSeconds, p[1] + v[1] * s.lineSeconds, p[2] + v[2] * s.lineSeconds };
    g.lineCounts.push_back(2);
    g.linePoints.push_back(g.addPoint(p, color, speed));
    g.linePoints.push_back(g.addPoint(end, color, speed));
}

bool
planeGuide(GuideGeometry& g,
           const SparseTileField& field,
           const PyroGuideSettings& s,
           const GuideSampler& sample,
           const char* positionLabel,
           const std::atomic<bool>* cancelled,
           std::string* note)
{
    WorldBox box;
    if (!activeBounds(field, &box)) {
        *note = "the guide draws nothing: the simulation has no active tiles.";

        return false;
    }
    const int first = (s.plane == PyroGuidePlane::eYZ) ? 1 : (s.plane == PyroGuidePlane::eZX) ? 2
                                                                                              : 0;
    const int a = first;
    const int b = (first + 1) % 3;
    const int n = (first + 2) % 3;
    const double position = s.planePosition[n];
    if ((position < box.lo[n]) || (position > box.hi[n])) {
        *note = std::string("the guide draws nothing: ") + positionLabel + " puts the plane outside the simulation's bounds.";

        return false;
    }
    const int du = std::max(1, s.divisions[a]);
    const int dv = std::max(1, s.divisions[b]);
    const double su = (box.hi[a] - box.lo[a]) / du;
    const double sv = (box.hi[b] - box.lo[b]) / dv;
    const bool velocity = (s.guide == PyroFieldGuide::eVelocity);
    for (int j = 0; j < dv; ++j) {
        if (isCancelled(cancelled)) {
            return false;
        }
        for (int i = 0; i < du; ++i) {
            SparseTileVec3d centre;
            centre[a] = box.lo[a] + (i + 0.5) * su;
            centre[b] = box.lo[b] + (j + 0.5) * sv;
            centre[n] = position;
            const float value = sample(centre);
            if (!std::isfinite(value) || ((double)value < s.range[0])) {
                continue;
            }
            if (velocity) {
                addVelocityLine(g, field, s, centre, value);
                continue;
            }
            const std::array<float, 3> color = pyroGuideColor(pyroGuideRampPosition(value, s.range));
            const double us[] = { box.lo[a] + i * su, box.lo[a] + (i + 1) * su, box.lo[a] + (i + 1) * su, box.lo[a] + i * su };
            const double vs[] = { box.lo[b] + j * sv, box.lo[b] + j * sv, box.lo[b] + (j + 1) * sv, box.lo[b] + (j + 1) * sv };
            g.polygonCounts.push_back(4);
            for (int c = 0; c < 4; ++c) {
                SparseTileVec3d corner;
                corner[a] = us[c];
                corner[b] = vs[c];
                corner[n] = position;
                g.polygonPoints.push_back(g.addPoint(corner, color, value));
            }
        }
    }

    return true;
}

bool
volumeGuide(GuideGeometry& g,
            const SparseTileField& field,
            const PyroGuideSettings& s,
            const GuideSampler& sample,
            const std::atomic<bool>* cancelled,
            std::string* note)
{
    WorldBox box;
    if (!activeBounds(field, &box)) {
        *note = "the guide draws nothing: the simulation has no active tiles.";

        return false;
    }
    const int d[] = { std::max(1, s.divisions[0]), std::max(1, s.divisions[1]), std::max(1, s.divisions[2]) };
    const double step[] = { (box.hi[0] - box.lo[0]) / d[0], (box.hi[1] - box.lo[1]) / d[1], (box.hi[2] - box.lo[2]) / d[2] };
    const bool velocity = (s.guide == PyroFieldGuide::eVelocity);
    if (!velocity) {
        g.pscale = (float)(0.5 * std::min({ step[0], step[1], step[2] }));
    }
    for (int k = 0; k < d[2]; ++k) {
        for (int j = 0; j < d[1]; ++j) {
            if (isCancelled(cancelled)) {
                return false;
            }
            for (int i = 0; i < d[0]; ++i) {
                const SparseTileVec3d p = { box.lo[0] + (i + 0.5) * step[0], box.lo[1] + (j + 0.5) * step[1], box.lo[2] + (k + 0.5) * step[2] };
                if (!insideActiveTile(field, p)) {
                    continue;
                }
                const float value = sample(p);
                if (!std::isfinite(value) || ((double)value <= s.range[0])) {
                    continue;
                }
                if (velocity) {
                    addVelocityLine(g, field, s, p, value);
                } else {
                    (void)g.addPoint(p, pyroGuideColor(pyroGuideRampPosition(value, s.range)), value);
                }
            }
        }
    }

    return true;
}

bool
boxGuide(GuideGeometry& g,
         const SparseTileField& field,
         PyroFieldGuide guide,
         const std::atomic<bool>* cancelled,
         std::string* note)
{
    const std::vector<SparseTileCoord>& coords = field.topology().coords();
    if (coords.empty()) {
        *note = "the guide draws nothing: the simulation has no active tiles.";

        return false;
    }
    if (guide == PyroFieldGuide::eActiveRegion) {
        for (std::size_t i = 0; i < coords.size(); ++i) {
            if (((i % 4096) == 0) && isCancelled(cancelled)) {
                return false;
            }
            addBox(g, tileBox(field, coords[i], coords[i]), kActiveRegionColor);
        }

        return true;
    }
    WorldBox box;
    (void)activeBounds(field, &box);
    if (guide == PyroFieldGuide::eVoxelSize) {
        const double h = field.voxelSize();
        box.hi = { box.lo[0] + h, box.lo[1] + h, box.lo[2] + h };
        addBox(g, box, kVoxelSizeColor);
    } else {
        addBox(g, box, kBoundingBoxColor);
    }

    return true;
}

// The smallest and largest finite value @p sample gives at the voxel centres of the active tiles.
bool
samplerRange(const SparseTileField& field,
             const GuideSampler& sample,
             std::array<double, 2>& range,
             const std::atomic<bool>* cancelled)
{
    double low = std::numeric_limits<double>::infinity();
    double high = -std::numeric_limits<double>::infinity();
    for (const SparseTileCoord& c : field.topology().coords()) {
        if (isCancelled(cancelled)) {
            return false;
        }
        for (int k = 0; k < kSparseTileDim; ++k) {
            for (int j = 0; j < kSparseTileDim; ++j) {
                for (int i = 0; i < kSparseTileDim; ++i) {
                    const SparseTileVec3d index = { (double)(c.x * kSparseTileDim + i), (double)(c.y * kSparseTileDim + j), (double)(c.z * kSparseTileDim + k) };
                    const float value = sample(field.indexToWorld(index));
                    if (std::isfinite(value)) {
                        low = std::min(low, (double)value);
                        high = std::max(high, (double)value);
                    }
                }
            }
        }
    }
    if (!(low <= high)) {
        return false;
    }
    range = { low, high };

    return true;
}

void
appendGeometry(GeoDetailBuilder& builder,
               const GuideGeometry& g)
{
    const GeoOffset first = builder.appendPoints((GeoIndex)g.points.size());
    const GeoOffset end = first + (GeoOffset)g.points.size();
    for (std::size_t i = 0; i < g.points.size(); ++i) {
        builder.setPointPosition(first + (GeoOffset)i, g.points[i][0], g.points[i][1], g.points[i][2]);
    }
    {
        GeoAttributeDesc desc;
        desc.name = "Cd";
        desc.tupleSize = 3;
        desc.typeInfo = eGeoTypeInfoColour;
        GeoAttribute& cd = builder.addAttribute(eGeoAttribClassPoint, desc);
        for (std::size_t i = 0; i < g.points.size(); ++i) {
            cd.setTuple<float>((std::size_t)(first + (GeoOffset)i), std::span<const float>(g.colors[i].data(), 3));
        }
    }
    {
        GeoAttributeDesc desc;
        desc.name = kPyroGuideValueAttrib;
        GeoAttribute& value = builder.addAttribute(eGeoAttribClassPoint, desc);
        for (std::size_t i = 0; i < g.points.size(); ++i) {
            value.set<float>((std::size_t)(first + (GeoOffset)i), g.values[i]);
        }
    }
    if (g.pscale > 0.f) {
        GeoAttributeDesc desc;
        desc.name = "pscale";
        GeoAttribute& pscale = builder.addAttribute(eGeoAttribClassPoint, desc);
        for (GeoOffset p = first; p < end; ++p) {
            pscale.set<float>((std::size_t)p, g.pscale);
        }
    }

    const auto appendPrims = [&](GeoPrimitiveTypeEnum type, const std::vector<std::int32_t>& counts, const std::vector<GeoOffset>& local) {
        if (counts.empty()) {
            return;
        }
        std::vector<GeoOffset> points(local.size());
        for (std::size_t i = 0; i < local.size(); ++i) {
            points[i] = first + local[i];
        }
        (void)builder.appendPrimitives(type, std::span<const std::int32_t>(counts), std::span<const GeoOffset>(points));
    };
    appendPrims(eGeoPrimitivePolygon, g.polygonCounts, g.polygonPoints);
    appendPrims(eGeoPrimitivePolyline, g.lineCounts, g.linePoints);
}

} // anonymous namespace

std::array<float, 3>
pyroGuideColor(float t)
{
    static const std::array<float, 3> stops[] = {
        { 0.f, 0.f, 1.f },
        { 0.f, 1.f, 1.f },
        { 0.f, 1.f, 0.f },
        { 1.f, 1.f, 0.f },
        { 1.f, 0.f, 0.f },
    };
    constexpr int last = (int)(sizeof(stops) / sizeof(stops[0])) - 1;
    const float x = std::clamp(std::isfinite(t) ? t : 0.f, 0.f, 1.f) * (float)last;
    const int i = std::min(last - 1, (int)std::floor(x));
    const float f = x - (float)i;
    std::array<float, 3> c;
    for (int k = 0; k < 3; ++k) {
        c[k] = stops[i][k] + (stops[i + 1][k] - stops[i][k]) * f;
    }

    return c;
}

float
pyroGuideRampPosition(double value,
                      const std::array<double, 2>& range)
{
    if (range[1] <= range[0]) {
        return (value >= range[0]) ? 1.f : 0.f;
    }

    return (float)std::clamp((value - range[0]) / (range[1] - range[0]), 0., 1.);
}

bool
pyroGuideIsField(PyroFieldGuide guide)
{
    return (guide == PyroFieldGuide::eVelocity) || (scalarFieldOf(guide) != nullptr);
}

bool
pyroAppendGuide(GeoDetailBuilder& builder,
                const SparseTileField& field,
                const PyroGuideSettings& settings,
                std::string* note,
                const std::atomic<bool>* cancelled)
{
    note->clear();
    if (settings.guide == PyroFieldGuide::eNone) {
        return false;
    }
    GuideGeometry g;
    if (!pyroGuideIsField(settings.guide)) {
        if (!boxGuide(g, field, settings.guide, cancelled, note)) {
            return false;
        }
    } else {
        int scalar = -1;
        if (!fieldScalarFor(field, settings.guide, &scalar)) {
            *note = missingFieldNote(settings.guide);

            return false;
        }
        const GuideSampler sample = fieldSampler(field, scalar);
        const bool drawn = (settings.visualizeAs == PyroGuideVisualization::ePlane) ? planeGuide(g, field, settings, sample, "Plane Position", cancelled, note) : volumeGuide(g, field, settings, sample, cancelled, note);
        if (!drawn) {
            return false;
        }
    }
    if (g.points.empty() || isCancelled(cancelled)) {
        return false;
    }
    appendGeometry(builder, g);

    return true;
}

bool
pyroGuideComputeRange(const SparseTileField& field,
                      PyroFieldGuide guide,
                      std::array<double, 2>& range,
                      const std::atomic<bool>* cancelled)
{
    int scalar = -1;
    if (!pyroGuideIsField(guide) || !fieldScalarFor(field, guide, &scalar) || (field.tileCount() == 0)) {
        return false;
    }
    if (scalar >= 0) {
        const PyroScalarRange r = pyroScalarRange(field, scalar, cancelled);
        if (!r.found) {
            return false;
        }
        range = { r.min, r.max };

        return true;
    }

    return samplerRange(field, fieldSampler(field, scalar), range, cancelled);
}

bool
pyroAppendShapeGuide(GeoDetailBuilder& builder,
                     const SparseTileField& field,
                     const PyroShapeGuideSettings& settings,
                     const PyroShapeSettings& shape,
                     const PyroHourglassSettings& hourglass,
                     double time,
                     std::string* note,
                     const std::atomic<bool>* cancelled)
{
    note->clear();
    if (settings.guide == PyroShapeGuide::eNone) {
        return false;
    }
    const std::shared_ptr<const PyroShapeProbe> probe = std::make_shared<const PyroShapeProbe>(field, time, shape);
    const GuideSampler sample = shapeSampler(field, settings.guide, probe, hourglass);
    const PyroGuideSettings layout = layoutOf(settings);
    GuideGeometry g;
    const bool drawn = (settings.visualizeAs == PyroGuideVisualization::ePlane) ? planeGuide(g, field, layout, sample, "Shape Guide Plane Position", cancelled, note) : volumeGuide(g, field, layout, sample, cancelled, note);
    if (!drawn) {
        return false;
    }
    *note = pyroShapeGuideMissingNote(field, settings.guide, shape);
    if (g.points.empty() || isCancelled(cancelled)) {
        return false;
    }
    appendGeometry(builder, g);

    return true;
}

bool
pyroShapeGuideComputeRange(const SparseTileField& field,
                           PyroShapeGuide guide,
                           const PyroShapeSettings& shape,
                           const PyroHourglassSettings& hourglass,
                           double time,
                           std::array<double, 2>& range,
                           const std::atomic<bool>* cancelled)
{
    if ((guide == PyroShapeGuide::eNone) || (field.tileCount() == 0)) {
        return false;
    }
    const std::shared_ptr<const PyroShapeProbe> probe = std::make_shared<const PyroShapeProbe>(field, time, shape);

    return samplerRange(field, shapeSampler(field, guide, probe, hourglass), range, cancelled);
}

std::string
pyroShapeGuideMissingNote(const SparseTileField& field,
                          PyroShapeGuide guide,
                          const PyroShapeSettings& shape)
{
    const std::vector<std::string> fields = shapeFieldsOf(guide, shape);
    if ((guide == PyroShapeGuide::eShredding) && !fields.empty() && (field.scalarFieldIndex(fields[0]) < 0)) {
        return "shredding is off, so the Shredding shape guide draws zero: the threshold field " + fields[0] + " is not in the simulation.";
    }
    std::string missing;
    for (const std::string& name : fields) {
        if (field.scalarFieldIndex(name) < 0) {
            missing += (missing.empty() ? "" : ", ") + name;
        }
    }
    if (missing.empty()) {
        return std::string();
    }

    return std::string("the ") + shapeGuideName(guide) + " shape guide draws the force ungated: the simulation has no " + missing + " field.";
}

std::unique_ptr<SparseTileField>
pyroFieldFromSolved(const GeoDetail& solved,
                    double voxelSize,
                    double velocityVoxelScale,
                    const std::string& scalar,
                    PyroSolvedVelocity velocity,
                    const std::atomic<bool>* cancelled,
                    std::string* error)
{
    return pyroFieldFromSolved(solved, voxelSize, velocityVoxelScale, scalar.empty() ? std::vector<std::string>() : std::vector<std::string> { scalar }, velocity, cancelled, error);
}

std::unique_ptr<SparseTileField>
pyroFieldFromSolved(const GeoDetail& solved,
                    double voxelSize,
                    double velocityVoxelScale,
                    const std::vector<std::string>& scalars,
                    PyroSolvedVelocity velocity,
                    const std::atomic<bool>* cancelled,
                    std::string* error)
{
    std::unique_ptr<SparseTileField> field;
    try {
        field.reset(new SparseTileField(voxelSize, { 0., 0., 0. }, velocityVoxelScale));
    } catch (const std::invalid_argument& e) {
        *error = e.what();

        return std::unique_ptr<SparseTileField>();
    }
    std::vector<std::pair<std::string, GeoVDBGridBaseConstPtr>> grids;
    std::set<std::string> named;
    solved.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (solved.primitiveType(prim) != eGeoPrimitiveVDB) {
            return;
        }
        std::string name(geoVDBName(solved, prim));
        if (named.insert(name).second) {
            grids.emplace_back(std::move(name), geoVDBGrid(solved, prim));
        }
    });
    const std::set<std::string> wanted(scalars.begin(), scalars.end());
    // The solver always holds density and temperature, with 0 outside, whatever a frame carries.
    const auto isBaseField = [](const std::string& name) {
        return (name == kPyroDensityField) || (name == kPyroTemperatureField);
    };
    for (const std::string& name : wanted) {
        if (isBaseField(name)) {
            (void)field->addScalarField(name, 0.f);
        }
    }
    GeoVDBGridBaseConstPtr velocityGrid;
    for (const auto& grid : grids) {
        if (isCancelled(cancelled)) {
            return std::unique_ptr<SparseTileField>();
        }
        if (grid.first == kSparseTileVelocityGridName) {
            velocityGrid = grid.second;
            continue;
        }
        const openvdb::FloatGrid::ConstPtr floatGrid = openvdb::gridConstPtrCast<openvdb::FloatGrid>(grid.second);
        const bool baseField = isBaseField(grid.first);
        if ((wanted.count(grid.first) != 0) && (floatGrid || baseField)) {
            const int index = baseField ? field->scalarFieldIndex(grid.first) : field->addScalarField(grid.first, floatGrid->background());
            if (!sparseTileImportScalar(*field, index, grid.second, error)) {
                return std::unique_ptr<SparseTileField>();
            }
            continue;
        }
        // Every grid a solved frame carries joins the active set, so tiles match the solver's.
        if (!floatGrid && !openvdb::gridConstPtrCast<openvdb::Vec3fGrid>(grid.second)) {
            continue;
        }
        if (!sparseTileImportTiles(*field, grid.second, error)) {
            return std::unique_ptr<SparseTileField>();
        }
    }
    bool anyScalar = false;
    for (const std::string& name : wanted) {
        anyScalar = anyScalar || (field->scalarFieldIndex(name) >= 0);
    }
    const bool wantsVelocity = (velocity == PyroSolvedVelocity::eRead) || ((velocity == PyroSolvedVelocity::eReadWithoutScalar) && !anyScalar);
    if (wantsVelocity && velocityGrid) {
        if (isCancelled(cancelled) || !sparseTileImportVelocity(*field, velocityGrid, error)) {
            return std::unique_ptr<SparseTileField>();
        }
    }

    return field;
}

std::unique_ptr<SparseTileField>
pyroGuideFieldFromSolved(const GeoDetail& solved,
                         double voxelSize,
                         double velocityVoxelScale,
                         PyroFieldGuide guide,
                         const std::atomic<bool>* cancelled,
                         std::string* error)
{
    const char* scalar = scalarFieldOf(guide);
    const PyroSolvedVelocity velocity = (guide == PyroFieldGuide::eVelocity) ? PyroSolvedVelocity::eRead : (guide == PyroFieldGuide::eSpeed) ? PyroSolvedVelocity::eReadWithoutScalar
                                                                                                                                             : PyroSolvedVelocity::eSkip;

    return pyroFieldFromSolved(solved, voxelSize, velocityVoxelScale, scalar ? std::string(scalar) : std::string(), velocity, cancelled, error);
}

std::unique_ptr<SparseTileField>
pyroShapeGuideFieldFromSolved(const GeoDetail& solved,
                              double voxelSize,
                              double velocityVoxelScale,
                              PyroShapeGuide guide,
                              const PyroShapeSettings& shape,
                              const std::atomic<bool>* cancelled,
                              std::string* error)
{
    const PyroSolvedVelocity velocity = (guide == PyroShapeGuide::eHourglass) ? PyroSolvedVelocity::eRead : PyroSolvedVelocity::eSkip;

    return pyroFieldFromSolved(solved, voxelSize, velocityVoxelScale, shapeFieldsOf(guide, shape), velocity, cancelled, error);
}

NATRON_NAMESPACE_EXIT
