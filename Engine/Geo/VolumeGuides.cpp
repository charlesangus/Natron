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

#include "VolumeGuides.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "Engine/Geo/GeoOpenVDB.h"

#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoTopology.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr VolumeGuideColor kBoundsColor = { 1.f, 1.f, 1.f };
// Long tiles are walked voxel by voxel, so the abort is asked this often rather than per value.
constexpr std::size_t kAbortStride = 4096;

using GuideGridTypes = openvdb::TypeList<openvdb::FloatGrid,
                                         openvdb::DoubleGrid,
                                         openvdb::Int32Grid,
                                         openvdb::Int64Grid,
                                         openvdb::BoolGrid,
                                         openvdb::Vec3SGrid,
                                         openvdb::Vec3DGrid,
                                         openvdb::Vec3IGrid>;

// Points are indexed from 0 here and moved to the builder's offsets when appended.
struct GuideGeometry {
    std::vector<openvdb::Vec3d> points;
    std::vector<VolumeGuideColor> colors;
    std::vector<float> values;
    std::vector<std::int32_t> polygonCounts;
    std::vector<GeoOffset> polygonPoints;
    std::vector<std::int32_t> lineCounts;
    std::vector<GeoOffset> linePoints;
    float pscale = 0.f;
    std::string name;

    GeoOffset addPoint(const openvdb::Vec3d& p,
                       const VolumeGuideColor& color,
                       double value)
    {
        points.push_back(p);
        colors.push_back(color);
        values.push_back((float)value);

        return (GeoOffset)points.size() - 1;
    }
};

bool
isAborted(const GeoVDBAbortFunc& aborted)
{
    return aborted && aborted();
}

template <typename ValueT>
constexpr bool
isVector()
{
    return openvdb::VecTraits<ValueT>::IsVec;
}

template <typename ValueT>
openvdb::Vec3d
vectorOf(const ValueT& v)
{
    if constexpr (isVector<ValueT>() && (openvdb::VecTraits<ValueT>::Size == 3)) {
        return openvdb::Vec3d(double(v[0]), double(v[1]), double(v[2]));
    } else {
        return openvdb::Vec3d(0., 0., 0.);
    }
}

