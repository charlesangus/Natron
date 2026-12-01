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

#include "GeoDisplay.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <QPointF>
#include <QString>

#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoSdfFileFormat.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {

const char* const kRootName = "NatronGeometryDisplay";
const char* const kHighlightPointsName = "HighlightPoints";
const char* const kHighlightEdgesName = "HighlightEdges";
const char* const kPackedBoundsName = "PackedBounds";
const char* const kSelectedPointsName = "SelectedPoints";
const char* const kSelectedPrimitivesName = "SelectedPrimitives";
// The prim of a marker guide holding the selected components' share, when their settings differ.
const char* const kSelectedSuffix = "Selected";
const GfVec3f kSelectionColour(1.f, 0.8f, 0.1f);

// The layer's content changes in place, so one hash stands for it whatever it holds.
const U64 kGuideLayerHash = 0x4e47656f44697370ULL;

const int kMaxLabelsPerPaint = 1000;
// The most anchors a paint projects, whatever is in view: the cells culled first leave only those
// near the view to scan, but a view inside a dense cloud still has its cost bounded.
const std::size_t kMaxLabelsScanned = 500000;
// Per axis, at most; the cells' own culling stays a few thousand corner projections a paint.
const int kMaxLabelGridDivisions = 16;
// About this many anchors a cell before the grid divides further.
const std::size_t kLabelsPerCell = 256;

// How far towards its primitive's centre a vertex marker or label is moved, so that the vertices
// sharing a point stand apart and each can be picked.
const double kVertexInset = 0.15;

// The guides drawn from the viewed details' own data, one per marker.
enum MarkerGuideEnum {
    eGuidePointMarkers = 0,
    eGuideNormals,
    eGuideVertexMarkers,
    eGuidePrimitiveNormals,
    eGuideHulls,
    eGuideBackfaces,
    eGuideCount
};

enum GuideShapeEnum {
    eGuideShapePoints,
    // Lines of two points each.
    eGuideShapeSegments,
    // Lines of as many points as each count says.
    eGuideShapeCurves,
    // Faces of as many points as each count says, each point its own.
    eGuideShapeMesh,
};

struct MarkerGuideInfo {
    const char* name;
    ViewerMarkerEnum marker;
    GuideShapeEnum shape;
    float colour[3];
};

const MarkerGuideInfo kMarkerGuides[eGuideCount] = {
    { "PointMarkers", eViewerMarkerPointMarkers, eGuideShapePoints, { 0.95f, 0.8f, 0.2f } },
    { "Normals", eViewerMarkerPointNormals, eGuideShapeSegments, { 0.25f, 0.6f, 1.f } },
    { "VertexMarkers", eViewerMarkerVertexMarkers, eGuideShapePoints, { 0.75f, 0.55f, 1.f } },
    { "PrimitiveNormals", eViewerMarkerPrimitiveNormals, eGuideShapeSegments, { 0.3f, 0.9f, 0.8f } },
    { "Hulls", eViewerMarkerHulls, eGuideShapeCurves, { 0.85f, 0.85f, 0.9f } },
    { "BackfaceTint", eViewerMarkerTintBackfaces, eGuideShapeMesh, { 0.85f, 0.3f, 0.55f } },
};

// The label kinds, in the order a paint spends its budget on them.
enum LabelKindEnum {
    eLabelPrimitiveNumbers = 0,
    eLabelPointNumbers,
    eLabelVertexNumbers,
    eLabelPointUVs,
    eLabelPointPositions,
    eLabelCount
};

struct LabelKindInfo {
    ViewerMarkerEnum marker;
    int colour[3];
};

const LabelKindInfo kLabelKinds[eLabelCount] = {
    { eViewerMarkerPrimitiveNumbers, { 240, 210, 90 } },
    { eViewerMarkerPointNumbers, { 120, 220, 240 } },
    { eViewerMarkerVertexNumbers, { 200, 165, 255 } },
    { eViewerMarkerPointUVs, { 140, 235, 140 } },
    { eViewerMarkerPointPositions, { 225, 225, 225 } },
};

// The guides and labels of the components not selected, then of those selected.
const int kBucketCount = 2;

bool
isGuideMarker(ViewerMarkerEnum marker)
{
    for (const MarkerGuideInfo& guide : kMarkerGuides) {
        if (guide.marker == marker) {
            return true;
        }
    }

    return false;
}

const ViewerMarkerSettings&
bucketSettings(const ViewerMarkerOptions& markers,
               int bucket)
{
    return markers.resolved(bucket ? eViewerMarkerCategorySelected : eViewerMarkerCategoryDisplayed);
}

// Whether a marker turned on in a category that has geometry is drawn near the pointer only.
bool
usesNearPointer(const ViewerMarkerOptions& markers,
                bool labels)
{
    for (int bucket = 0; bucket < kBucketCount; ++bucket) {
        const ViewerMarkerSettings& settings = bucketSettings(markers, bucket);
        for (int m = 0; m < eViewerMarkerCount; ++m) {
            if (settings.shown[m] && (settings.visibility[m] == eViewerMarkerVisibilityNearPointer) && (labels || isGuideMarker(ViewerMarkerEnum(m)))) {
                return true;
            }
        }
    }

    return false;
}

struct LabelAnchor {
    float position[3];
    GeoIndex number;
    // The uv or position a coordinate label writes.
    float value[3];
};

// The anchors of a kind bucketed by a coarse grid over them, each cell's anchors contiguous, with
// the cell's tight bounds, so a paint skips the cells out of view instead of projecting them all.
struct LabelCell {
    float min[3];
    float max[3];
    std::size_t begin = 0;
    std::size_t end = 0;
};

struct LabelSet {
    std::vector<LabelAnchor> anchors;
    std::vector<LabelCell> cells;

    bool empty() const
    {
        return anchors.empty();
    }
};

typedef std::array<std::array<LabelSet, kBucketCount>, eLabelCount> LabelSets;

struct GuideBuffer {
    VtVec3fArray points;
    // Per curve or face, its point count; none for points and segments.
    VtIntArray counts;

    int elementCount(GuideShapeEnum shape) const
    {
        switch (shape) {
        case eGuideShapePoints:
            return int(points.size());
        case eGuideShapeSegments:
            return int(points.size() / 2);
        default:
            return int(counts.size());
        }
    }
};

typedef std::array<std::array<GuideBuffer, kBucketCount>, eGuideCount> MarkerGuides;

// The guides of the highlighted group, packed primitives and picked components.
struct ExtraGuides {
    VtVec3fArray highlightPoints;
    VtVec3fArray highlightEdges;
    VtVec3fArray packedBounds;
    VtVec3fArray selectedPoints;
    VtVec3fArray selectedPrimitives;
};

GfVec3f
toVec(const std::array<double, 3>& p)
{
    return GfVec3f(float(p[0]), float(p[1]), float(p[2]));
}

void
addSegment(VtVec3fArray* lines,
           const GfVec3f& a,
           const GfVec3f& b)
{
    lines->push_back(a);
    lines->push_back(b);
}

void
addBox(VtVec3fArray* lines,
       const GeoBounds& b)
{
    const auto corner = [&b](int i) {
        return GfVec3f(float((i & 1) ? b.max[0] : b.min[0]), float((i & 2) ? b.max[1] : b.min[1]), float((i & 4) ? b.max[2] : b.min[2]));
    };
    for (int i = 0; i < 8; ++i) {
        for (int axis = 1; axis < 8; axis <<= 1) {
            if (!(i & axis)) {
                addSegment(lines, corner(i), corner(i | axis));
            }
        }
    }
}

double
readComponent(const GeoAttribute& attribute,
              GeoOffset offset,
              int component)
{
    return (attribute.storage() == eGeoStorageFloat64) ? attribute.get<double>(std::size_t(offset), component)
                                                       : double(attribute.get<float>(std::size_t(offset), component));
}

bool
isFloatTuple(const GeoAttribute* attribute,
             int minSize)
{
    return attribute && (attribute->tupleSize() >= minSize) && ((attribute->storage() == eGeoStorageFloat32) || (attribute->storage() == eGeoStorageFloat64));
}

bool
hasPackedUSD(const GeoDetail& detail)
{
    return detail.findAttribute(eGeoAttribClassPrimitive, kGeoPackedUSDPathAttr) != nullptr;
}

std::array<double, 3>
primitiveCentre(const GeoDetail& detail,
                const GeoVertexRange& vertices)
{
    std::array<double, 3> sum { 0., 0., 0. };
    for (GeoOffset i = 0; i < vertices.count; ++i) {
        const std::array<double, 3> p = detail.pointPosition(detail.vertexPoint(vertices.start + i));
        sum[0] += p[0];
        sum[1] += p[1];
        sum[2] += p[2];
    }
    const double n = double(std::max<GeoOffset>(vertices.count, 1));

    return { sum[0] / n, sum[1] / n, sum[2] / n };
}

