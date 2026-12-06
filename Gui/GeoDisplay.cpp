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
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <QPointF>
#include <QString>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/Geo/GeoVDB.h"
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
const char* const kSelectedEdgesName = "SelectedEdges";
const char* const kEdgeMarkersName = "EdgeMarkers";
const char* const kFalloffPointsName = "FalloffPoints";
// The prim of a marker guide holding the selected components' share, when their settings differ.
const char* const kSelectedSuffix = "Selected";
const char* const kSdfPendingName = "SdfPendingBounds";
// The volume guide's colour, so a box waiting for its isosurface looks like any volume's.
const GfVec3f kSdfPendingColour(0.95f, 0.9f, 0.55f);
const GfVec3f kSelectionColour(1.f, 0.8f, 0.1f);
const GfVec3f kNoFalloffColour(0.1f, 0.25f, 1.f);
// Subdued, so that the hulls, the highlights and the selection all read over it.
const GfVec3f kEdgeMarkerColour(0.45f, 0.55f, 0.65f);
// How many device pixels wider than the line size the selected edges are drawn.
const float kSelectedEdgeExtraPixels = 2.f;

// The layer's content changes in place, so one hash stands for it whatever it holds.
const U64 kGuideLayerHash = 0x4e47656f44697370ULL;
const U64 kNodeGuideLayerHash = 0x4e4e6f6465477569ULL;
const char* const kNodeGuideRootName = "NatronNodeGuides";

const int kMaxLabelsPerPaint = 1000;
// The most anchors a paint projects, whatever is in view: the cells culled first leave only those
// near the view to scan, or near the pointer for labels shown there, but a view inside a dense
// cloud still has its cost bounded.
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

// The deepest a spatial tree divides, which only anchors piled on one spot reach.
const int kMaxSpatialDepth = 24;

// A box over a run of anchors, divided into the boxes over its parts while it holds many.
struct SpatialNode {
    float min[3];
    float max[3];
    std::size_t begin = 0;
    std::size_t end = 0;
    std::size_t firstChild = 0;
    std::size_t childCount = 0;
};

/**
 * @brief Makes @p node the box over items [begin, end), reordering them so that each of its parts
 * is a run of them. The box is widened by a float step each way, so it also holds the positions
 * the items were rounded from.
 **/
template <typename Item, typename Position>
void
buildSpatialNode(std::vector<Item>& items,
                 std::size_t begin,
                 std::size_t end,
                 const Position& position,
                 int depth,
                 std::size_t node,
                 std::vector<SpatialNode>* nodes)
{
    SpatialNode n;
    n.begin = begin;
    n.end = end;
    const float* first = position(items[begin]);
    for (int axis = 0; axis < 3; ++axis) {
        n.min[axis] = n.max[axis] = first[axis];
    }
    for (std::size_t i = begin; i < end; ++i) {
        const float* p = position(items[i]);
        for (int axis = 0; axis < 3; ++axis) {
            n.min[axis] = std::min(n.min[axis], p[axis]);
            n.max[axis] = std::max(n.max[axis], p[axis]);
        }
    }
    float mid[3];
    for (int axis = 0; axis < 3; ++axis) {
        mid[axis] = n.min[axis] + (n.max[axis] - n.min[axis]) * 0.5f;
        n.min[axis] = std::nextafter(n.min[axis], -std::numeric_limits<float>::infinity());
        n.max[axis] = std::nextafter(n.max[axis], std::numeric_limits<float>::infinity());
    }
    (*nodes)[node] = n;
    if ((end - begin <= kLabelsPerCell) || (depth >= kMaxSpatialDepth)) {
        return;
    }
    const auto split = [&](std::size_t from,
                           std::size_t to,
                           int axis) {
        return std::size_t(std::partition(items.begin() + from, items.begin() + to, [&](const Item& item) { return position(item)[axis] < mid[axis]; }) - items.begin());
    };
    std::size_t cuts[9];
    cuts[0] = begin;
    cuts[8] = end;
    cuts[4] = split(cuts[0], cuts[8], 0);
    cuts[2] = split(cuts[0], cuts[4], 1);
    cuts[6] = split(cuts[4], cuts[8], 1);
    for (int q = 0; q < 8; q += 2) {
        cuts[q + 1] = split(cuts[q], cuts[q + 2], 2);
    }
    std::size_t parts = 0;
    for (int o = 0; o < 8; ++o) {
        parts += (cuts[o] < cuts[o + 1]) ? 1 : 0;
    }
    if (parts < 2) {
        return;
    }
    const std::size_t firstChild = nodes->size();
    (*nodes)[node].firstChild = firstChild;
    (*nodes)[node].childCount = parts;
    nodes->resize(firstChild + parts);
    std::size_t child = firstChild;
    for (int o = 0; o < 8; ++o) {
        if (cuts[o] < cuts[o + 1]) {
            buildSpatialNode(items, cuts[o], cuts[o + 1], position, depth + 1, child++, nodes);
        }
    }
} // buildSpatialNode

// Adds to @p runs the item runs of the leaves under @p root whose boxes, and their parents', pass @p test.
template <typename Test>
void
spatialLeaves(const std::vector<SpatialNode>& nodes,
              std::size_t root,
              const Test& test,
              std::vector<std::pair<std::size_t, std::size_t>>* runs)
{
    std::vector<std::size_t> stack { root };
    while (!stack.empty()) {
        const SpatialNode& n = nodes[stack.back()];
        stack.pop_back();
        if (!test(n)) {
            continue;
        }
        if (n.childCount == 0) {
            runs->emplace_back(n.begin, n.end);
            continue;
        }
        for (std::size_t c = 0; c < n.childCount; ++c) {
            stack.push_back(n.firstChild + c);
        }
    }
}