double
lengthOf(const openvdb::Vec3d& v)
{
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

// Signed for scalars, so a level set keeps its sign; the length for vectors.
template <typename ValueT>
double
valueOf(const ValueT& v)
{
    if constexpr (isVector<ValueT>()) {
        return lengthOf(vectorOf(v));
    } else {
        return double(v);
    }
}

double
smallestVoxel(const openvdb::GridBase& grid)
{
    const openvdb::Vec3d size = grid.voxelSize();

    return std::min({ size[0], size[1], size[2] });
}

void
addBounds(GuideGeometry& g,
          const openvdb::GridBase& grid)
{
    const openvdb::CoordBBox box = grid.evalActiveVoxelBoundingBox();
    if (box.empty()) {
        return;
    }
    const openvdb::Vec3d lo = box.min().asVec3d() - openvdb::Vec3d(0.5);
    const openvdb::Vec3d hi = box.max().asVec3d() + openvdb::Vec3d(0.5);
    GeoOffset corner[8];
    for (int i = 0; i < 8; ++i) {
        const openvdb::Vec3d index((i & 1) ? hi[0] : lo[0], (i & 2) ? hi[1] : lo[1], (i & 4) ? hi[2] : lo[2]);
        corner[i] = g.addPoint(grid.transform().indexToWorld(index), kBoundsColor, 0.);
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

// Where a value of the grid sits on the colour ramp.
struct RampMapper {
    const VolumeGuideSettings* settings = nullptr;
    bool levelSet = false;
    double background = 0.;

    double position(double value) const
    {
        return levelSet ? volumeGuideLevelSetPosition(value, background) : volumeGuideRampPosition(value, settings->range);
    }

    VolumeGuideColor color(double value) const
    {
        return volumeGuideColor(settings->colorRamp, position(value));
    }
};

template <typename GridT>
RampMapper
mapperOf(const GridT& grid,
         const VolumeGuideSettings& settings)
{
    RampMapper m;
    m.settings = &settings;
    if constexpr (std::is_floating_point_v<typename GridT::ValueType>) {
        if (grid.getGridClass() == openvdb::GRID_LEVEL_SET) {
            m.levelSet = true;
            m.background = double(grid.background());
        }
    }

    return m;
}

template <typename GridT>
bool
drawPlane(GuideGeometry& g,
          const GridT& grid,
          const VolumeGuideSettings& s,
          const GeoVDBAbortFunc& aborted)
{
    const openvdb::CoordBBox box = grid.evalActiveVoxelBoundingBox();
    if (box.empty()) {
        return true;
    }
    const int n = std::clamp((int)s.planeAxis, 0, 2);
    const int a = (n + 1) % 3;
    const int b = (n + 2) % 3;
    const double offset = std::clamp(std::isfinite(s.planeOffset) ? s.planeOffset : 0.5, 0., 1.);
    const int layer = box.min()[n] + (int)std::lround(offset * double(box.max()[n] - box.min()[n]));
    const RampMapper mapper = mapperOf(grid, s);
    const openvdb::math::Transform& xform = grid.transform();
    typename GridT::ConstAccessor acc = grid.getConstAccessor();
    const double du[] = { -0.5, 0.5, 0.5, -0.5 };
    const double dv[] = { -0.5, -0.5, 0.5, 0.5 };
    for (int j = box.min()[b]; j <= box.max()[b]; ++j) {
        if (isAborted(aborted)) {
            return false;
        }
        for (int i = box.min()[a]; i <= box.max()[a]; ++i) {
            openvdb::Coord c;
            c[n] = layer;
            c[a] = i;
            c[b] = j;
            const double value = valueOf(acc.getValue(c));
            if (!std::isfinite(value)) {
                continue;
            }
            const VolumeGuideColor color = mapper.color(value);
            g.polygonCounts.push_back(4);
            for (int k = 0; k < 4; ++k) {
                openvdb::Vec3d index;
                index[n] = layer;
                index[a] = i + du[k];
                index[b] = j + dv[k];
                g.polygonPoints.push_back(g.addPoint(xform.indexToWorld(index), color, value));
            }
        }
    }

    return true;
}

// Calls @p visit with every active voxel's coordinate and value, tiles walked voxel by voxel.
template <typename GridT, typename VisitT>
bool
forEachActiveVoxel(const GridT& grid,
                   const GeoVDBAbortFunc& aborted,
                   VisitT&& visit)
{
    std::size_t visited = 0;
    const auto step = [&]() {
        return ((++visited % kAbortStride) != 0) || !isAborted(aborted);
    };
    for (auto it = grid.cbeginValueOn(); it; ++it) {
        if (it.isVoxelValue()) {
            visit(it.getCoord(), *it);
            if (!step()) {
                return false;
            }
            continue;
        }
        const openvdb::CoordBBox tile = it.getBoundingBox();
        for (int z = tile.min()[2]; z <= tile.max()[2]; ++z) {
            for (int y = tile.min()[1]; y <= tile.max()[1]; ++y) {
                for (int x = tile.min()[0]; x <= tile.max()[0]; ++x) {
                    visit(openvdb::Coord(x, y, z), *it);
                    if (!step()) {
                        return false;
                    }
                }
            }
        }
    }

    return true;
}

template <typename GridT>
bool
drawPoints(GuideGeometry& g,
           const GridT& grid,
           const VolumeGuideSettings& s,
           const GeoVDBAbortFunc& aborted)
{
    const RampMapper mapper = mapperOf(grid, s);
    const openvdb::math::Transform& xform = grid.transform();
    g.pscale = (float)(0.5 * smallestVoxel(grid));

    return forEachActiveVoxel(grid, aborted, [&](const openvdb::Coord& c, const typename GridT::ValueType& v) {
        const double value = valueOf(v);
        if (std::isfinite(value)) {
            (void)g.addPoint(xform.indexToWorld(c.asVec3d()), mapper.color(value), value);
        }
    });
}

template <typename GridT>
bool
drawVectors(GuideGeometry& g,
            const GridT& grid,
            const VolumeGuideSettings& s,
            const GeoVDBAbortFunc& aborted)
{
    const openvdb::math::Transform& xform = grid.transform();
    const double voxel = smallestVoxel(grid);

    return forEachActiveVoxel(grid, aborted, [&](const openvdb::Coord& c, const typename GridT::ValueType& v) {
        const openvdb::Vec3d vector = vectorOf(v);
        const double length = lengthOf(vector);
        if (!std::isfinite(length) || !(length > 0.)) {
            return;
        }
        const double t = volumeGuideRampPosition(length, s.range);
        if (!(t > 0.)) {
            return;
        }
        const VolumeGuideColor color = volumeGuideColor(s.colorRamp, t);
        const openvdb::Vec3d from = xform.indexToWorld(c.asVec3d());
        const openvdb::Vec3d to = from + vector * (voxel * t / length);
        g.lineCounts.push_back(2);
        g.linePoints.push_back(g.addPoint(from, color, length));
        g.linePoints.push_back(g.addPoint(to, color, length));
    });
}

// False once @p aborted stops it.
bool
drawGuide(GuideGeometry& g,
          const openvdb::GridBase& grid,
          const VolumeGuideSettings& s,
          std::vector<std::string>* notes,
          const GeoVDBAbortFunc& aborted)
{
    if (s.mode == VolumeGuideMode::eBounds) {
        addBounds(g, grid);

        return !isAborted(aborted);
    }
    bool finished = true;
    bool scalarInVectorMode = false;
    const bool known = grid.apply<GuideGridTypes>([&](const auto& typed) {
        using GridT = std::decay_t<decltype(typed)>;
        switch (s.mode) {
        case VolumeGuideMode::ePlane:
            finished = drawPlane(g, typed, s, aborted);
            break;
        case VolumeGuideMode::ePoints:
            finished = drawPoints(g, typed, s, aborted);
            break;
        case VolumeGuideMode::eVectors:
            if constexpr (isVector<typename GridT::ValueType>()) {
                finished = drawVectors(g, typed, s, aborted);
            } else {
                scalarInVectorMode = true;
            }
            break;
        case VolumeGuideMode::eBounds:
            break;
        }
    });
    if (!notes) {
        return finished;
    }
    const std::string label = g.name.empty() ? std::string("A VDB with no name") : g.name;
    if (!known) {
        notes->push_back(label + " holds " + grid.valueType() + " values, which only Bounds can draw.");
    } else if (scalarInVectorMode && (grid.activeVoxelCount() > 0)) {
        notes->push_back(label + " holds scalar values; Vectors draws vector grids only.");
    }

    return finished;
}

void
appendGeometry(GeoDetailBuilder& builder,
               const std::vector<GuideGeometry>& guides)
{
    std::size_t total = 0;
    bool anyPScale = false;
    for (const GuideGeometry& g : guides) {
        total += g.points.size();
        anyPScale = anyPScale || (g.pscale > 0.f);
    }
    if (total == 0) {
        return;
    }
    GeoOffset first = builder.appendPoints((GeoIndex)total);

    GeoAttributeDesc cdDesc;
    cdDesc.name = "Cd";
    cdDesc.tupleSize = 3;
    cdDesc.typeInfo = eGeoTypeInfoColour;
    GeoAttributeDesc valueDesc;
    valueDesc.name = kVolumeGuideValueAttrib;
    GeoAttributeDesc gridDesc;
    gridDesc.name = kVolumeGuideGridAttrib;
    gridDesc.storage = eGeoStorageString;
    GeoAttributeDesc nameDesc;
    nameDesc.name = kGeoNameAttr;
    nameDesc.storage = eGeoStorageString;
    GeoAttributeDesc pscaleDesc;
    pscaleDesc.name = "pscale";
    (void)builder.addAttribute(eGeoAttribClassPoint, cdDesc);
    (void)builder.addAttribute(eGeoAttribClassPoint, valueDesc);
    (void)builder.addAttribute(eGeoAttribClassPoint, gridDesc);
    if (anyPScale) {
        (void)builder.addAttribute(eGeoAttribClassPoint, pscaleDesc);
    }

    for (const GuideGeometry& g : guides) {
        if (g.points.empty()) {
            continue;
        }
        for (std::size_t i = 0; i < g.points.size(); ++i) {
            builder.setPointPosition(first + (GeoOffset)i, g.points[i][0], g.points[i][1], g.points[i][2]);
        }
        GeoAttribute& cd = *builder.attributeForWriting(eGeoAttribClassPoint, cdDesc.name);
        GeoAttribute& value = *builder.attributeForWriting(eGeoAttribClassPoint, valueDesc.name);
        GeoAttribute& gridName = *builder.attributeForWriting(eGeoAttribClassPoint, gridDesc.name);
        GeoAttribute* pscale = anyPScale ? builder.attributeForWriting(eGeoAttribClassPoint, pscaleDesc.name) : nullptr;
        for (std::size_t i = 0; i < g.points.size(); ++i) {
            const std::size_t p = (std::size_t)(first + (GeoOffset)i);
            cd.setTuple<float>(p, std::span<const float>(g.colors[i].data(), 3));
            value.set<float>(p, g.values[i]);
            gridName.setString(p, g.name);
            if (pscale) {
                pscale->set<float>(p, g.pscale);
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
            const GeoOffset prim = builder.appendPrimitives(type, std::span<const std::int32_t>(counts), std::span<const GeoOffset>(points));
            GeoAttribute& name = builder.addAttribute(eGeoAttribClassPrimitive, nameDesc);
            for (std::size_t i = 0; i < counts.size(); ++i) {
                name.setString((std::size_t)(prim + (GeoOffset)i), g.name);
            }
        };
        appendPrims(eGeoPrimitivePolygon, g.polygonCounts, g.polygonPoints);
        appendPrims(eGeoPrimitivePolyline, g.lineCounts, g.linePoints);
        first += (GeoOffset)g.points.size();
    }
} // appendGeometry

} // anonymous namespace

const std::vector<VolumeGuideColor>&
volumeGuideDefaultRamp()
{
    static const std::vector<VolumeGuideColor> ramp = {
        { 0.f, 0.f, 1.f },
        { 0.f, 1.f, 1.f },
        { 0.f, 1.f, 0.f },
        { 1.f, 1.f, 0.f },
        { 1.f, 0.f, 0.f },
    };

    return ramp;
}

VolumeGuideColor
volumeGuideColor(const std::vector<VolumeGuideColor>& ramp,
                 double t)
{
    const std::vector<VolumeGuideColor>& stops = ramp.empty() ? volumeGuideDefaultRamp() : ramp;
    if (stops.size() == 1) {
        return stops.front();
    }
    const int last = (int)stops.size() - 1;
    const double x = std::clamp(std::isfinite(t) ? t : 0., 0., 1.) * (double)last;
    const int i = std::min(last - 1, (int)std::floor(x));
    const float f = (float)(x - (double)i);
    VolumeGuideColor c;
    for (int k = 0; k < 3; ++k) {
        c[k] = stops[i][k] + (stops[i + 1][k] - stops[i][k]) * f;
    }

    return c;
}

double
volumeGuideRampPosition(double value,
                        const std::array<double, 2>& range)
{
    if (range[1] <= range[0]) {
        return (value >= range[0]) ? 1. : 0.;
    }

    return std::clamp((value - range[0]) / (range[1] - range[0]), 0., 1.);
}

double
volumeGuideLevelSetPosition(double value,
                            double background)
{
    if (!(background > 0.)) {
        return (value < 0.) ? 0. : ((value > 0.) ? 1. : 0.5);
    }

    return 0.5 + 0.5 * std::clamp(value / background, -1., 1.);
}

int
volumeAppendGuides(GeoDetailBuilder& builder,
                   std::span<const VolumeGuideGrid> grids,
                   const VolumeGuideSettings& settings,
                   std::vector<std::string>* notes,
                   const GeoVDBAbortFunc& aborted)
{
    std::vector<GuideGeometry> guides;
    std::vector<std::string> found;
    bool placed = false;
    double nextX = 0.;
    for (const VolumeGuideGrid& entry : grids) {
        if (!entry.grid) {
            continue;
        }
        GuideGeometry g;
        g.name = entry.name;
        if (!drawGuide(g, *entry.grid, settings, notes ? &found : nullptr, aborted) || isAborted(aborted)) {
            return 0;
        }
        if (g.points.empty()) {
            continue;
        }
        openvdb::Vec3d lo(std::numeric_limits<double>::max());
        openvdb::Vec3d hi(std::numeric_limits<double>::lowest());
        for (const openvdb::Vec3d& p : g.points) {
            for (int a = 0; a < 3; ++a) {
                lo[a] = std::min(lo[a], p[a]);
                hi[a] = std::max(hi[a], p[a]);
            }
        }
        double shift = 0.;
        if (placed) {
            shift = nextX - lo[0];
            for (openvdb::Vec3d& p : g.points) {
                p[0] += shift;
            }
        }
        const double extent = std::max({ hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2] });
        const double gap = std::max(0.25 * extent, smallestVoxel(*entry.grid));
        nextX = hi[0] + shift + gap;
        placed = true;
        guides.push_back(std::move(g));
    }
    appendGeometry(builder, guides);
    if (notes) {
        notes->insert(notes->end(), found.begin(), found.end());
    }

    return (int)guides.size();
}

std::vector<VolumeGuideGrid>
volumeGuideGridsOf(const GeoDetail& detail,
                   const std::string& pattern)
{
    std::vector<VolumeGuideGrid> grids;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) != eGeoPrimitiveVDB) {
            return;
        }
        const std::string_view name = geoVDBName(detail, prim);
        if (geoNameMatchesPattern(pattern, name)) {
            grids.push_back(VolumeGuideGrid { geoVDBGrid(detail, prim), std::string(name) });
        }
    });

    return grids;
}

NATRON_NAMESPACE_EXIT