// The unit normal of a polygon by Newell's method, which a non-planar polygon still has; false
// for a degenerate one.
bool
polygonNormal(const GeoDetail& detail,
              const GeoVertexRange& vertices,
              std::array<double, 3>* normal)
{
    std::array<double, 3> n { 0., 0., 0. };
    for (GeoOffset i = 0; i < vertices.count; ++i) {
        const std::array<double, 3> a = detail.pointPosition(detail.vertexPoint(vertices.start + i));
        const std::array<double, 3> b = detail.pointPosition(detail.vertexPoint(vertices.start + ((i + 1) % vertices.count)));
        n[0] += (a[1] - b[1]) * (a[2] + b[2]);
        n[1] += (a[2] - b[2]) * (a[0] + b[0]);
        n[2] += (a[0] - b[0]) * (a[1] + b[1]);
    }
    const double length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(length > 0.) || !std::isfinite(length)) {
        return false;
    }
    *normal = { n[0] / length, n[1] / length, n[2] / length };

    return true;
}

std::array<double, 3>
inset(const std::array<double, 3>& p,
      const std::array<double, 3>& centre)
{
    return { p[0] + (centre[0] - p[0]) * kVertexInset, p[1] + (centre[1] - p[1]) * kVertexInset, p[2] + (centre[2] - p[2]) * kVertexInset };
}

/**
 * @brief Which of the viewed details' components a marker is drawn on: the category each takes
 * its settings from, its visibility mode, and the pointer those near it are measured against.
 * The selection is by number in the one detail viewed, so it is empty while several are.
 **/
struct MarkerContext {
    const ViewerMarkerSettings* settings[kBucketCount] = { nullptr, nullptr };
    // The selected components get guide prims of their own.
    bool split = false;
    std::vector<GeoIndex> selectedPoints;
    std::vector<GeoIndex> selectedPrimitives;
    bool pointer = false;
    double pointerX = 0.;
    double pointerY = 0.;
    double view[16] = {};
    int width = 0;
    int height = 0;
    // How far behind a face its back face tint is drawn.
    double backfaceOffset = 0.;

    bool pointSelected(GeoIndex index) const
    {
        return std::binary_search(selectedPoints.begin(), selectedPoints.end(), index);
    }

    bool primitiveSelected(GeoIndex index) const
    {
        return std::binary_search(selectedPrimitives.begin(), selectedPrimitives.end(), index);
    }

    const ViewerMarkerSettings& settingsOf(bool selected) const
    {
        return *settings[selected ? 1 : 0];
    }

    int guideBucket(bool selected) const
    {
        return (split && selected) ? 1 : 0;
    }

    bool nearPointer(const std::array<double, 3>& p) const
    {
        if (!pointer || (width <= 0) || (height <= 0)) {
            return false;
        }
        double clip[4];
        for (int j = 0; j < 4; ++j) {
            clip[j] = p[0] * view[j] + p[1] * view[4 + j] + p[2] * view[8 + j] + view[12 + j];
        }
        if (clip[3] <= 0.) {
            return false;
        }
        const double dx = (clip[0] / clip[3] + 1.) * 0.5 * width - pointerX;
        const double dy = (1. - clip[1] / clip[3]) * 0.5 * height - pointerY;

        return dx * dx + dy * dy <= kViewerMarkerNearPointerRadius * kViewerMarkerNearPointerRadius;
    }

    // Whether marker's guide is drawn on a component at p.
    bool drawn(ViewerMarkerEnum marker,
               bool selected,
               const std::array<double, 3>& p) const
    {
        const ViewerMarkerSettings& s = settingsOf(selected);
        if (!s.shown[marker]) {
            return false;
        }
        switch (s.visibility[marker]) {
        case eViewerMarkerVisibilitySelectedOnly:
            return selected;
        case eViewerMarkerVisibilityNearPointer:
            return nearPointer(p);
        default:
            return true;
        }
    }

    // Whether a component gets marker's label; those near the pointer are told apart at paint.
    bool labelled(ViewerMarkerEnum marker,
                  bool selected) const
    {
        const ViewerMarkerSettings& s = settingsOf(selected);

        return s.shown[marker] && ((s.visibility[marker] != eViewerMarkerVisibilitySelectedOnly) || selected);
    }
};

/**
 * @brief Adds to @p guides the marker guides of @p detail that @p owed asks for. Picking points
 * marks every point, in number order, which the point picks rely on.
 **/
void
collectMarkerGuides(const GeoDetail& detail,
                    const MarkerContext& ctx,
                    const std::array<bool, eGuideCount>& owed,
                    bool markAllPoints,
                    MarkerGuides* guides)
{
    const GeoIndexMap& points = detail.pointMap();
    const GeoIndexMap& primitives = detail.primitiveMap();
    if (owed[eGuidePointMarkers]) {
        points.forEachLive([&](GeoIndex index, GeoOffset offset) {
            const std::array<double, 3> p = detail.pointPosition(offset);
            if (markAllPoints) {
                (*guides)[eGuidePointMarkers][0].points.push_back(toVec(p));

                return;
            }
            const bool selected = ctx.pointSelected(index);
            if (ctx.drawn(eViewerMarkerPointMarkers, selected, p)) {
                (*guides)[eGuidePointMarkers][ctx.guideBucket(selected)].points.push_back(toVec(p));
            }
        });
    }
    if (owed[eGuideNormals]) {
        const auto addNormal = [&](const GeoAttribute& n,
                                   GeoOffset element,
                                   GeoOffset point,
                                   bool selected) {
            const std::array<double, 3> p = detail.pointPosition(point);
            if (!ctx.drawn(eViewerMarkerPointNormals, selected, p)) {
                return;
            }
            const double scale = ctx.settingsOf(selected).normalScale;
            const std::array<double, 3> tip { p[0] + readComponent(n, element, 0) * scale,
                                              p[1] + readComponent(n, element, 1) * scale,
                                              p[2] + readComponent(n, element, 2) * scale };
            addSegment(&(*guides)[eGuideNormals][ctx.guideBucket(selected)].points, toVec(p), toVec(tip));
        };
        const GeoAttribute* pointN = detail.findAttribute(eGeoAttribClassPoint, "N");
        const GeoAttribute* vertexN = detail.findAttribute(eGeoAttribClassVertex, "N");
        if (isFloatTuple(pointN, 3)) {
            points.forEachLive([&](GeoIndex index, GeoOffset offset) { addNormal(*pointN, offset, offset, ctx.pointSelected(index)); });
        } else if (isFloatTuple(vertexN, 3)) {
            // Each corner's normal from its point, so a hard edge shows one line per face.
            primitives.forEachLive([&](GeoIndex index, GeoOffset primitive) {
                const bool primitiveSelected = ctx.primitiveSelected(index);
                const GeoVertexRange vertices = detail.primitiveVertices(primitive);
                for (GeoOffset i = 0; i < vertices.count; ++i) {
                    const GeoOffset point = detail.vertexPoint(vertices.start + i);
                    addNormal(*vertexN, vertices.start + i, point, primitiveSelected || ctx.pointSelected(points.indexFromOffset(point)));
                }
            });
        }
    }
    if (!owed[eGuideVertexMarkers] && !owed[eGuidePrimitiveNormals] && !owed[eGuideHulls] && !owed[eGuideBackfaces]) {
        return;
    }
    const GeoAttribute* primitiveN = detail.findAttribute(eGeoAttribClassPrimitive, "N");
    if (!isFloatTuple(primitiveN, 3)) {
        primitiveN = nullptr;
    }
    primitives.forEachLive([&](GeoIndex index, GeoOffset primitive) {
        const GeoPrimitiveTypeEnum type = detail.primitiveType(primitive);
        const GeoVertexRange vertices = detail.primitiveVertices(primitive);
        if (geoPrimitiveIsPacked(type) || (vertices.count <= 0)) {
            return;
        }
        const bool selected = ctx.primitiveSelected(index);
        const std::array<double, 3> centre = primitiveCentre(detail, vertices);
        const bool polygon = (type == eGeoPrimitivePolygon) && (vertices.count >= 3);
        if (owed[eGuideVertexMarkers]) {
            for (GeoOffset i = 0; i < vertices.count; ++i) {
                const GeoOffset point = detail.vertexPoint(vertices.start + i);
                const bool vertexSelected = selected || ctx.pointSelected(points.indexFromOffset(point));
                const std::array<double, 3> at = inset(detail.pointPosition(point), centre);
                if (ctx.drawn(eViewerMarkerVertexMarkers, vertexSelected, at)) {
                    (*guides)[eGuideVertexMarkers][ctx.guideBucket(vertexSelected)].points.push_back(toVec(at));
                }
            }
        }
        std::array<double, 3> normal { 0., 0., 0. };
        const bool hasNormal = polygon && polygonNormal(detail, vertices, &normal);
        if (owed[eGuidePrimitiveNormals] && ctx.drawn(eViewerMarkerPrimitiveNormals, selected, centre)) {
            std::array<double, 3> n = normal;
            bool usable = hasNormal;
            if (primitiveN) {
                n = { readComponent(*primitiveN, primitive, 0), readComponent(*primitiveN, primitive, 1), readComponent(*primitiveN, primitive, 2) };
                usable = true;
            }
            if (usable) {
                const double scale = ctx.settingsOf(selected).normalScale;
                const std::array<double, 3> tip { centre[0] + n[0] * scale, centre[1] + n[1] * scale, centre[2] + n[2] * scale };
                addSegment(&(*guides)[eGuidePrimitiveNormals][ctx.guideBucket(selected)].points, toVec(centre), toVec(tip));
            }
        }
        const bool line = (type == eGeoPrimitivePolyline) && (vertices.count >= 2);
        if (owed[eGuideHulls] && (polygon || line) && ctx.drawn(eViewerMarkerHulls, selected, centre)) {
            GuideBuffer& hull = (*guides)[eGuideHulls][ctx.guideBucket(selected)];
            for (GeoOffset i = 0; i < vertices.count; ++i) {
                hull.points.push_back(toVec(detail.pointPosition(detail.vertexPoint(vertices.start + i))));
            }
            if (polygon) {
                hull.points.push_back(toVec(detail.pointPosition(detail.vertexPoint(vertices.start))));
            }
            hull.counts.push_back(int(vertices.count + (polygon ? 1 : 0)));
        }
        // The face again, wound the other way and set back behind it, so it shows only from behind.
        if (owed[eGuideBackfaces] && hasNormal && ctx.drawn(eViewerMarkerTintBackfaces, selected, centre)) {
            GuideBuffer& tint = (*guides)[eGuideBackfaces][ctx.guideBucket(selected)];
            const double d = ctx.backfaceOffset;
            for (GeoOffset i = vertices.count - 1; i >= 0; --i) {
                const std::array<double, 3> p = detail.pointPosition(detail.vertexPoint(vertices.start + i));
                tint.points.push_back(toVec({ p[0] - normal[0] * d, p[1] - normal[1] * d, p[2] - normal[2] * d }));
            }
            tint.counts.push_back(int(vertices.count));
        }
    });
} // collectMarkerGuides