// Whether any of the box may land in view: false only when all eight corners are outside one
// clip plane.
bool
boxInView(const float min[3],
          const float max[3],
          const double m[16])
{
    int outside = 0x3f;
    for (int corner = 0; (corner < 8) && outside; ++corner) {
        const double p[3] = { (corner & 1) ? max[0] : min[0], (corner & 2) ? max[1] : min[1], (corner & 4) ? max[2] : min[2] };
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

/**
 * @brief Whether any of the box may project within the pointer's reach of (@p px, @p py), over a
 * view of @p width by @p height logical pixels drawn with @p m. Only the box's part beyond the
 * near plane counts when @p nearPlane, else its part in front of the eye; a part touching the
 * eye's plane projects without bound, so is taken to reach the pointer.
 **/
bool
boxNearPointer(const float min[3],
               const float max[3],
               const double m[16],
               int width,
               int height,
               double px,
               double py,
               bool nearPlane)
{
    double clip[8][4];
    double side[8];
    for (int corner = 0; corner < 8; ++corner) {
        const double p[3] = { (corner & 1) ? max[0] : min[0], (corner & 2) ? max[1] : min[1], (corner & 4) ? max[2] : min[2] };
        for (int j = 0; j < 4; ++j) {
            clip[corner][j] = p[0] * m[j] + p[1] * m[4 + j] + p[2] * m[8 + j] + m[12 + j];
        }
        side[corner] = nearPlane ? (clip[corner][2] + clip[corner][3]) : clip[corner][3];
    }
    double x0 = std::numeric_limits<double>::infinity(), y0 = x0;
    double x1 = -x0, y1 = -x0;
    bool any = false;
    const auto bounded = [&](const double c[4]) {
        if (!(c[3] > 0.)) {
            return false;
        }
        const double x = (c[0] / c[3] + 1.) * 0.5 * width;
        const double y = (1. - c[1] / c[3]) * 0.5 * height;
        x0 = std::min(x0, x);
        x1 = std::max(x1, x);
        y0 = std::min(y0, y);
        y1 = std::max(y1, y);
        any = true;

        return true;
    };
    for (int corner = 0; corner < 8; ++corner) {
        if ((side[corner] >= 0.) && !bounded(clip[corner])) {
            return true;
        }
    }
    for (int corner = 0; corner < 8; ++corner) {
        for (int axis = 1; axis < 8; axis <<= 1) {
            const int other = corner | axis;
            if ((corner & axis) || ((side[corner] >= 0.) == (side[other] >= 0.))) {
                continue;
            }
            const double t = side[corner] / (side[corner] - side[other]);
            double c[4];
            for (int j = 0; j < 4; ++j) {
                c[j] = clip[corner][j] + (clip[other][j] - clip[corner][j]) * t;
            }
            if (!bounded(c)) {
                return true;
            }
        }
    }
    if (!any) {
        return false;
    }
    const double dx = std::max({ 0., x0 - px, px - x1 });
    const double dy = std::max({ 0., y0 - py, py - y1 });
    // A pixel of slack for the rounding between this and the exact test of each anchor.
    const double reach = kViewerMarkerNearPointerRadius + 1.;

    return dx * dx + dy * dy <= reach * reach;
} // boxNearPointer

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
    // Per cell, the root in nodes of a finer tree over its anchors, which labels near the pointer
    // are found through so that only the anchors near it are scanned.
    std::vector<std::size_t> roots;
    std::vector<SpatialNode> nodes;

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

struct HighlightGuides {
    VtVec3fArray points;
    VtVec3fArray edges;
};

// The guides of the highlighted groups, packed primitives and picked components.
struct ExtraGuides {
    std::vector<HighlightGuides> highlights;
    VtVec3fArray packedBounds;
    VtVec3fArray selectedPoints;
    VtVec3fArray selectedPrimitives;
    VtVec3fArray selectedEdges;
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

    // Labels take the same buckets as guides, so that a pick moves them only when their category matters.
    int labelBucket(bool selected) const
    {
        return guideBucket(selected);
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

// Per marker guide, which of its buckets a pass collects.
typedef std::array<std::array<bool, kBucketCount>, eGuideCount> GuideBuckets;

/**
 * @brief Adds the marker guides of the components of @p detail it is handed to the buckets
 * @p wanted asks for. Picking points marks every point, in number order, which the point picks
 * rely on.
 **/
class GuideCollector {
public:
    GuideCollector(const GeoDetail& detail,
                   const MarkerContext& ctx,
                   const GuideBuckets& wanted,
                   bool markAllPoints,
                   MarkerGuides* guides)
        : _detail(detail)
        , _ctx(ctx)
        , _wanted(wanted)
        , _markAllPoints(markAllPoints)
        , _guides(guides)
    {
        const GeoAttribute* point = detail.findAttribute(eGeoAttribClassPoint, "N");
        const GeoAttribute* vertex = detail.findAttribute(eGeoAttribClassVertex, "N");
        const GeoAttribute* primitive = detail.findAttribute(eGeoAttribClassPrimitive, "N");
        pointN = isFloatTuple(point, 3) ? point : nullptr;
        vertexN = (!pointN && isFloatTuple(vertex, 3)) ? vertex : nullptr;
        primitiveN = isFloatTuple(primitive, 3) ? primitive : nullptr;
    }

    // Normals come from the point N, else from the vertex N: at most one of the two is set.
    const GeoAttribute* pointN = nullptr;
    const GeoAttribute* vertexN = nullptr;
    const GeoAttribute* primitiveN = nullptr;

    bool wants(MarkerGuideEnum guide) const
    {
        return _wanted[guide][0] || _wanted[guide][1];
    }

    void pointMarker(GeoIndex index,
                     GeoOffset offset) const
    {
        if (_markAllPoints) {
            if (_wanted[eGuidePointMarkers][0]) {
                (*_guides)[eGuidePointMarkers][0].points.push_back(toVec(_detail.pointPosition(offset)));
            }

            return;
        }
        const bool selected = _ctx.pointSelected(index);
        GuideBuffer* buffer = target(eGuidePointMarkers, selected);
        if (!buffer) {
            return;
        }
        const std::array<double, 3> p = _detail.pointPosition(offset);
        if (_ctx.drawn(eViewerMarkerPointMarkers, selected, p)) {
            buffer->points.push_back(toVec(p));
        }
    }

    void pointNormal(GeoIndex index,
                     GeoOffset offset) const
    {
        normal(*pointN, offset, offset, _ctx.pointSelected(index));
    }

    // Each corner's normal from its point, so a hard edge shows one line per face.
    void vertexNormal(GeoIndex primitiveIndex,
                      GeoOffset vertex) const
    {
        const GeoOffset point = _detail.vertexPoint(vertex);
        normal(*vertexN, vertex, point, _ctx.primitiveSelected(primitiveIndex) || _ctx.pointSelected(_detail.pointMap().indexFromOffset(point)));
    }

    void vertexMarker(bool primitiveSelected,
                      const std::array<double, 3>& centre,
                      GeoOffset vertex) const
    {
        const GeoOffset point = _detail.vertexPoint(vertex);
        const bool selected = primitiveSelected || _ctx.pointSelected(_detail.pointMap().indexFromOffset(point));
        GuideBuffer* buffer = target(eGuideVertexMarkers, selected);
        if (!buffer) {
            return;
        }
        const std::array<double, 3> at = inset(_detail.pointPosition(point), centre);
        if (_ctx.drawn(eViewerMarkerVertexMarkers, selected, at)) {
            buffer->points.push_back(toVec(at));
        }
    }

    // The guides of @p which drawn per primitive: its vertex markers, normal, hull and back face.
    void primitive(GeoIndex index,
                   GeoOffset primitive,
                   const std::array<bool, eGuideCount>& which) const
    {
        const GeoPrimitiveTypeEnum type = _detail.primitiveType(primitive);
        const GeoVertexRange vertices = _detail.primitiveVertices(primitive);
        if (geoPrimitiveIsPacked(type) || (vertices.count <= 0)) {
            return;
        }
        const bool selected = _ctx.primitiveSelected(index);
        const std::array<double, 3> centre = primitiveCentre(_detail, vertices);
        const bool polygon = (type == eGeoPrimitivePolygon) && (vertices.count >= 3);
        if (which[eGuideVertexMarkers]) {
            for (GeoOffset i = 0; i < vertices.count; ++i) {
                vertexMarker(selected, centre, vertices.start + i);
            }
        }
        std::array<double, 3> normal { 0., 0., 0. };
        const bool hasNormal = polygon && (which[eGuidePrimitiveNormals] || which[eGuideBackfaces]) && polygonNormal(_detail, vertices, &normal);
        GuideBuffer* buffer = which[eGuidePrimitiveNormals] ? target(eGuidePrimitiveNormals, selected) : nullptr;
        if (buffer && _ctx.drawn(eViewerMarkerPrimitiveNormals, selected, centre)) {
            std::array<double, 3> n = normal;
            bool usable = hasNormal;
            if (primitiveN) {
                n = { readComponent(*primitiveN, primitive, 0), readComponent(*primitiveN, primitive, 1), readComponent(*primitiveN, primitive, 2) };
                usable = true;
            }
            if (usable) {
                const double scale = _ctx.settingsOf(selected).normalScale;
                const std::array<double, 3> tip { centre[0] + n[0] * scale, centre[1] + n[1] * scale, centre[2] + n[2] * scale };
                addSegment(&buffer->points, toVec(centre), toVec(tip));
            }
        }
        const bool line = (type == eGeoPrimitivePolyline) && (vertices.count >= 2);
        buffer = which[eGuideHulls] ? target(eGuideHulls, selected) : nullptr;
        if (buffer && (polygon || line) && _ctx.drawn(eViewerMarkerHulls, selected, centre)) {
            for (GeoOffset i = 0; i < vertices.count; ++i) {
                buffer->points.push_back(toVec(_detail.pointPosition(_detail.vertexPoint(vertices.start + i))));
            }
            if (polygon) {
                buffer->points.push_back(toVec(_detail.pointPosition(_detail.vertexPoint(vertices.start))));
            }
            buffer->counts.push_back(int(vertices.count + (polygon ? 1 : 0)));
        }
        // The face again, wound the other way and set back behind it, so it shows only from behind.
        buffer = which[eGuideBackfaces] ? target(eGuideBackfaces, selected) : nullptr;
        if (buffer && hasNormal && _ctx.drawn(eViewerMarkerTintBackfaces, selected, centre)) {
            const double d = _ctx.backfaceOffset;
            for (GeoOffset i = vertices.count - 1; i >= 0; --i) {
                const std::array<double, 3> p = _detail.pointPosition(_detail.vertexPoint(vertices.start + i));
                buffer->points.push_back(toVec({ p[0] - normal[0] * d, p[1] - normal[1] * d, p[2] - normal[2] * d }));
            }
            buffer->counts.push_back(int(vertices.count));
        }
    } // primitive

private:
    GuideBuffer* target(MarkerGuideEnum guide,
                        bool selected) const
    {
        const int bucket = _ctx.guideBucket(selected);

        return _wanted[guide][bucket] ? &(*_guides)[guide][bucket] : nullptr;
    }

    void normal(const GeoAttribute& n,
                GeoOffset element,
                GeoOffset point,
                bool selected) const
    {
        GuideBuffer* buffer = target(eGuideNormals, selected);
        if (!buffer) {
            return;
        }
        const std::array<double, 3> p = _detail.pointPosition(point);
        if (!_ctx.drawn(eViewerMarkerPointNormals, selected, p)) {
            return;
        }
        const double scale = _ctx.settingsOf(selected).normalScale;
        const std::array<double, 3> tip { p[0] + readComponent(n, element, 0) * scale,
                                          p[1] + readComponent(n, element, 1) * scale,
                                          p[2] + readComponent(n, element, 2) * scale };
        addSegment(&buffer->points, toVec(p), toVec(tip));
    }

    const GeoDetail& _detail;
    const MarkerContext& _ctx;
    const GuideBuckets _wanted;
    const bool _markAllPoints;
    MarkerGuides* const _guides;
};

// Adds every component of @p detail to the guides @p collector wants.
void
collectMarkerGuides(const GeoDetail& detail,
                    const GuideCollector& collector)
{
    const GeoIndexMap& points = detail.pointMap();
    const GeoIndexMap& primitives = detail.primitiveMap();
    if (collector.wants(eGuidePointMarkers)) {
        points.forEachLive([&](GeoIndex index, GeoOffset offset) { collector.pointMarker(index, offset); });
    }
    if (collector.wants(eGuideNormals)) {
        if (collector.pointN) {
            points.forEachLive([&](GeoIndex index, GeoOffset offset) { collector.pointNormal(index, offset); });
        } else if (collector.vertexN) {
            primitives.forEachLive([&](GeoIndex index, GeoOffset primitive) {
                const GeoVertexRange vertices = detail.primitiveVertices(primitive);
                for (GeoOffset i = 0; i < vertices.count; ++i) {
                    collector.vertexNormal(index, vertices.start + i);
                }
            });
        }
    }
    const std::array<bool, eGuideCount> which { false, false, collector.wants(eGuideVertexMarkers), collector.wants(eGuidePrimitiveNormals),
                                                collector.wants(eGuideHulls), collector.wants(eGuideBackfaces) };
    if (std::find(which.begin(), which.end(), true) == which.end()) {
        return;
    }
    primitives.forEachLive([&](GeoIndex index, GeoOffset primitive) { collector.primitive(index, primitive, which); });
}

// Where a guide drawn near the pointer is measured from, per component: its number, its offset
// and, for a vertex, its place in its primitive.
struct GuideAnchor {
    float position[3];
    GeoIndex index;
    GeoOffset offset;
    GeoOffset vertex;
};

enum GuideAnchorEnum {
    // Point positions, for point markers and point normals.
    eGuideAnchorPoints = 0,
    // Vertex markers' places.
    eGuideAnchorVertexInsets,
    // Vertices at their points, for vertex normals.
    eGuideAnchorVertexPoints,
    // Primitive centres, for primitive normals, hulls and back faces.
    eGuideAnchorPrimitiveCentres,
    eGuideAnchorCount
};

struct GuideAnchorTree {
    bool built = false;
    std::vector<GuideAnchor> anchors;
    std::vector<SpatialNode> nodes;
};

// A detail's anchors of each kind, built the first time a guide near the pointer asks for them.
typedef std::array<GuideAnchorTree, eGuideAnchorCount> GuideAnchorTrees;

void
buildGuideAnchors(const GeoDetail& detail,
                  GuideAnchorEnum kind,
                  GuideAnchorTree* tree)
{
    tree->built = true;
    std::vector<GuideAnchor>& anchors = tree->anchors;
    const auto add = [&anchors](const std::array<double, 3>& p,
                                GeoIndex index,
                                GeoOffset offset,
                                GeoOffset vertex) {
        GuideAnchor a;
        for (int axis = 0; axis < 3; ++axis) {
            a.position[axis] = float(p[axis]);
            // A position that is not finite is never near the pointer, so needs no anchor.
            if (!std::isfinite(a.position[axis])) {
                return;
            }
        }
        a.index = index;
        a.offset = offset;
        a.vertex = vertex;
        anchors.push_back(a);
    };
    if (kind == eGuideAnchorPoints) {
        detail.pointMap().forEachLive([&](GeoIndex index, GeoOffset offset) { add(detail.pointPosition(offset), index, offset, -1); });
    } else {
        detail.primitiveMap().forEachLive([&](GeoIndex index, GeoOffset primitive) {
            const GeoVertexRange vertices = detail.primitiveVertices(primitive);
            if (kind == eGuideAnchorVertexPoints) {
                for (GeoOffset i = 0; i < vertices.count; ++i) {
                    add(detail.pointPosition(detail.vertexPoint(vertices.start + i)), index, primitive, i);
                }

                return;
            }
            if (geoPrimitiveIsPacked(detail.primitiveType(primitive)) || (vertices.count <= 0)) {
                return;
            }
            const std::array<double, 3> centre = primitiveCentre(detail, vertices);
            if (kind == eGuideAnchorPrimitiveCentres) {
                add(centre, index, primitive, -1);

                return;
            }
            for (GeoOffset i = 0; i < vertices.count; ++i) {
                add(inset(detail.pointPosition(detail.vertexPoint(vertices.start + i)), centre), index, primitive, i);
            }
        });
    }
    if (!anchors.empty()) {
        tree->nodes.resize(1);
        buildSpatialNode(anchors, 0, anchors.size(), [](const GuideAnchor& a) { return a.position; }, 0, 0, &tree->nodes);
    }
} // buildGuideAnchors

/**
 * @brief Adds to the guides @p collector wants the components of @p detail near the pointer,
 * found through @p trees, in the order collectMarkerGuides() would add them.
 **/
void
collectNearMarkerGuides(const GeoDetail& detail,
                        const MarkerContext& ctx,
                        const GuideCollector& collector,
                        GuideAnchorTrees* trees)
{
    if (!ctx.pointer || (ctx.width <= 0) || (ctx.height <= 0)) {
        return;
    }
    std::array<std::vector<const GuideAnchor*>, eGuideAnchorCount> found;
    std::array<bool, eGuideAnchorCount> queried {};
    const auto near = [&](GuideAnchorEnum kind) -> const std::vector<const GuideAnchor*>& {
        if (queried[kind]) {
            return found[kind];
        }
        queried[kind] = true;
        GuideAnchorTree& tree = (*trees)[kind];
        if (!tree.built) {
            buildGuideAnchors(detail, kind, &tree);
        }
        if (tree.nodes.empty()) {
            return found[kind];
        }
        std::vector<std::pair<std::size_t, std::size_t>> runs;
        spatialLeaves(tree.nodes, 0, [&ctx](const SpatialNode& n) { return boxNearPointer(n.min, n.max, ctx.view, ctx.width, ctx.height, ctx.pointerX, ctx.pointerY, false); }, &runs);
        for (const std::pair<std::size_t, std::size_t>& run : runs) {
            for (std::size_t i = run.first; i < run.second; ++i) {
                found[kind].push_back(&tree.anchors[i]);
            }
        }
        std::sort(found[kind].begin(), found[kind].end(), [](const GuideAnchor* a, const GuideAnchor* b) {
            return (a->index < b->index) || ((a->index == b->index) && (a->vertex < b->vertex));
        });

        return found[kind];
    };
    if (collector.wants(eGuidePointMarkers)) {
        for (const GuideAnchor* a : near(eGuideAnchorPoints)) {
            collector.pointMarker(a->index, a->offset);
        }
    }
    if (collector.wants(eGuideNormals)) {
        if (collector.pointN) {
            for (const GuideAnchor* a : near(eGuideAnchorPoints)) {
                collector.pointNormal(a->index, a->offset);
            }
        } else if (collector.vertexN) {
            for (const GuideAnchor* a : near(eGuideAnchorVertexPoints)) {
                collector.vertexNormal(a->index, detail.primitiveVertices(a->offset).start + a->vertex);
            }
        }
    }
    if (collector.wants(eGuideVertexMarkers)) {
        for (const GuideAnchor* a : near(eGuideAnchorVertexInsets)) {
            const GeoVertexRange vertices = detail.primitiveVertices(a->offset);
            collector.vertexMarker(ctx.primitiveSelected(a->index), primitiveCentre(detail, vertices), vertices.start + a->vertex);
        }
    }
    const std::array<bool, eGuideCount> faces { false, false, false, collector.wants(eGuidePrimitiveNormals),
                                                collector.wants(eGuideHulls), collector.wants(eGuideBackfaces) };
    if (std::find(faces.begin(), faces.end(), true) != faces.end()) {
        for (const GuideAnchor* a : near(eGuideAnchorPrimitiveCentres)) {
            collector.primitive(a->index, a->offset, faces);
        }
    }
} // collectNearMarkerGuides

void
collectExtraGuides(const GeoDetail& detail,
                   const GeoDisplayOptions& options,
                   bool highlight,
                   bool packed,
                   ExtraGuides* guides)
{
    const GeoIndexMap& points = detail.pointMap();
    const GeoIndexMap& primitives = detail.primitiveMap();
    if (highlight) {
        guides->highlights.resize(options.highlightGroups.size());
        for (std::size_t g = 0; g < options.highlightGroups.size(); ++g) {
            const GeoHighlightGroup& highlighted = options.highlightGroups[g];
            HighlightGuides& out = guides->highlights[g];
            switch (highlighted.type) {
            case eGeoComponentPoints:
                if (const GeoElementGroup* group = detail.findGroup(eGeoAttribClassPoint, highlighted.name)) {
                    group->forEachLiveMember(points, [&](GeoIndex, GeoOffset offset) {
                        out.points.push_back(toVec(detail.pointPosition(offset)));
                    });
                }
                break;
            case eGeoComponentEdges:
                if (const GeoEdgeGroup* group = detail.findEdgeGroup(highlighted.name)) {
                    for (const GeoEdge& edge : group->edges()) {
                        if (points.isLive(edge.p0) && points.isLive(edge.p1)) {
                            addSegment(&out.edges, toVec(detail.pointPosition(edge.p0)), toVec(detail.pointPosition(edge.p1)));
                        }
                    }
                }
                break;
            case eGeoComponentPrimitives:
                if (const GeoElementGroup* group = detail.findGroup(eGeoAttribClassPrimitive, highlighted.name)) {
                    group->forEachLiveMember(primitives, [&](GeoIndex, GeoOffset primitive) {
                        const GeoPrimitiveTypeEnum type = detail.primitiveType(primitive);
                        if (geoPrimitiveIsPacked(type)) {
                            addBox(&out.edges, geoPackedWorldBounds(detail, primitive));

                            return;
                        }
                        if (type == eGeoPrimitiveVDB) {
                            const GeoBounds bounds = geoVDBBounds(detail, primitive);
                            if (!(bounds == GeoBounds())) {
                                addBox(&out.edges, bounds);
                            }

                            return;
                        }
                        const GeoVertexRange vertices = detail.primitiveVertices(primitive);
                        const GeoOffset edges = (type == eGeoPrimitivePolygon) ? vertices.count : vertices.count - 1;
                        for (GeoOffset i = 0; i < edges; ++i) {
                            const GeoOffset a = detail.vertexPoint(vertices.start + i);
                            const GeoOffset b = detail.vertexPoint(vertices.start + ((i + 1) % vertices.count));
                            addSegment(&out.edges, toVec(detail.pointPosition(a)), toVec(detail.pointPosition(b)));
                        }
                    });
                }
                break;
            case eGeoComponentObjects:
                break;
            }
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
        set.roots.push_back(set.nodes.size());
        set.nodes.emplace_back();
        buildSpatialNode(set.anchors, c.begin, c.end, [](const LabelAnchor& a) { return a.position; }, 0, set.roots.back(), &set.nodes);
    }

    return set;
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

// Points with a colour each.
void
authorColouredPoints(const SdfLayerHandle& layer,
                     const SdfPrimSpecHandle& root,
                     const char* name,
                     const VtVec3fArray& points,
                     const VtVec3fArray& colours,
                     float width)
{
    const SdfPrimSpecHandle prim = ensurePrim(layer, root, name, "Points");
    if (!prim) {
        return;
    }
    setAttribute(prim, "purpose", SdfValueTypeNames->Token, VtValue(TfToken("guide")), SdfVariabilityUniform);
    setAttribute(prim, "points", SdfValueTypeNames->Point3fArray, VtValue(points));
    setAttribute(prim, "widths", SdfValueTypeNames->FloatArray, VtValue(VtFloatArray(1, width)), SdfVariabilityVarying, true);
    const char* colourName = "primvars:displayColor";
    if (!layer->GetAttributeAtPath(prim->GetPath().AppendProperty(TfToken(colourName)))) {
        const SdfAttributeSpecHandle attribute = SdfAttributeSpec::New(prim, colourName, SdfValueTypeNames->Color3fArray);
        if (attribute) {
            attribute->SetInfo(TfToken("interpolation"), VtValue(TfToken("vertex")));
        }
    }
    setAttribute(prim, colourName, SdfValueTypeNames->Color3fArray, VtValue(colours));
}

// The falloff guide's points and colours, for the points of @p weights in @p detail.
void
collectFalloffGuide(const GeoDetail& detail,
                    const std::vector<std::pair<GeoIndex, float>>& weights,
                    VtVec3fArray* points,
                    VtVec3fArray* colours)
{
    for (const auto& [point, weight] : weights) {
        const GeoOffset o = ((point >= 0) && (point < detail.pointCount())) ? detail.pointMap().offsetFromIndex(point) : GeoOffset(-1);
        if (o < 0) {
            continue;
        }
        const float w = std::clamp(weight, 0.f, 1.f);
        points->push_back(toVec(detail.pointPosition(o)));
        colours->push_back(kNoFalloffColour * (1.f - w) + kSelectionColour * w);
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
            const int bucket = ctx.labelBucket(selected);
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
            (*anchors)[eLabelPrimitiveNumbers][ctx.labelBucket(selected)].push_back(makeAnchor(centre, index));
        }
        if ((!owed[eLabelVertexNumbers] && !vertexUVs) || geoPrimitiveIsPacked(detail.primitiveType(primitive))) {
            return;
        }
        for (GeoOffset i = 0; i < vertices.count; ++i) {
            const GeoOffset vertex = vertices.start + i;
            const GeoOffset point = detail.vertexPoint(vertex);
            const bool vertexSelected = selected || ctx.pointSelected(points.indexFromOffset(point));
            const int bucket = ctx.labelBucket(vertexSelected);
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
    for (std::size_t c = 0; c < set.cells.size(); ++c) {
        const LabelCell& cell = set.cells[c];
        if (!boxInView(cell.min, cell.max, m)) {
            continue;
        }
        if (!pointer) {
            ranges.emplace_back(cell.begin, cell.end);
            continue;
        }
        spatialLeaves(set.nodes, set.roots[c], [&](const SpatialNode& n) { return boxInView(n.min, n.max, m) && boxNearPointer(n.min, n.max, m, width, height, pointer->x, pointer->y, true); }, &ranges);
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

// The picked points, which the point guide drawn over the markers holds in this order, the
// picked edges as segments, and the bounds of the picked packed primitives. Storm only draws an
// edge selection on a wireframe, so a shaded view would show none of the picked edges.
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
    } else if (selection.type == eGeoComponentEdges) {
        const GeoIndexMap& points = detail.pointMap();
        for (const GeoEdge& edge : selection.edges) {
            const GeoOffset a = points.offsetFromIndex(edge.p0);
            const GeoOffset b = points.offsetFromIndex(edge.p1);
            if ((a >= 0) && (b >= 0)) {
                addSegment(&guides->selectedEdges, toVec(detail.pointPosition(a)), toVec(detail.pointPosition(b)));
            }
        }
    }
}

// Every edge of detail once, as segments, however many primitives share it.
void
collectEdgeMarkers(const GeoDetail& detail,
                   VtVec3fArray* lines)
{
    std::vector<GeoEdge> edges;
    geoForEachEdge(detail, [&edges](const GeoEdge& edge, GeoOffset) {
        edges.push_back(edge);
    });
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    lines->reserve(edges.size() * 2);
    for (const GeoEdge& edge : edges) {
        addSegment(lines, toVec(detail.pointPosition(edge.p0)), toVec(detail.pointPosition(edge.p1)));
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
 * @brief What a marker guide is built from besides the details and the pointer, so that it is
 * rebuilt only when that changes: a size alone changes its width, never its points. The pointer
 * moving rebuilds only its buckets shown near the pointer, as guideNearPointer() tells.
 **/
std::vector<double>
guideKey(MarkerGuideEnum guide,
         const MarkerContext& ctx,
         bool markAllPoints,
         U64 selectionVersion)
{
    const ViewerMarkerEnum marker = kMarkerGuides[guide].marker;
    std::vector<double> key { (markAllPoints && (guide == eGuidePointMarkers)) ? 1. : 0., ctx.split ? 1. : 0. };
    bool shown = false, selection = ctx.split;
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
        }
    }
    if (shown && selection) {
        key.push_back(double(selectionVersion));
    }

    return key;
}

// Whether the guide's @p bucket holds components shown only near the pointer.
bool
guideNearPointer(MarkerGuideEnum guide,
                 int bucket,
                 const MarkerContext& ctx,
                 bool markAllPoints)
{
    const ViewerMarkerEnum marker = kMarkerGuides[guide].marker;
    const ViewerMarkerSettings& s = *ctx.settings[bucket];
    if ((markAllPoints && (guide == eGuidePointMarkers)) || ((bucket == 1) && !ctx.split)) {
        return false;
    }

    return s.shown[marker] && (s.visibility[marker] == eViewerMarkerVisibilityNearPointer);
}

std::vector<double>
labelKey(LabelKindEnum kind,
         const MarkerContext& ctx,
         U64 selectionVersion)
{
    const ViewerMarkerEnum marker = kLabelKinds[kind].marker;
    std::vector<double> key { ctx.split ? 1. : 0. };
    bool shown = false, selection = ctx.split;
    for (int bucket = 0; bucket < kBucketCount; ++bucket) {
        const ViewerMarkerSettings& s = *ctx.settings[bucket];
        const bool selectedOnly = (s.visibility[marker] == eViewerMarkerVisibilitySelectedOnly);
        key.push_back(s.shown[marker] ? 1. : 0.);
        key.push_back(selectedOnly ? 1. : 0.);
        shown = shown || s.shown[marker];
        selection = selection || (s.shown[marker] && selectedOnly);
    }
    // Only labels kept by category or shown on the selected components alone change with a pick.
    if (shown && selection) {
        key.push_back(double(selectionVersion));
    }

    return key;
}

// A volume shown as the isosurface of its level sets.
struct SdfSurface {
    SdfPath path;
    // One per level set, in primitive order, once every one is meshed; empty before.
    std::vector<GeoVDBDisplayMeshConstPtr> meshes;
    bool ready = true;
    GeoBounds bounds;
};

// The volumes of @p converts shown as isosurfaces at @p adaptivity, and the meshes they lack. A
// fog volume among a volume's grids keeps it a volume: that is the grid a volume is drawn from.
void
collectSdfSurfaces(const std::vector<std::shared_ptr<const GeoUsdConvert>>& converts,
                   double adaptivity,
                   GeoVDBDisplayMesher& mesher,
                   std::vector<SdfSurface>* surfaces,
                   std::vector<GeoVDBDisplayMesher::Request>* requests)
{
    for (const std::shared_ptr<const GeoUsdConvert>& convert : converts) {
        const GeoDetail& detail = *convert->detail();
        for (std::size_t partition = 0; partition < convert->partitionCount(); ++partition) {
            if (convert->partitionKind(partition) != eGeoUsdPrimVolume) {
                continue;
            }
            std::vector<std::pair<GeoOffset, GeoVDBGridConstPtr>> levelSets;
            bool fog = false;
            for (std::size_t offset : convert->partitionPrimitives(partition)) {
                const GeoVDBGridConstPtr& grid = geoVDB(detail, GeoOffset(offset));
                if (!grid || !grid->grid()) {
                    continue;
                }
                if (geoVDBIsFogVolume(*grid->grid())) {
                    fog = true;
                    break;
                }
                if (geoVDBDisplaysAsSurface(*grid->grid())) {
                    levelSets.emplace_back(GeoOffset(offset), grid);
                }
            }
            if (fog || levelSets.empty()) {
                continue;
            }
            SdfSurface surface;
            surface.path = convert->partitionPath(partition);
            bool hasBounds = false;
            for (const std::pair<GeoOffset, GeoVDBGridConstPtr>& levelSet : levelSets) {
                const double a = geoVDBDisplayAdaptivity(*levelSet.second->grid(), adaptivity);
                if (GeoVDBDisplayMeshConstPtr mesh = mesher.find(*levelSet.second, a)) {
                    surface.meshes.push_back(std::move(mesh));
                } else {
                    surface.ready = false;
                    requests->push_back(GeoVDBDisplayMesher::Request { levelSet.second, a });
                }
                const GeoBounds b = geoVDBBounds(detail, levelSet.first);
                if (!(b == GeoBounds())) {
                    surface.bounds = hasBounds ? geoUnionBounds(surface.bounds, b) : b;
                    hasBounds = true;
                }
            }
            if (!surface.ready) {
                surface.meshes.clear();
            }
            surfaces->push_back(std::move(surface));
        }
    }
}

void
authorSurface(const SdfPrimSpecHandle& prim,
              const std::vector<GeoVDBDisplayMeshConstPtr>& meshes)
{
    VtVec3fArray points, normals;
    VtIntArray counts, indices;
    GfRange3f extent;
    for (const GeoVDBDisplayMeshConstPtr& mesh : meshes) {
        const int base = int(points.size());
        const std::size_t pointCount = mesh->points.size() / 3;
        for (std::size_t i = 0; i < pointCount; ++i) {
            const GfVec3f p(mesh->points[i * 3], mesh->points[i * 3 + 1], mesh->points[i * 3 + 2]);
            points.push_back(p);
            extent.UnionWith(p);
            normals.push_back(GfVec3f(mesh->normals[i * 3], mesh->normals[i * 3 + 1], mesh->normals[i * 3 + 2]));
        }
        counts.insert(counts.end(), mesh->faceVertexCounts.begin(), mesh->faceVertexCounts.end());
        for (int index : mesh->faceVertexIndices) {
            indices.push_back(base + index);
        }
    }
    VtVec3fArray bounds(2, GfVec3f(0.f));
    if (!extent.IsEmpty()) {
        bounds[0] = extent.GetMin();
        bounds[1] = extent.GetMax();
    }
    setAttribute(prim, "subdivisionScheme", SdfValueTypeNames->Token, VtValue(TfToken("none")), SdfVariabilityUniform);
    setAttribute(prim, "points", SdfValueTypeNames->Point3fArray, VtValue(points));
    setAttribute(prim, "normals", SdfValueTypeNames->Normal3fArray, VtValue(normals));
    setAttribute(prim, "faceVertexCounts", SdfValueTypeNames->IntArray, VtValue(counts));
    setAttribute(prim, "faceVertexIndices", SdfValueTypeNames->IntArray, VtValue(indices));
    setAttribute(prim, "extent", SdfValueTypeNames->Float3Array, VtValue(bounds));
}

// Removes the over at @p path and the ancestors it leaves empty.
void
removeSurface(const SdfLayerHandle& layer,
              const SdfPath& path)
{
    SdfPrimSpecHandle prim = layer->GetPrimAtPath(path);
    while (prim && (prim != layer->GetPseudoRoot())) {
        const SdfPrimSpecHandle parent = prim->GetRealNameParent();
        if (!parent) {
            break;
        }
        parent->RemoveNameChild(prim);
        if ((parent == layer->GetPseudoRoot()) || (parent->GetSpecifier() != SdfSpecifierOver) || !parent->GetNameChildren().empty()
            || !parent->GetProperties().empty() || !parent->GetTypeName().IsEmpty()) {
            break;
        }
        prim = parent;
    }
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
    std::vector<std::pair<GeoIndex, float>> falloff;
    U64 falloffVersion = 0;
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
    std::shared_ptr<const SceneOverlayLines> overlay;
    std::vector<std::pair<std::string, GeoDetailConstPtr>> nodeGuides;
    U64 nodeGuideVersion = 0;
    std::map<std::string, GeoGuideSummary> nodeGuideSummary;
    std::string nodeGuideLayerIdentifier;

    std::atomic<bool> staged { false };
    std::atomic<U64> refreshes { 0 };
    std::atomic<U64> refreshResyncs { 0 };
    std::atomic<int> refreshFrame { 0 };
    std::atomic<bool> hasRefreshFrame { false };
    std::atomic<U64> authoredPointerVersion { 0 };
    std::atomic<bool> nodeGuidesStaged { false };
    // Whether the node guides are authored with guide purpose: only while viewer geometry turns
    // guide purpose on, as over any other stage it would also draw the stage's own guides.
    std::atomic<bool> nodeGuidesGuidePurpose { false };
    std::atomic<U64> authoredNodeGuideVersion { 0 };

    // The syncing thread's. converts holds the details authoredDetails names alive, so a pointer
    // equal to one of them is that detail.
    SdfLayerRefPtr guideLayer;
    SdfLayerRefPtr nodeGuideLayer;
    ScenePayload stagedSource;
    bool authored = false;
    std::vector<const GeoDetail*> authoredDetails;
    GeoDisplayOptions authoredOptions;
    U64 authoredComponentVersion = 0;
    U64 authoredFalloffVersion = 0;
    bool authoredEdgeMarkers = false;
    std::array<std::vector<double>, eGuideCount> authoredGuideKeys;
    std::array<std::vector<double>, eLabelCount> authoredLabelKeys;
    // Per detail of authoredDetails, what its guides near the pointer are found through.
    std::vector<GuideAnchorTrees> guideAnchors;
    std::map<std::string, GeoGuideSummary> summary;
    // The guides' widths, sized by the details' bounds, which only a drawn guide needs.
    bool widthsValid = false;
    float markerWidth = 0.f;
    float lineWidth = 0.f;
    // The meshes each volume shown as an isosurface was last authored with, empty while it waits
    // for its first: what the over at each path holds.
    std::map<SdfPath, std::vector<GeoVDBDisplayMeshConstPtr>> authoredSurfaces;
    // The mesher's landed count the surfaces were last collected at.
    std::atomic<U64> surfacesLanded { 0 };
    std::atomic<int> sdfSurfaces { 0 };
    std::atomic<int> sdfPending { 0 };

    // Last, so its thread stops before anything its listener reaches goes.
    GeoVDBDisplayMesher mesher;

    bool nearPointerOwed() const
    {
        return usesNearPointer(options.markers, false) && (pointerVersion != authoredPointerVersion);
    }

    bool nodeGuidesOwed() const
    {
        if (!nodeGuidesStaged || !nodeGuideLayer) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex);

        return nodeGuideVersion != authoredNodeGuideVersion;
    }

    // Authors the node guides into their layer when they changed since last; true if it did.
    bool authorNodeGuides();
};

bool
GeoDisplay::Implementation::authorNodeGuides()
{
    if (!nodeGuidesStaged || !nodeGuideLayer) {
        return false;
    }
    std::vector<std::pair<std::string, GeoDetailConstPtr>> guides;
    U64 version;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (nodeGuideVersion == authoredNodeGuideVersion) {
            return false;
        }
        guides = nodeGuides;
        version = nodeGuideVersion;
    }
    std::map<std::string, GeoGuideSummary> authored;
    {
        SdfChangeBlock block;
        const SdfLayerHandle layer = nodeGuideLayer;
        layer->Clear();
        const SdfPath rootPath = SdfPath::AbsoluteRootPath().AppendChild(TfToken(kNodeGuideRootName));
        const TfToken guidePurpose("guide");
        const bool purposed = nodeGuidesGuidePurpose;
        for (std::size_t i = 0; i < guides.size(); ++i) {
            const GeoDetailConstPtr& detail = guides[i].second;
            if (!detail) {
                continue;
            }
            GeoUsdConvertOptions convertOptions;
            convertOptions.rootPath = rootPath.AppendChild(TfToken("Guide" + std::to_string(i)));
            const GeoUsdConvert convert(detail, convertOptions);
            std::string error;
            if (!convert.author(layer, UsdTimeCode::Default(), &error)) {
                continue;
            }
            // Purpose is set on each prim drawn as well as on the roots: what the view draws as a
            // guide must not depend on how the conversion types the prims between them.
            std::vector<SdfPath> paths;
            if (purposed) {
                paths.push_back(convertOptions.rootPath);
                for (std::size_t partition = 0; partition < convert.partitionCount(); ++partition) {
                    paths.push_back(convert.partitionPath(partition));
                }
            }
            for (const SdfPath& path : paths) {
                const SdfPrimSpecHandle prim = layer->GetPrimAtPath(path);
                if (prim) {
                    setAttribute(prim, "purpose", SdfValueTypeNames->Token, VtValue(guidePurpose), SdfVariabilityUniform);
                }
            }
            GeoGuideSummary& entry = authored["NodeGuide:" + guides[i].first];
            entry.count += (int)detail->pointCount();
            entry.version = version;
        }
        SdfPrimSpecHandle root = layer->GetPrimAtPath(rootPath);
        if (!root) {
            root = SdfPrimSpec::New(layer->GetPseudoRoot(), kNodeGuideRootName, SdfSpecifierDef, "Scope");
        }
        if (root) {
            root->SetTypeName("Scope");
            if (purposed) {
                setAttribute(root, "purpose", SdfValueTypeNames->Token, VtValue(guidePurpose), SdfVariabilityUniform);
            }
        }
    }
    authoredNodeGuideVersion = version;
    {
        std::lock_guard<std::mutex> lock(mutex);
        nodeGuideSummary.swap(authored);
    }

    return true;
} // GeoDisplay::Implementation::authorNodeGuides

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
    bool nodeGuides;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        nodeGuides = !_imp->nodeGuides.empty();
    }
    const bool geometry = !GeoViewerLayer::findLayers(payload).empty();
    // Stacked whenever geometry is viewed, so that guides coming and going only edit the layer.
    if ((geometry || nodeGuides) && !payload.isEmpty()) {
        if (!_imp->nodeGuideLayer) {
            _imp->nodeGuideLayer = SdfLayer::CreateAnonymous("natron-node-guides");
            std::lock_guard<std::mutex> lock(_imp->mutex);
            _imp->nodeGuideLayerIdentifier = _imp->nodeGuideLayer->GetIdentifier();
        }
        _imp->nodeGuidesStaged = true;
        if (_imp->nodeGuidesGuidePurpose.exchange(geometry) != geometry) {
            std::lock_guard<std::mutex> lock(_imp->mutex);
            _imp->authoredNodeGuideVersion = ~U64(0);
        }
    } else if (_imp->nodeGuidesStaged.exchange(false)) {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        _imp->nodeGuideSummary.clear();
        // Authored afresh once staged again, which brings the summary back.
        _imp->authoredNodeGuideVersion = ~U64(0);
    }
    const ScenePayload staged = stagedGeometryPayload(payload, geometry);

    return _imp->nodeGuidesStaged ? SceneOps::appendLayer(staged, _imp->nodeGuideLayer, kNodeGuideLayerHash) : staged;
}

ScenePayload
GeoDisplay::stagedGeometryPayload(const ScenePayload& payload,
                                  bool geometry)
{
    if (!geometry) {
        if (_imp->staged.exchange(false)) {
            _imp->stagedSource = ScenePayload();
            _imp->authored = false;
            _imp->authoredDetails.clear();
            _imp->guideAnchors.clear();
            _imp->summary.clear();
            _imp->widthsValid = false;
            std::lock_guard<std::mutex> lock(_imp->mutex);
            _imp->converts.clear();
            _imp->selectedPoints.clear();
            _imp->labels = LabelSets();
            _imp->guideSummary.clear();
            _imp->mesher.request(std::vector<GeoVDBDisplayMesher::Request>());
            _imp->sdfSurfaces = 0;
            _imp->sdfPending = 0;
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
    if (_imp->nodeGuidesOwed()) {
        return true;
    }
    if (!_imp->staged || !_imp->guideLayer) {
        return false;
    }
    if (!_imp->authored) {
        return true;
    }
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        if (!(_imp->options == _imp->authoredOptions) || (_imp->componentVersion != _imp->authoredComponentVersion)
            || (_imp->falloffVersion != _imp->authoredFalloffVersion) || _imp->nearPointerOwed()) {
            return true;
        }
    }
    if ((_imp->sdfPending > 0) && (_imp->mesher.getLandedCount() != _imp->surfacesLanded)) {
        return true;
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
    const bool nodeGuidesEdited = _imp->authorNodeGuides();
    if (!_imp->staged || !_imp->guideLayer) {
        return nodeGuidesEdited;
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
    std::vector<std::pair<GeoIndex, float>> falloff;
    U64 falloffVersion;
    U64 pointerVersion;
    MarkerContext ctx;
    bool convertsChanged = false;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        options = _imp->options;
        componentMode = _imp->componentMode;
        componentSelection = _imp->componentSelection;
        componentVersion = _imp->componentVersion;
        falloff = _imp->falloff;
        falloffVersion = _imp->falloffVersion;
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
    const bool markAllEdges = (componentMode == eGeoComponentEdges) && single;

    // Each guide and label set is rebuilt only for a change of what it is drawn from: a pick
    // touches the selection's guides and only those markers and labels kept by category or shown
    // on the selected components alone, which on a dense mesh leaves every other point's marker
    // and label as it is. The pointer moving rebuilds only the guides shown near it, from the
    // components near it.
    const bool detailsChanged = !_imp->authored || (details != _imp->authoredDetails);
    const bool pointerMoved = (pointerVersion != _imp->authoredPointerVersion);
    std::array<bool, eGuideCount> guideOwed;
    GuideBuckets nearOwed {};
    std::array<std::vector<double>, eGuideCount> guideKeys;
    bool anyGuideOwed = false, anyNearOwed = false, anyGuideShown = markAllPoints || markAllEdges;
    for (int g = 0; g < eGuideCount; ++g) {
        guideKeys[g] = guideKey(MarkerGuideEnum(g), ctx, markAllPoints, componentVersion);
        guideOwed[g] = detailsChanged || (guideKeys[g] != _imp->authoredGuideKeys[g]);
        for (int bucket = 0; bucket < kBucketCount; ++bucket) {
            nearOwed[g][bucket] = !guideOwed[g] && pointerMoved && guideNearPointer(MarkerGuideEnum(g), bucket, ctx, markAllPoints);
            anyNearOwed = anyNearOwed || nearOwed[g][bucket];
        }
        anyGuideOwed = anyGuideOwed || guideOwed[g] || anyNearOwed;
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
    const bool highlightOwed = detailsChanged || (options.highlightGroups != _imp->authoredOptions.highlightGroups);
    const bool selectionOwed = detailsChanged || (componentVersion != _imp->authoredComponentVersion);
    const bool falloffOwed = (detailsChanged && !falloff.empty()) || (falloffVersion != _imp->authoredFalloffVersion);
    const bool edgeMarkersOwed = detailsChanged || (markAllEdges != _imp->authoredEdgeMarkers);
    // Read before the meshes are looked up, so one landing after that brings another edit.
    const U64 landed = _imp->mesher.getLandedCount();
    const bool surfacesOwed = detailsChanged || (options.sdfAdaptivity != _imp->authoredOptions.sdfAdaptivity)
        || ((_imp->sdfPending > 0) && (landed != _imp->surfacesLanded));
    const bool optionsChanged = !(options == _imp->authoredOptions);
    _imp->authoredOptions = options;
    _imp->authoredComponentVersion = componentVersion;
    _imp->authoredFalloffVersion = falloffVersion;
    _imp->authoredPointerVersion = pointerVersion;
    if (!anyGuideOwed && !anyLabelOwed && !highlightOwed && !selectionOwed && !falloffOwed && !edgeMarkersOwed && !convertsChanged && !optionsChanged
        && !surfacesOwed) {
        return edited || nodeGuidesEdited;
    }

    bool packed = false;
    for (const std::shared_ptr<const GeoUsdConvert>& convert : converts) {
        packed = packed || hasPackedUSD(*convert->detail());
    }
    VtVec3fArray falloffPoints, falloffColours;
    if (falloffOwed && (converts.size() == 1)) {
        collectFalloffGuide(*converts.front()->detail(), falloff, &falloffPoints, &falloffColours);
    }
    std::vector<SdfSurface> surfaces;
    VtVec3fArray sdfPendingBounds;
    if (surfacesOwed) {
        std::vector<GeoVDBDisplayMesher::Request> requests;
        collectSdfSurfaces(converts, options.sdfAdaptivity, _imp->mesher, &surfaces, &requests);
        // Also with none, which drops the meshing of what is no longer viewed.
        _imp->mesher.request(requests);
        for (const SdfSurface& surface : surfaces) {
            if (!surface.ready && !(surface.bounds == GeoBounds())) {
                addBox(&sdfPendingBounds, surface.bounds);
            }
        }
    }
    if (detailsChanged) {
        _imp->widthsValid = false;
        _imp->guideAnchors.clear();
    }
    // The bounds only size guides: playing a frame with none draws no pass over its points.
    const bool anyGuide = anyGuideShown || !options.highlightGroups.empty() || packed || !componentSelection.empty() || !falloffPoints.empty()
        || !sdfPendingBounds.empty();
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
    bool surfacesRenderChanged = false;

    std::array<bool, eGuideCount> guideBuilt;
    GuideBuckets fullBuilt {};
    bool anyBuilt = false;
    for (int g = 0; g < eGuideCount; ++g) {
        const ViewerMarkerEnum marker = kMarkerGuides[g].marker;
        const bool shown = displayed.shown[marker] || selected.shown[marker] || (markAllPoints && (g == eGuidePointMarkers));
        guideBuilt[g] = guideOwed[g] && shown;
        fullBuilt[g] = { guideBuilt[g], guideBuilt[g] };
        anyBuilt = anyBuilt || guideBuilt[g];
    }
    if (anyNearOwed) {
        _imp->guideAnchors.resize(details.size());
    }
    MarkerGuides guides;
    ExtraGuides extras;
    LabelSets labels;
    std::vector<GeoIndex> selectedPoints;
    {
        LabelAnchors anchors;
        for (std::size_t d = 0; d < converts.size(); ++d) {
            const GeoDetail& detail = *converts[d]->detail();
            if (anyBuilt) {
                collectMarkerGuides(detail, GuideCollector(detail, ctx, fullBuilt, markAllPoints, &guides));
            }
            if (anyNearOwed) {
                collectNearMarkerGuides(detail, ctx, GuideCollector(detail, ctx, nearOwed, markAllPoints, &guides), &_imp->guideAnchors[d]);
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
    VtVec3fArray edgeMarkers;
    if (edgeMarkersOwed && markAllEdges) {
        collectEdgeMarkers(*converts.front()->detail(), &edgeMarkers);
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
                    if (!guideOwed[g] && !nearOwed[g][bucket]) {
                        if (info.shape != eGuideShapeMesh) {
                            resized(root, name, width);
                        }
                        continue;
                    }
                    const GuideBuffer& buffer = guides[g][bucket];
                    // The point picks look the markers up by number, so they are authored even empty.
                    const bool keep = (g == eGuidePointMarkers) && markAllPoints && (bucket == 0);
                    if ((guideBuilt[g] || nearOwed[g][bucket]) && (keep || !buffer.points.empty())) {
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
                // A shorter list leaves the guides numbered past its end behind.
                std::vector<std::string> stale;
                for (const auto& entry : summary) {
                    for (const char* prefix : { kHighlightPointsName, kHighlightEdgesName }) {
                        const std::string p(prefix);
                        if ((entry.first.compare(0, p.size(), p) == 0) && (entry.first.size() > p.size())) {
                            const std::size_t index = std::size_t(std::strtoul(entry.first.c_str() + p.size(), nullptr, 10));
                            if (index >= options.highlightGroups.size()) {
                                stale.push_back(entry.first);
                            }
                        }
                    }
                }
                for (const std::string& name : stale) {
                    removed(root, name);
                }
                for (std::size_t g = 0; g < options.highlightGroups.size(); ++g) {
                    const std::array<float, 3>& c = options.highlightGroups[g].colour;
                    const GfVec3f colour(c[0], c[1], c[2]);
                    const std::string pointsName = kHighlightPointsName + std::to_string(g);
                    const std::string edgesName = kHighlightEdgesName + std::to_string(g);
                    const HighlightGuides empty;
                    const HighlightGuides& built = (g < extras.highlights.size()) ? extras.highlights[g] : empty;
                    if (!built.points.empty()) {
                        authorGuide(layer, root, pointsName.c_str(), false, built.points, highlightPoint, colour);
                        authored(pointsName, int(built.points.size()), highlightPoint);
                    } else {
                        removed(root, pointsName);
                    }
                    if (!built.edges.empty()) {
                        authorGuide(layer, root, edgesName.c_str(), true, built.edges, highlightLine, colour);
                        authored(edgesName, int(built.edges.size() / 2), highlightLine);
                    } else {
                        removed(root, edgesName);
                    }
                }
            } else {
                for (std::size_t g = 0; g < options.highlightGroups.size(); ++g) {
                    resized(root, kHighlightPointsName + std::to_string(g), highlightPoint);
                    resized(root, kHighlightEdgesName + std::to_string(g), highlightLine);
                }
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
            const float edgeLine = viewerMarkerLineWidth(displayed, lineWidth, false);
            if (edgeMarkersOwed) {
                if (!edgeMarkers.empty()) {
                    authorGuide(layer, root, kEdgeMarkersName, true, edgeMarkers, edgeLine, kEdgeMarkerColour);
                    authored(kEdgeMarkersName, int(edgeMarkers.size() / 2), edgeLine);
                } else {
                    removed(root, kEdgeMarkersName);
                }
            } else {
                resized(root, kEdgeMarkersName, edgeLine);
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
                if (!extras.selectedEdges.empty()) {
                    authorGuide(layer, root, kSelectedEdgesName, true, extras.selectedEdges, selectedLine, kSelectionColour);
                    authored(kSelectedEdgesName, int(extras.selectedEdges.size() / 2), selectedLine);
                } else {
                    removed(root, kSelectedEdgesName);
                }
            } else {
                resized(root, kSelectedPointsName, selectedPoint);
                resized(root, kSelectedPrimitivesName, selectedLine);
                resized(root, kSelectedEdgesName, selectedLine);
            }
            if (falloffOwed) {
                if (!falloffPoints.empty()) {
                    authorColouredPoints(layer, root, kFalloffPointsName, falloffPoints, falloffColours, markerWidth * 2.5f);
                } else {
                    removeGuide(root, kFalloffPointsName);
                }
            }
            const float pendingLine = viewerMarkerLineWidth(displayed, lineWidth, false);
            if (surfacesOwed) {
                if (!sdfPendingBounds.empty()) {
                    authorGuide(layer, root, kSdfPendingName, true, sdfPendingBounds, pendingLine, kSdfPendingColour);
                    authored(kSdfPendingName, int(sdfPendingBounds.size() / 2), pendingLine);
                } else {
                    removed(root, kSdfPendingName);
                }
            } else {
                resized(root, kSdfPendingName, pendingLine);
            }
        }
        if (surfacesOwed) {
            const TfToken meshType("Mesh");
            std::set<SdfPath> shown;
            int ready = 0, pending = 0;
            for (const SdfSurface& surface : surfaces) {
                shown.insert(surface.path);
                SdfPrimSpecHandle prim = SdfCreatePrimInLayer(layer, surface.path);
                if (!prim) {
                    continue;
                }
                // The type is the strongest opinion's: the over makes the volume a mesh here.
                if (prim->GetTypeName() != meshType) {
                    prim->SetTypeName(meshType);
                }
                const auto entry = _imp->authoredSurfaces.emplace(surface.path, std::vector<GeoVDBDisplayMeshConstPtr>());
                surfacesRenderChanged = surfacesRenderChanged || entry.second;
                // A volume waiting for new meshes keeps showing the ones it has.
                if (surface.ready && (entry.first->second != surface.meshes)) {
                    authorSurface(prim, surface.meshes);
                    entry.first->second = surface.meshes;
                    surfacesRenderChanged = true;
                }
                if (surface.ready) {
                    ++ready;
                } else {
                    ++pending;
                }
            }
            for (auto it = _imp->authoredSurfaces.begin(); it != _imp->authoredSurfaces.end();) {
                if (shown.count(it->first)) {
                    ++it;
                    continue;
                }
                removeSurface(layer, it->first);
                it = _imp->authoredSurfaces.erase(it);
                surfacesRenderChanged = true;
            }
            _imp->surfacesLanded = landed;
            _imp->sdfSurfaces = ready;
            _imp->sdfPending = pending;
        }
    }
    if (surfacesRenderChanged && renderChanged) {
        *renderChanged = true;
    }
    _imp->authored = true;
    _imp->authoredEdgeMarkers = markAllEdges;
    _imp->authoredDetails = details;
    _imp->authoredGuideKeys = guideKeys;
    _imp->authoredLabelKeys = labelKeys;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        _imp->converts.swap(converts);
        if (selectionOwed) {
            _imp->selectedPoints.swap(selectedPoints);
        }
        if (selectionOwed || optionsChanged) {
            // The stage draws curves one pixel wide whatever their widths: the selected edges
            // are drawn over it, wider than the hulls and the edge markers they lie on.
            std::shared_ptr<SceneOverlayLines> overlay = std::make_shared<SceneOverlayLines>();
            if (selectionOwed) {
                overlay->points.reserve(extras.selectedEdges.size());
                for (const GfVec3f& p : extras.selectedEdges) {
                    overlay->points.push_back({ p[0], p[1], p[2] });
                }
            } else if (_imp->overlay) {
                overlay->points = _imp->overlay->points;
            }
            overlay->colour = { kSelectionColour[0], kSelectionColour[1], kSelectionColour[2] };
            overlay->width = float(selected.lineSize) + kSelectedEdgeExtraPixels;
            _imp->overlay = std::move(overlay);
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

std::shared_ptr<const SceneOverlayLines>
GeoDisplay::overlayLines() const
{
    if (!_imp->staged) {
        return std::shared_ptr<const SceneOverlayLines>();
    }
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return _imp->overlay;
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
    std::map<std::string, GeoGuideSummary> summary = _imp->guideSummary;
    summary.insert(_imp->nodeGuideSummary.begin(), _imp->nodeGuideSummary.end());

    return summary;
}

bool
GeoDisplay::setNodeGuides(std::vector<std::pair<std::string, GeoDetailConstPtr>> guides)
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    if (guides == _imp->nodeGuides) {
        return false;
    }
    _imp->nodeGuides.swap(guides);
    ++_imp->nodeGuideVersion;

    return true;
}

bool
GeoDisplay::hasNodeGuideLayer() const
{
    return _imp->nodeGuidesStaged;
}

std::string
GeoDisplay::getNodeGuideLayerIdentifier() const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return _imp->nodeGuideLayerIdentifier;
}

bool
GeoDisplay::hasGeometry() const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return !_imp->converts.empty();
}

int
GeoDisplay::getSdfSurfaceCount() const
{
    return _imp->sdfSurfaces;
}

int
GeoDisplay::getSdfPendingCount() const
{
    return _imp->sdfPending;
}

void
GeoDisplay::setMeshListener(const std::function<void()>& listener)
{
    _imp->mesher.setListener(listener);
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
    // Picking points marks every point and picking edges draws every edge; any pick may move
    // components between categories.
    const bool markersChange = ((mode == eGeoComponentPoints) != (_imp->componentMode == eGeoComponentPoints))
        || ((mode == eGeoComponentEdges) != (_imp->componentMode == eGeoComponentEdges));
    const bool selectionChange = !(selection == _imp->componentSelection);
    _imp->componentMode = mode;
    _imp->componentSelection = selection;
    if (!markersChange && !selectionChange) {
        return false;
    }
    ++_imp->componentVersion;

    return true;
}

bool
GeoDisplay::setFalloff(std::vector<std::pair<GeoIndex, float>> weights)
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    if (weights == _imp->falloff) {
        return false;
    }
    _imp->falloff = std::move(weights);
    ++_imp->falloffVersion;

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