void
collectExtraGuides(const GeoDetail& detail,
                   const GeoDisplayOptions& options,
                   bool highlight,
                   bool packed,
                   ExtraGuides* guides)
{
    const GeoIndexMap& points = detail.pointMap();
    const GeoIndexMap& primitives = detail.primitiveMap();
    if (highlight && !options.highlightGroup.empty()) {
        if (const GeoElementGroup* group = detail.findGroup(eGeoAttribClassPoint, options.highlightGroup)) {
            points.forEachLive([&](GeoIndex, GeoOffset offset) {
                if (group->contains(offset)) {
                    guides->highlightPoints.push_back(toVec(detail.pointPosition(offset)));
                }
            });
        } else if (const GeoElementGroup* group = detail.findGroup(eGeoAttribClassPrimitive, options.highlightGroup)) {
            primitives.forEachLive([&](GeoIndex, GeoOffset primitive) {
                if (!group->contains(primitive)) {
                    return;
                }
                const GeoPrimitiveTypeEnum type = detail.primitiveType(primitive);
                if (geoPrimitiveIsPacked(type)) {
                    addBox(&guides->highlightEdges, geoPackedWorldBounds(detail, primitive));

                    return;
                }
                const GeoVertexRange vertices = detail.primitiveVertices(primitive);
                const GeoOffset edges = (type == eGeoPrimitivePolygon) ? vertices.count : vertices.count - 1;
                for (GeoOffset i = 0; i < edges; ++i) {
                    const GeoOffset a = detail.vertexPoint(vertices.start + i);
                    const GeoOffset b = detail.vertexPoint(vertices.start + ((i + 1) % vertices.count));
                    addSegment(&guides->highlightEdges, toVec(detail.pointPosition(a)), toVec(detail.pointPosition(b)));
                }
            });
        }
    }
    // A packed USD primitive's source is not in the viewer's stage, so its bounds stand in for it.
    // Every one carries its source path, so a detail without that attribute has none to scan for.
    if (packed && hasPackedUSD(detail)) {
        primitives.forEachLive([&](GeoIndex, GeoOffset primitive) {
            if (detail.primitiveType(primitive) == eGeoPrimitivePackedUSD) {
                addBox(&guides->packedBounds, geoPackedWorldBounds(detail, primitive));
            }
        });
    }
}

LabelSet
bucketLabels(std::vector<LabelAnchor> anchors)
{
    LabelSet set;
    anchors.erase(std::remove_if(anchors.begin(), anchors.end(), [](const LabelAnchor& a) {
                      return !std::isfinite(a.position[0]) || !std::isfinite(a.position[1]) || !std::isfinite(a.position[2]);
                  }),
                  anchors.end());
    if (anchors.empty()) {
        return set;
    }
    float lo[3], hi[3];
    for (int axis = 0; axis < 3; ++axis) {
        lo[axis] = hi[axis] = anchors.front().position[axis];
    }
    for (const LabelAnchor& a : anchors) {
        for (int axis = 0; axis < 3; ++axis) {
            lo[axis] = std::min(lo[axis], a.position[axis]);
            hi[axis] = std::max(hi[axis], a.position[axis]);
        }
    }
    const double wanted = std::cbrt(double(anchors.size()) / double(kLabelsPerCell));
    const int divisions = std::clamp(int(std::ceil(wanted)), 1, kMaxLabelGridDivisions);
    const auto cellOf = [&](const LabelAnchor& a) {
        std::size_t cell = 0;
        for (int axis = 2; axis >= 0; --axis) {
            const float extent = hi[axis] - lo[axis];
            const int i = (extent > 0.f) ? std::min(divisions - 1, int((a.position[axis] - lo[axis]) / extent * float(divisions))) : 0;
            cell = cell * std::size_t(divisions) + std::size_t(std::max(0, i));
        }

        return cell;
    };
    const std::size_t cellCount = std::size_t(divisions) * std::size_t(divisions) * std::size_t(divisions);
    std::vector<std::size_t> starts(cellCount + 1, 0);
    for (const LabelAnchor& a : anchors) {
        ++starts[cellOf(a) + 1];
    }
    for (std::size_t cell = 0; cell < cellCount; ++cell) {
        starts[cell + 1] += starts[cell];
    }
    set.anchors.resize(anchors.size());
    std::vector<std::size_t> next(starts.begin(), starts.end() - 1);
    for (const LabelAnchor& a : anchors) {
        set.anchors[next[cellOf(a)]++] = a;
    }
    for (std::size_t cell = 0; cell < cellCount; ++cell) {
        if (starts[cell] == starts[cell + 1]) {
            continue;
        }
        LabelCell c;
        c.begin = starts[cell];
        c.end = starts[cell + 1];
        for (int axis = 0; axis < 3; ++axis) {
            c.min[axis] = c.max[axis] = set.anchors[c.begin].position[axis];
        }
        for (std::size_t i = c.begin; i < c.end; ++i) {
            for (int axis = 0; axis < 3; ++axis) {
                c.min[axis] = std::min(c.min[axis], set.anchors[i].position[axis]);
                c.max[axis] = std::max(c.max[axis], set.anchors[i].position[axis]);
            }
        }
        set.cells.push_back(c);
    }

    return set;
}

// Whether any of the cell's box may land in view: false only when all eight corners are outside
// one clip plane.
bool
cellInView(const LabelCell& cell,
           const double m[16])
{
    int outside = 0x3f;
    for (int corner = 0; (corner < 8) && outside; ++corner) {
        const double p[3] = { (corner & 1) ? cell.max[0] : cell.min[0], (corner & 2) ? cell.max[1] : cell.min[1], (corner & 4) ? cell.max[2] : cell.min[2] };
        double clip[4];
        for (int j = 0; j < 4; ++j) {
            clip[j] = p[0] * m[j] + p[1] * m[4 + j] + p[2] * m[8 + j] + m[12 + j];
        }
        int code = 0;
        for (int axis = 0; axis < 3; ++axis) {
            if (clip[axis] < -clip[3]) {
                code |= 1 << (2 * axis);
            }
            if (clip[axis] > clip[3]) {
                code |= 2 << (2 * axis);
            }
        }
        outside &= code;
    }

    return outside == 0;
}

SdfPrimSpecHandle
ensurePrim(const SdfLayerHandle& layer,
           const SdfPrimSpecHandle& parent,
           const char* name,
           const char* typeName)
{
    const SdfPath path = parent->GetPath().AppendChild(TfToken(name));
    SdfPrimSpecHandle prim = layer->GetPrimAtPath(path);
    if (!prim) {
        prim = SdfPrimSpec::New(parent, name, SdfSpecifierDef, typeName);
    }

    return prim;
}

void
setAttribute(const SdfPrimSpecHandle& prim,
             const char* name,
             const SdfValueTypeName& type,
             const VtValue& value,
             SdfVariability variability = SdfVariabilityVarying,
             bool constantInterpolation = false)
{
    const SdfLayerHandle layer = prim->GetLayer();
    SdfAttributeSpecHandle attribute = layer->GetAttributeAtPath(prim->GetPath().AppendProperty(TfToken(name)));
    if (!attribute) {
        attribute = SdfAttributeSpec::New(prim, name, type, variability);
        if (!attribute) {
            return;
        }
        if (constantInterpolation) {
            attribute->SetInfo(TfToken("interpolation"), VtValue(TfToken("constant")));
        }
    }
    // An unchanged value is left alone, so it notifies nothing.
    if (attribute->GetDefaultValue() != value) {
        attribute->SetDefaultValue(value);
    }
}

void
removeGuide(const SdfPrimSpecHandle& root,
            const char* name)
{
    const SdfPrimSpecHandle prim = root->GetLayer()->GetPrimAtPath(root->GetPath().AppendChild(TfToken(name)));
    if (prim) {
        root->RemoveNameChild(prim);
    }
}

LabelAnchor
makeAnchor(const std::array<double, 3>& p,
           GeoIndex number,
           double v0 = 0.,
           double v1 = 0.,
           double v2 = 0.)
{
    LabelAnchor a;
    a.position[0] = float(p[0]);
    a.position[1] = float(p[1]);
    a.position[2] = float(p[2]);
    a.number = number;
    a.value[0] = float(v0);
    a.value[1] = float(v1);
    a.value[2] = float(v2);

    return a;
}

typedef std::array<std::array<std::vector<LabelAnchor>, kBucketCount>, eLabelCount> LabelAnchors;

// Adds to @p anchors the labels of @p detail that @p owed asks for, each in its category's bucket.
void
collectLabels(const GeoDetail& detail,
              const MarkerContext& ctx,
              const std::array<bool, eLabelCount>& owed,
              LabelAnchors* anchors)
{
    const GeoIndexMap& points = detail.pointMap();
    const GeoAttribute* pointUV = detail.findAttribute(eGeoAttribClassPoint, "uv");
    if (!isFloatTuple(pointUV, 2)) {
        pointUV = nullptr;
    }
    const bool pointKinds = owed[eLabelPointNumbers] || owed[eLabelPointPositions] || (owed[eLabelPointUVs] && pointUV);
    if (pointKinds) {
        points.forEachLive([&](GeoIndex index, GeoOffset offset) {
            const bool selected = ctx.pointSelected(index);
            const int bucket = selected ? 1 : 0;
            const std::array<double, 3> p = detail.pointPosition(offset);
            if (owed[eLabelPointNumbers] && ctx.labelled(eViewerMarkerPointNumbers, selected)) {
                (*anchors)[eLabelPointNumbers][bucket].push_back(makeAnchor(p, index));
            }
            if (owed[eLabelPointPositions] && ctx.labelled(eViewerMarkerPointPositions, selected)) {
                (*anchors)[eLabelPointPositions][bucket].push_back(makeAnchor(p, index, p[0], p[1], p[2]));
            }
            if (owed[eLabelPointUVs] && pointUV && ctx.labelled(eViewerMarkerPointUVs, selected)) {
                (*anchors)[eLabelPointUVs][bucket].push_back(makeAnchor(p, index, readComponent(*pointUV, offset, 0), readComponent(*pointUV, offset, 1)));
            }
        });
    }
    // Without a point uv, each corner's own uv is written where its vertex marker sits.
    const GeoAttribute* vertexUV = pointUV ? nullptr : detail.findAttribute(eGeoAttribClassVertex, "uv");
    if (!isFloatTuple(vertexUV, 2)) {
        vertexUV = nullptr;
    }
    const bool vertexUVs = owed[eLabelPointUVs] && vertexUV;
    if (!owed[eLabelPrimitiveNumbers] && !owed[eLabelVertexNumbers] && !vertexUVs) {
        return;
    }
    detail.primitiveMap().forEachLive([&](GeoIndex index, GeoOffset primitive) {
        const GeoVertexRange vertices = detail.primitiveVertices(primitive);
        if (vertices.count <= 0) {
            return;
        }
        const bool selected = ctx.primitiveSelected(index);
        const std::array<double, 3> centre = primitiveCentre(detail, vertices);
        if (owed[eLabelPrimitiveNumbers] && ctx.labelled(eViewerMarkerPrimitiveNumbers, selected)) {
            (*anchors)[eLabelPrimitiveNumbers][selected ? 1 : 0].push_back(makeAnchor(centre, index));
        }
        if ((!owed[eLabelVertexNumbers] && !vertexUVs) || geoPrimitiveIsPacked(detail.primitiveType(primitive))) {
            return;
        }
        for (GeoOffset i = 0; i < vertices.count; ++i) {
            const GeoOffset vertex = vertices.start + i;
            const GeoOffset point = detail.vertexPoint(vertex);
            const bool vertexSelected = selected || ctx.pointSelected(points.indexFromOffset(point));
            const int bucket = vertexSelected ? 1 : 0;
            const std::array<double, 3> at = inset(detail.pointPosition(point), centre);
            if (owed[eLabelVertexNumbers] && ctx.labelled(eViewerMarkerVertexNumbers, vertexSelected)) {
                (*anchors)[eLabelVertexNumbers][bucket].push_back(makeAnchor(at, GeoIndex(i)));
            }
            if (vertexUVs && ctx.labelled(eViewerMarkerPointUVs, vertexSelected)) {
                (*anchors)[eLabelPointUVs][bucket].push_back(makeAnchor(at, GeoIndex(i), readComponent(*vertexUV, vertex, 0), readComponent(*vertexUV, vertex, 1)));
            }
        }
    });
} // collectLabels

QString
labelText(LabelKindEnum kind,
          const LabelAnchor& anchor)
{
    switch (kind) {
    case eLabelPointUVs:
        return QString::fromUtf8("%1, %2").arg(anchor.value[0], 0, 'f', 3).arg(anchor.value[1], 0, 'f', 3);
    case eLabelPointPositions:
        return QString::fromUtf8("%1, %2, %3").arg(anchor.value[0], 0, 'f', 3).arg(anchor.value[1], 0, 'f', 3).arg(anchor.value[2], 0, 'f', 3);
    default:
        return QString::number(anchor.number);
    }
}

// Where labels are kept to, near the pointer, in logical pixels; null for anywhere.
struct PointerFilter {
    double x;
    double y;
};

void
paintAnchors(QPainter& painter,
             const LabelSet& set,
             LabelKindEnum kind,
             const double m[16],
             int width,
             int height,
             const PointerFilter* pointer,
             int* budget,
             std::size_t* scanned,
             GeoLabelPaint* paint)
{
    if (set.empty() || (*budget <= 0)) {
        return;
    }
    const int* rgb = kLabelKinds[kind].colour;
    painter.setPen(QColor(rgb[0], rgb[1], rgb[2]));
    // The cells in view take turns, an anchor each, so a budget spent before the scan ends still
    // spreads its labels over the view.
    std::vector<std::pair<std::size_t, std::size_t>> ranges;
    for (const LabelCell& cell : set.cells) {
        if (cellInView(cell, m)) {
            ranges.emplace_back(cell.begin, cell.end);
        }
    }
    const double radius2 = kViewerMarkerNearPointerRadius * kViewerMarkerNearPointerRadius;
    while (!ranges.empty() && (*budget > 0) && (*scanned < kMaxLabelsScanned)) {
        std::size_t kept = 0;
        for (std::size_t r = 0; (r < ranges.size()) && (*budget > 0) && (*scanned < kMaxLabelsScanned); ++r) {
            std::pair<std::size_t, std::size_t>& range = ranges[r];
            const LabelAnchor& anchor = set.anchors[range.first++];
            ++*scanned;
            if (range.first < range.second) {
                ranges[kept++] = range;
            }
            const float* p = anchor.position;
            double clip[4];
            for (int j = 0; j < 4; ++j) {
                clip[j] = p[0] * m[j] + p[1] * m[4 + j] + p[2] * m[8 + j] + m[12 + j];
            }
            if (clip[3] <= 0.) {
                continue;
            }
            const double x = clip[0] / clip[3];
            const double y = clip[1] / clip[3];
            const double z = clip[2] / clip[3];
            if ((x < -1.) || (x > 1.) || (y < -1.) || (y > 1.) || (z < -1.) || (z > 1.)) {
                continue;
            }
            const double px = (x + 1.) * 0.5 * width;
            const double py = (1. - y) * 0.5 * height;
            if (pointer && ((px - pointer->x) * (px - pointer->x) + (py - pointer->y) * (py - pointer->y) > radius2)) {
                continue;
            }
            const QPointF at(px + 3., py - 3.);
            const QString text = labelText(kind, anchor);
            painter.drawText(at, text);
            --*budget;
            if (paint && paint->keepLabels) {
                GeoLabelPaint::Label label;
                label.kind = viewerMarkerName(kLabelKinds[kind].marker);
                label.text = text;
                label.x = px;
                label.y = py;
                paint->labels.push_back(label);
            }
        }
        if ((*budget > 0) && (*scanned < kMaxLabelsScanned)) {
            ranges.resize(kept);
        }
    }
} // paintAnchors

// The picked points, which the point guide drawn over the markers holds in this order, and the
// bounds of the picked packed primitives.
void
collectSelectionGuides(const GeoDetail& detail,
                       const GeoComponentSelection& selection,
                       std::vector<GeoIndex>* selectedPoints,
                       ExtraGuides* guides)
{
    if (selection.type == eGeoComponentPoints) {
        for (GeoIndex index : selection.elements) {
            const GeoOffset offset = detail.pointMap().offsetFromIndex(index);
            if (offset >= 0) {
                guides->selectedPoints.push_back(toVec(detail.pointPosition(offset)));
                selectedPoints->push_back(index);
            }
        }
    } else if (selection.type == eGeoComponentPrimitives) {
        for (GeoIndex index : selection.elements) {
            const GeoOffset primitive = detail.primitiveMap().offsetFromIndex(index);
            if ((primitive >= 0) && geoPrimitiveIsPacked(detail.primitiveType(primitive))) {
                addBox(&guides->selectedPrimitives, geoPackedWorldBounds(detail, primitive));
            }
        }
    }
}

void
authorGuide(const SdfLayerHandle& layer,
            const SdfPrimSpecHandle& root,
            const std::string& name,
            GuideShapeEnum shape,
            const GuideBuffer& buffer,
            float width,
            const GfVec3f& colour)
{
    const char* typeName = (shape == eGuideShapePoints) ? "Points" : (shape == eGuideShapeMesh) ? "Mesh"
                                                                                                : "BasisCurves";
    const SdfPrimSpecHandle prim = ensurePrim(layer, root, name.c_str(), typeName);
    if (!prim) {
        return;
    }
    setAttribute(prim, "purpose", SdfValueTypeNames->Token, VtValue(TfToken("guide")), SdfVariabilityUniform);
    if ((shape == eGuideShapeSegments) || (shape == eGuideShapeCurves)) {
        setAttribute(prim, "type", SdfValueTypeNames->Token, VtValue(TfToken("linear")), SdfVariabilityUniform);
        setAttribute(prim, "wrap", SdfValueTypeNames->Token, VtValue(TfToken("nonperiodic")), SdfVariabilityUniform);
        const VtIntArray counts = (shape == eGuideShapeSegments) ? VtIntArray(buffer.points.size() / 2, 2) : buffer.counts;
        setAttribute(prim, "curveVertexCounts", SdfValueTypeNames->IntArray, VtValue(counts));
    }
    if (shape == eGuideShapeMesh) {
        VtIntArray indices(buffer.points.size());
        for (std::size_t i = 0; i < indices.size(); ++i) {
            indices[i] = int(i);
        }
        setAttribute(prim, "faceVertexCounts", SdfValueTypeNames->IntArray, VtValue(buffer.counts));
        setAttribute(prim, "faceVertexIndices", SdfValueTypeNames->IntArray, VtValue(indices));
        setAttribute(prim, "doubleSided", SdfValueTypeNames->Bool, VtValue(false), SdfVariabilityUniform);
    }
    setAttribute(prim, "points", SdfValueTypeNames->Point3fArray, VtValue(buffer.points));
    if (shape != eGuideShapeMesh) {
        setAttribute(prim, "widths", SdfValueTypeNames->FloatArray, VtValue(VtFloatArray(1, width)), SdfVariabilityVarying, true);
    }
    setAttribute(prim, "primvars:displayColor", SdfValueTypeNames->Color3fArray, VtValue(VtVec3fArray(1, colour)), SdfVariabilityVarying, true);
}

void
authorGuide(const SdfLayerHandle& layer,
            const SdfPrimSpecHandle& root,
            const char* name,
            bool curves,
            const VtVec3fArray& points,
            float width,
            const GfVec3f& colour)
{
    GuideBuffer buffer;
    buffer.points = points;
    authorGuide(layer, root, name, curves ? eGuideShapeSegments : eGuideShapePoints, buffer, width, colour);
}

// Sets the width of the guide named @p name, if it is authored, leaving its points as they are.
bool
setGuideWidth(const SdfPrimSpecHandle& root,
              const std::string& name,
              float width)
{
    const SdfPrimSpecHandle prim = root->GetLayer()->GetPrimAtPath(root->GetPath().AppendChild(TfToken(name)));
    if (!prim) {
        return false;
    }
    setAttribute(prim, "widths", SdfValueTypeNames->FloatArray, VtValue(VtFloatArray(1, width)), SdfVariabilityVarying, true);

    return true;
}

std::string
guideName(MarkerGuideEnum guide,
          int bucket)
{
    return std::string(kMarkerGuides[guide].name) + (bucket ? kSelectedSuffix : "");
}

/**
 * @brief What a marker guide is built from besides the details, so that it is rebuilt only when
 * that changes: a size alone changes its width, never its points.
 **/
std::vector<double>
guideKey(MarkerGuideEnum guide,
         const MarkerContext& ctx,
         bool markAllPoints,
         U64 selectionVersion,
         U64 pointerVersion)
{
    const ViewerMarkerEnum marker = kMarkerGuides[guide].marker;
    std::vector<double> key { (markAllPoints && (guide == eGuidePointMarkers)) ? 1. : 0., ctx.split ? 1. : 0. };
    bool shown = false, selection = ctx.split, pointer = false;
    for (int bucket = 0; bucket < kBucketCount; ++bucket) {
        const ViewerMarkerSettings& s = *ctx.settings[bucket];
        key.push_back(s.shown[marker] ? 1. : 0.);
        key.push_back(double(s.visibility[marker]));
        if ((guide == eGuideNormals) || (guide == eGuidePrimitiveNormals)) {
            key.push_back(s.normalScale);
        }
        if (s.shown[marker]) {
            shown = true;
            selection = selection || (s.visibility[marker] == eViewerMarkerVisibilitySelectedOnly);
            pointer = pointer || (s.visibility[marker] == eViewerMarkerVisibilityNearPointer);
        }
    }
    if (shown && selection) {
        key.push_back(double(selectionVersion));
    }
    if (shown && pointer) {
        key.push_back(double(pointerVersion));
    }

    return key;
}

std::vector<double>
labelKey(LabelKindEnum kind,
         const MarkerContext& ctx,
         U64 selectionVersion)
{
    const ViewerMarkerEnum marker = kLabelKinds[kind].marker;
    std::vector<double> key;
    bool shown = false;
    for (int bucket = 0; bucket < kBucketCount; ++bucket) {
        const ViewerMarkerSettings& s = *ctx.settings[bucket];
        key.push_back(s.shown[marker] ? 1. : 0.);
        key.push_back((s.visibility[marker] == eViewerMarkerVisibilitySelectedOnly) ? 1. : 0.);
        shown = shown || s.shown[marker];
    }
    // Labels are kept by category, so a pick moves them between their sets.
    if (shown) {
        key.push_back(double(selectionVersion));
    }

    return key;
}

} // namespace

namespace {

// Counts the prims a stage resyncs while it lives.
class ResyncCounter
    : public TfWeakBase {
public:
    explicit ResyncCounter(const UsdStageRefPtr& stage)
    {
        if (stage) {
            _key = TfNotice::Register(TfCreateWeakPtr(this), &ResyncCounter::changed, UsdStageWeakPtr(stage));
        }
    }

    ~ResyncCounter()
    {
        TfNotice::Revoke(_key);
    }

    ResyncCounter(const ResyncCounter&) = delete;
    ResyncCounter& operator=(const ResyncCounter&) = delete;

    U64 resyncs = 0;

private:
    void changed(const UsdNotice::ObjectsChanged& notice)
    {
        resyncs += U64(notice.GetResyncedPaths().size());
    }

    TfNotice::Key _key;
};

} // namespace

struct GeoDisplay::Implementation {
    mutable std::mutex mutex;
    // Under mutex.
    GeoDisplayOptions options;
    std::vector<std::shared_ptr<const GeoUsdConvert>> converts;
    LabelSets labels;
    GeoComponentEnum componentMode = eGeoComponentObjects;
    GeoComponentSelection componentSelection;
    U64 componentVersion = 0;
    // The points the selected point guide was last authored with, in its order.
    std::vector<GeoIndex> selectedPoints;
    // The pointer over the view, and the view the last paint drew, in logical pixels.
    bool pointerInside = false;
    double pointerX = 0.;
    double pointerY = 0.;
    bool hasView = false;
    double view[16] = {};
    int viewWidth = 0;
    int viewHeight = 0;
    // Bumped when the pointer or view moves while a guide is shown near the pointer.
    U64 pointerVersion = 0;
    std::map<std::string, GeoGuideSummary> guideSummary;

    std::atomic<bool> staged { false };
    std::atomic<U64> refreshes { 0 };
    std::atomic<U64> refreshResyncs { 0 };
    std::atomic<int> refreshFrame { 0 };
    std::atomic<bool> hasRefreshFrame { false };
    std::atomic<U64> authoredPointerVersion { 0 };

    // The syncing thread's. converts holds the details authoredDetails names alive, so a pointer
    // equal to one of them is that detail.
    SdfLayerRefPtr guideLayer;
    ScenePayload stagedSource;
    bool authored = false;
    std::vector<const GeoDetail*> authoredDetails;
    GeoDisplayOptions authoredOptions;
    U64 authoredComponentVersion = 0;
    std::array<std::vector<double>, eGuideCount> authoredGuideKeys;
    std::array<std::vector<double>, eLabelCount> authoredLabelKeys;
    std::map<std::string, GeoGuideSummary> summary;
    // The guides' widths, sized by the details' bounds, which only a drawn guide needs.
    bool widthsValid = false;
    float markerWidth = 0.f;
    float lineWidth = 0.f;

    bool nearPointerOwed() const
    {
        return usesNearPointer(options.markers, false) && (pointerVersion != authoredPointerVersion);
    }
};

GeoDisplay::GeoDisplay()
    : _imp(new Implementation)
{
}

GeoDisplay::~GeoDisplay()
{
}

bool
GeoDisplay::setOptions(const GeoDisplayOptions& options)
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    if (_imp->options == options) {
        return false;
    }
    _imp->options = options;

    return true;
}

GeoDisplayOptions
GeoDisplay::getOptions() const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return _imp->options;
}

ScenePayload
GeoDisplay::stagedPayload(const ScenePayload& payload)
{
    if (GeoViewerLayer::findLayers(payload).empty()) {
        if (_imp->staged.exchange(false)) {
            _imp->stagedSource = ScenePayload();
            _imp->authored = false;
            _imp->authoredDetails.clear();
            _imp->summary.clear();
            _imp->widthsValid = false;
            std::lock_guard<std::mutex> lock(_imp->mutex);
            _imp->converts.clear();
            _imp->selectedPoints.clear();
            _imp->labels = LabelSets();
            _imp->guideSummary.clear();
        }

        return payload;
    }
    if (!_imp->guideLayer) {
        _imp->guideLayer = SdfLayer::CreateAnonymous("natron-geometry-display");
    }
    _imp->stagedSource = payload;
    _imp->staged = true;

    return SceneOps::appendLayer(payload, _imp->guideLayer, kGuideLayerHash);
}

namespace {

// The detail the viewer geometry layer @p identifier would be refreshed to, and whether it differs
// from the one its conversion holds, as GeoLayers::refresh() tells them apart.
bool
layerRefreshOwed(const std::string& identifier)
{
    const std::shared_ptr<const GeoUsdConvert> convert = GeoViewerLayer::layerConvert(identifier);
    std::string layerPath;
    SdfLayer::FileFormatArguments args;
    std::string consumer;
    if (!convert || !SdfLayer::SplitIdentifier(identifier, &layerPath, &args) || !GeoLayers::isConsumerLayer(identifier, &consumer)) {
        return true;
    }
    const std::string prefix = "natrongeo:";
    const std::string suffix = ".natrongeo";
    if ((layerPath.size() <= prefix.size() + suffix.size()) || (layerPath.compare(0, prefix.size(), prefix) != 0)
        || (layerPath.compare(layerPath.size() - suffix.size(), suffix.size(), suffix) != 0)) {
        return true;
    }
    const std::string key = layerPath.substr(prefix.size(), layerPath.size() - prefix.size() - suffix.size());
    const GeoUsdInputSceneConstPtr scene = GeoLayers::currentInputScene(key, consumer);
    const GeoUsdInputSceneConstPtr& converted = convert->options().inputScene;
    if ((scene != converted) && !(scene && converted && (scene->hash == converted->hash))) {
        return true;
    }

    return GeoLayers::currentDetail(key, consumer) != convert->detail();
}

} // namespace

bool
GeoDisplay::hasPendingEdits() const
{
    if (!_imp->staged || !_imp->guideLayer) {
        return false;
    }
    if (!_imp->authored) {
        return true;
    }
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        if (!(_imp->options == _imp->authoredOptions) || (_imp->componentVersion != _imp->authoredComponentVersion) || _imp->nearPointerOwed()) {
            return true;
        }
    }
    const std::vector<std::string> identifiers = GeoViewerLayer::findLayers(_imp->stagedSource);
    std::size_t detail = 0;
    for (const std::string& identifier : identifiers) {
        if (layerRefreshOwed(identifier)) {
            return true;
        }
        const std::shared_ptr<const GeoUsdConvert> convert = GeoViewerLayer::layerConvert(identifier);
        if (convert->detail()) {
            if ((detail >= _imp->authoredDetails.size()) || (_imp->authoredDetails[detail] != convert->detail().get())) {
                return true;
            }
            ++detail;
        }
    }

    return detail != _imp->authoredDetails.size();
}

bool
GeoDisplay::editStage(SceneStage& stage,
                      bool* renderChanged)
{
    if (renderChanged) {
        *renderChanged = false;
    }
    if (!_imp->staged || !_imp->guideLayer) {
        return false;
    }
    bool edited = false;
    {
        ResyncCounter counter(stage.getStage());
        std::string error;
        GeoViewerLayer::refreshLayers(_imp->stagedSource, &edited, &error);
        if (edited) {
            ++_imp->refreshes;
            _imp->refreshResyncs += counter.resyncs;
        }
    }
    if (renderChanged) {
        *renderChanged = edited;
    }
    const std::vector<std::string> identifiers = GeoViewerLayer::findLayers(_imp->stagedSource);
    int frame = 0;
    if (!identifiers.empty() && GeoViewerLayer::getServedFrame(identifiers.front(), &frame)) {
        _imp->refreshFrame = frame;
        _imp->hasRefreshFrame = true;
    }

    std::vector<std::shared_ptr<const GeoUsdConvert>> converts;
    std::vector<const GeoDetail*> details;
    for (const std::string& identifier : identifiers) {
        std::shared_ptr<const GeoUsdConvert> convert = GeoViewerLayer::layerConvert(identifier);
        if (convert && convert->detail()) {
            details.push_back(convert->detail().get());
            converts.push_back(convert);
        }
    }
    GeoDisplayOptions options;
    GeoComponentEnum componentMode;
    GeoComponentSelection componentSelection;
    U64 componentVersion;
    U64 pointerVersion;
    MarkerContext ctx;
    bool convertsChanged = false;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        options = _imp->options;
        componentMode = _imp->componentMode;
        componentSelection = _imp->componentSelection;
        componentVersion = _imp->componentVersion;
        pointerVersion = _imp->pointerVersion;
        ctx.pointer = _imp->pointerInside && _imp->hasView;
        ctx.pointerX = _imp->pointerX;
        ctx.pointerY = _imp->pointerY;
        std::copy(_imp->view, _imp->view + 16, ctx.view);
        ctx.width = _imp->viewWidth;
        ctx.height = _imp->viewHeight;
        convertsChanged = (converts != _imp->converts);
    }

    const ViewerMarkerOptions& markers = options.markers;
    const ViewerMarkerSettings& displayed = markers.resolved(eViewerMarkerCategoryDisplayed);
    const ViewerMarkerSettings& selected = markers.resolved(eViewerMarkerCategorySelected);
    ctx.settings[0] = &displayed;
    ctx.settings[1] = &selected;
    // Components are numbered, and so selected, in the one detail viewed only.
    const bool single = (converts.size() == 1);
    if (single) {
        if ((componentSelection.type == eGeoComponentPoints) || (componentSelection.type == eGeoComponentPrimitives)) {
            ((componentSelection.type == eGeoComponentPoints) ? ctx.selectedPoints : ctx.selectedPrimitives) = componentSelection.elements;
        } else if (componentSelection.type == eGeoComponentEdges) {
            for (const GeoEdge& edge : componentSelection.edges) {
                ctx.selectedPoints.push_back(GeoIndex(edge.p0));
                ctx.selectedPoints.push_back(GeoIndex(edge.p1));
            }
        }
        std::sort(ctx.selectedPoints.begin(), ctx.selectedPoints.end());
        ctx.selectedPoints.erase(std::unique(ctx.selectedPoints.begin(), ctx.selectedPoints.end()), ctx.selectedPoints.end());
        std::sort(ctx.selectedPrimitives.begin(), ctx.selectedPrimitives.end());
    }
    ctx.split = (!ctx.selectedPoints.empty() || !ctx.selectedPrimitives.empty()) && !(displayed == selected);
    // Picking points shows every point as a marker, so that what can be picked is seen.
    const bool markAllPoints = (componentMode == eGeoComponentPoints) && single;

    // Each guide is rebuilt only for a change of what it is drawn from: a pick touches the
    // selection's guides alone, which on a dense mesh leaves every point's marker as it is.
    const bool detailsChanged = !_imp->authored || (details != _imp->authoredDetails);
    std::array<bool, eGuideCount> guideOwed;
    std::array<std::vector<double>, eGuideCount> guideKeys;
    bool anyGuideOwed = false, anyGuideShown = markAllPoints;
    for (int g = 0; g < eGuideCount; ++g) {
        guideKeys[g] = guideKey(MarkerGuideEnum(g), ctx, markAllPoints, componentVersion, pointerVersion);
        guideOwed[g] = detailsChanged || (guideKeys[g] != _imp->authoredGuideKeys[g]);
        anyGuideOwed = anyGuideOwed || guideOwed[g];
        const ViewerMarkerEnum marker = kMarkerGuides[g].marker;
        anyGuideShown = anyGuideShown || displayed.shown[marker] || selected.shown[marker];
    }
    std::array<bool, eLabelCount> labelOwed;
    std::array<std::vector<double>, eLabelCount> labelKeys;
    bool anyLabelOwed = false;
    for (int k = 0; k < eLabelCount; ++k) {
        labelKeys[k] = labelKey(LabelKindEnum(k), ctx, componentVersion);
        labelOwed[k] = detailsChanged || (labelKeys[k] != _imp->authoredLabelKeys[k]);
        anyLabelOwed = anyLabelOwed || labelOwed[k];
    }
    const bool highlightOwed = detailsChanged || (options.highlightGroup != _imp->authoredOptions.highlightGroup);
    const bool selectionOwed = detailsChanged || (componentVersion != _imp->authoredComponentVersion);
    const bool optionsChanged = !(options == _imp->authoredOptions);
    _imp->authoredOptions = options;
    _imp->authoredComponentVersion = componentVersion;
    _imp->authoredPointerVersion = pointerVersion;
    if (!anyGuideOwed && !anyLabelOwed && !highlightOwed && !selectionOwed && !convertsChanged && !optionsChanged) {
        return edited;
    }

    bool packed = false;
    for (const std::shared_ptr<const GeoUsdConvert>& convert : converts) {
        packed = packed || hasPackedUSD(*convert->detail());
    }
    if (detailsChanged) {
        _imp->widthsValid = false;
    }
    // The bounds only size guides: playing a frame with none draws no pass over its points.
    const bool anyGuide = anyGuideShown || !options.highlightGroup.empty() || packed || !componentSelection.empty();
    if (!_imp->widthsValid && anyGuide) {
        GeoBounds bounds;
        bool hasBounds = false;
        for (const std::shared_ptr<const GeoUsdConvert>& convert : converts) {
            const GeoDetail& detail = *convert->detail();
            if (detail.pointCount() > 0) {
                const GeoBounds b = geoDetailBounds(detail);
                bounds = hasBounds ? geoUnionBounds(bounds, b) : b;
                hasBounds = true;
            }
        }
        double diagonal = 1.;
        if (hasBounds) {
            const double dx = bounds.max[0] - bounds.min[0], dy = bounds.max[1] - bounds.min[1], dz = bounds.max[2] - bounds.min[2];
            diagonal = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (!(diagonal > 0.)) {
                diagonal = 1.;
            }
        }
        _imp->markerWidth = float(diagonal * 0.004);
        _imp->lineWidth = float(diagonal * 0.0015);
        _imp->widthsValid = true;
    } else if (!_imp->widthsValid) {
        _imp->markerWidth = 0.004f;
        _imp->lineWidth = 0.0015f;
    }
    const float markerWidth = _imp->markerWidth;
    const float lineWidth = _imp->lineWidth;
    ctx.backfaceOffset = markerWidth * 0.25;

    std::array<bool, eGuideCount> guideBuilt;
    for (int g = 0; g < eGuideCount; ++g) {
        const ViewerMarkerEnum marker = kMarkerGuides[g].marker;
        const bool shown = displayed.shown[marker] || selected.shown[marker] || (markAllPoints && (g == eGuidePointMarkers));
        guideBuilt[g] = guideOwed[g] && shown;
    }
    MarkerGuides guides;
    ExtraGuides extras;
    LabelSets labels;
    std::vector<GeoIndex> selectedPoints;
    {
        const bool anyBuilt = std::find(guideBuilt.begin(), guideBuilt.end(), true) != guideBuilt.end();
        LabelAnchors anchors;
        for (const std::shared_ptr<const GeoUsdConvert>& convert : converts) {
            const GeoDetail& detail = *convert->detail();
            if (anyBuilt) {
                collectMarkerGuides(detail, ctx, guideBuilt, markAllPoints, &guides);
            }
            if (highlightOwed || detailsChanged) {
                collectExtraGuides(detail, options, highlightOwed, detailsChanged, &extras);
            }
            if (anyLabelOwed) {
                collectLabels(detail, ctx, labelOwed, &anchors);
            }
        }
        for (int k = 0; k < eLabelCount; ++k) {
            if (labelOwed[k]) {
                for (int bucket = 0; bucket < kBucketCount; ++bucket) {
                    labels[k][bucket] = bucketLabels(std::move(anchors[k][bucket]));
                }
            }
        }
    }
    if (selectionOwed && single) {
        collectSelectionGuides(*converts.front()->detail(), componentSelection, &selectedPoints, &extras);
    }

    std::map<std::string, GeoGuideSummary>& summary = _imp->summary;
    const auto authored = [&summary](const std::string& name,
                                     int count,
                                     float width) {
        GeoGuideSummary& entry = summary[name];
        entry.count = count;
        entry.width = width;
        ++entry.version;
    };
    const auto removed = [&summary](const SdfPrimSpecHandle& root,
                                    const std::string& name) {
        removeGuide(root, name.c_str());
        summary.erase(name);
    };
    const auto resized = [&summary](const SdfPrimSpecHandle& root,
                                    const std::string& name,
                                    float width) {
        if (setGuideWidth(root, name, width)) {
            summary[name].width = width;
        }
    };
    {
        SdfChangeBlock block;
        const SdfLayerHandle layer = _imp->guideLayer;
        const SdfPath rootPath = SdfPath::AbsoluteRootPath().AppendChild(TfToken(kRootName));
        SdfPrimSpecHandle root = layer->GetPrimAtPath(rootPath);
        if (!root) {
            root = SdfPrimSpec::New(layer->GetPseudoRoot(), kRootName, SdfSpecifierDef, "Scope");
        }
        if (root) {
            setAttribute(root, "purpose", SdfValueTypeNames->Token, VtValue(TfToken("guide")), SdfVariabilityUniform);
            for (int g = 0; g < eGuideCount; ++g) {
                const MarkerGuideInfo& info = kMarkerGuides[g];
                for (int bucket = 0; bucket < kBucketCount; ++bucket) {
                    const std::string name = guideName(MarkerGuideEnum(g), bucket);
                    const ViewerMarkerSettings& settings = bucketSettings(markers, bucket);
                    float width = 0.f;
                    if (info.shape == eGuideShapePoints) {
                        width = viewerMarkerPointWidth(settings, markerWidth, false) * ((g == eGuideVertexMarkers) ? 0.75f : 1.f);
                    } else if (info.shape != eGuideShapeMesh) {
                        width = viewerMarkerLineWidth(settings, lineWidth, false);
                    }
                    if (!guideOwed[g]) {
                        if (info.shape != eGuideShapeMesh) {
                            resized(root, name, width);
                        }
                        continue;
                    }
                    const GuideBuffer& buffer = guides[g][bucket];
                    // The point picks look the markers up by number, so they are authored even empty.
                    const bool keep = (g == eGuidePointMarkers) && markAllPoints && (bucket == 0);
                    if (guideBuilt[g] && (keep || !buffer.points.empty())) {
                        authorGuide(layer, root, name, info.shape, buffer, width, GfVec3f(info.colour[0], info.colour[1], info.colour[2]));
                        authored(name, buffer.elementCount(info.shape), width);
                    } else {
                        removed(root, name);
                    }
                }
            }
            const float highlightPoint = viewerMarkerPointWidth(displayed, markerWidth, true);
            const float highlightLine = viewerMarkerLineWidth(displayed, lineWidth, true);
            if (highlightOwed) {
                if (!options.highlightGroup.empty()) {
                    authorGuide(layer, root, kHighlightPointsName, false, extras.highlightPoints, highlightPoint, GfVec3f(1.f, 0.4f, 0.1f));
                    authorGuide(layer, root, kHighlightEdgesName, true, extras.highlightEdges, highlightLine, GfVec3f(1.f, 0.4f, 0.1f));
                    authored(kHighlightPointsName, int(extras.highlightPoints.size()), highlightPoint);
                    authored(kHighlightEdgesName, int(extras.highlightEdges.size() / 2), highlightLine);
                } else {
                    removed(root, kHighlightPointsName);
                    removed(root, kHighlightEdgesName);
                }
            } else {
                resized(root, kHighlightPointsName, highlightPoint);
                resized(root, kHighlightEdgesName, highlightLine);
            }
            const float packedLine = viewerMarkerLineWidth(displayed, lineWidth, false);
            if (detailsChanged) {
                if (!extras.packedBounds.empty()) {
                    authorGuide(layer, root, kPackedBoundsName, true, extras.packedBounds, packedLine, GfVec3f(0.35f, 0.9f, 0.45f));
                    authored(kPackedBoundsName, int(extras.packedBounds.size() / 2), packedLine);
                } else {
                    removed(root, kPackedBoundsName);
                }
            } else {
                resized(root, kPackedBoundsName, packedLine);
            }
            const float selectedPoint = viewerMarkerPointWidth(selected, markerWidth, true);
            const float selectedLine = viewerMarkerLineWidth(selected, lineWidth, true);
            if (selectionOwed) {
                if (!extras.selectedPoints.empty()) {
                    authorGuide(layer, root, kSelectedPointsName, false, extras.selectedPoints, selectedPoint, kSelectionColour);
                    authored(kSelectedPointsName, int(extras.selectedPoints.size()), selectedPoint);
                } else {
                    removed(root, kSelectedPointsName);
                }
                if (!extras.selectedPrimitives.empty()) {
                    authorGuide(layer, root, kSelectedPrimitivesName, true, extras.selectedPrimitives, selectedLine, kSelectionColour);
                    authored(kSelectedPrimitivesName, int(extras.selectedPrimitives.size() / 2), selectedLine);
                } else {
                    removed(root, kSelectedPrimitivesName);
                }
            } else {
                resized(root, kSelectedPointsName, selectedPoint);
                resized(root, kSelectedPrimitivesName, selectedLine);
            }
        }
    }
    _imp->authored = true;
    _imp->authoredDetails = details;
    _imp->authoredGuideKeys = guideKeys;
    _imp->authoredLabelKeys = labelKeys;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        _imp->converts.swap(converts);
        if (selectionOwed) {
            _imp->selectedPoints.swap(selectedPoints);
        }
        for (int k = 0; k < eLabelCount; ++k) {
            if (labelOwed[k]) {
                _imp->labels[k] = std::move(labels[k]);
            }
        }
        _imp->guideSummary = summary;
    }

    return true;
} // GeoDisplay::editStage

bool
GeoDisplay::showsGuidePurpose() const
{
    return _imp->staged;
}

U64
GeoDisplay::getRefreshCount() const
{
    return _imp->refreshes;
}

U64
GeoDisplay::getRefreshResyncCount() const
{
    return _imp->refreshResyncs;
}

bool
GeoDisplay::getRefreshFrame(int* frame) const
{
    if (frame) {
        *frame = _imp->refreshFrame;
    }

    return _imp->hasRefreshFrame;
}

int
GeoDisplay::paintLabels(QPainter& painter,
                        const double viewProjection[16],
                        int width,
                        int height,
                        GeoLabelPaint* paint) const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    if (!_imp->hasView || (width != _imp->viewWidth) || (height != _imp->viewHeight) || !std::equal(viewProjection, viewProjection + 16, _imp->view)) {
        std::copy(viewProjection, viewProjection + 16, _imp->view);
        _imp->viewWidth = width;
        _imp->viewHeight = height;
        _imp->hasView = true;
        if (usesNearPointer(_imp->options.markers, false)) {
            ++_imp->pointerVersion;
        }
    }
    if ((width <= 0) || (height <= 0)) {
        return 0;
    }
    const ViewerMarkerOptions& markers = _imp->options.markers;
    painter.save();
    QFont font = painter.font();
    int budget = kMaxLabelsPerPaint;
    std::size_t scanned = 0;
    const PointerFilter pointer { _imp->pointerX, _imp->pointerY };
    for (int k = 0; k < eLabelCount; ++k) {
        const ViewerMarkerEnum marker = kLabelKinds[k].marker;
        // The selected components' labels first, so a spent budget leaves them painted.
        for (int bucket = kBucketCount - 1; bucket >= 0; --bucket) {
            const LabelSet& set = _imp->labels[k][bucket];
            const ViewerMarkerSettings& settings = bucketSettings(markers, bucket);
            const bool near = (settings.visibility[marker] == eViewerMarkerVisibilityNearPointer);
            if (set.empty() || !settings.shown[marker] || (near && !_imp->pointerInside)) {
                continue;
            }
            font.setPixelSize(std::max(1, settings.labelSize));
            painter.setFont(font);
            const int before = budget;
            paintAnchors(painter, set, LabelKindEnum(k), viewProjection, width, height, near ? &pointer : nullptr, &budget, &scanned, paint);
            if (paint && (budget != before)) {
                paint->kinds[viewerMarkerName(marker)] += before - budget;
                paint->height = std::max(paint->height, QFontMetrics(font).height());
            }
        }
    }
    painter.restore();
    if (paint) {
        paint->painted = kMaxLabelsPerPaint - budget;
    }

    return kMaxLabelsPerPaint - budget;
} // GeoDisplay::paintLabels

bool
GeoDisplay::setPointer(bool inside,
                       double x,
                       double y)
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    if ((inside == _imp->pointerInside) && (!inside || ((x == _imp->pointerX) && (y == _imp->pointerY)))) {
        return false;
    }
    _imp->pointerInside = inside;
    _imp->pointerX = x;
    _imp->pointerY = y;
    if (usesNearPointer(_imp->options.markers, false)) {
        ++_imp->pointerVersion;
    }

    return usesNearPointer(_imp->options.markers, true);
}

bool
GeoDisplay::nearPointerEditOwed() const
{
    if (!_imp->staged) {
        return false;
    }
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return _imp->nearPointerOwed();
}

std::map<std::string, GeoGuideSummary>
GeoDisplay::getGuideSummary() const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return _imp->guideSummary;
}

bool
GeoDisplay::hasGeometry() const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return !_imp->converts.empty();
}

bool
GeoDisplay::pickPrimitives(const std::string& primPath,
                           GeoViewerLayer::Pick* pick) const
{
    std::vector<std::shared_ptr<const GeoUsdConvert>> converts;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        converts = _imp->converts;
    }
    for (const std::shared_ptr<const GeoUsdConvert>& convert : converts) {
        if (GeoViewerLayer::pickPrimitives(*convert, primPath, pick)) {
            return true;
        }
    }

    return false;
}

bool
GeoDisplay::setComponentState(GeoComponentEnum mode,
                              const GeoComponentSelection& selection)
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    // Picking points marks every point; any pick may move components between categories.
    const bool markersChange = ((mode == eGeoComponentPoints) != (_imp->componentMode == eGeoComponentPoints));
    const bool selectionChange = !(selection == _imp->componentSelection);
    _imp->componentMode = mode;
    _imp->componentSelection = selection;
    if (!markersChange && !selectionChange) {
        return false;
    }
    ++_imp->componentVersion;

    return true;
}

std::shared_ptr<const GeoUsdConvert>
GeoDisplay::componentConvert() const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return (_imp->converts.size() == 1) ? _imp->converts.front() : std::shared_ptr<const GeoUsdConvert>();
}

void
GeoDisplay::mapComponentHits(const std::vector<GeoViewerLayer::ComponentHit>& hits,
                             bool firstOnly,
                             GeoComponentSelection* selection) const
{
    std::shared_ptr<const GeoUsdConvert> convert;
    std::vector<GeoIndex> selectedPoints;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        if (_imp->converts.size() != 1) {
            return;
        }
        convert = _imp->converts.front();
        if (selection->type == eGeoComponentPoints) {
            selectedPoints = _imp->selectedPoints;
        }
    }
    if (selection->type != eGeoComponentPoints) {
        GeoViewerLayer::mapComponentHits(*convert, hits, firstOnly, selection);

        return;
    }
    const SdfPath root = SdfPath::AbsoluteRootPath().AppendChild(TfToken(kRootName));
    const std::string markersPath = root.AppendChild(TfToken(kMarkerGuides[eGuidePointMarkers].name)).GetString();
    const std::string selectedPath = root.AppendChild(TfToken(kSelectedPointsName)).GetString();
    const GeoIndex pointCount = convert->detail()->pointCount();
    for (const GeoViewerLayer::ComponentHit& hit : hits) {
        GeoIndex point = GeoIndexMap::kInvalidIndex;
        // The markers hold every point in number order; the picked points' guide drawn over them
        // holds the picked ones.
        if ((hit.primPath == markersPath) && (hit.index >= 0) && (hit.index < pointCount)) {
            point = hit.index;
        } else if ((hit.primPath == selectedPath) && (hit.index >= 0) && (std::size_t(hit.index) < selectedPoints.size())) {
            point = selectedPoints[std::size_t(hit.index)];
        }
        if (point >= 0) {
            selection->elements.push_back(point);
            if (firstOnly) {
                break;
            }
        }
    }
    selection->normalize();
}

NATRON_NAMESPACE_EXIT
