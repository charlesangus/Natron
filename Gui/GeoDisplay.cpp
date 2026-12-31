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
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <QPointF>
#include <QString>
#include <QtConcurrentRun>

#include "Engine/Geo/GeoAttribRamp.h"
#include "Engine/Geo/GeoBezier.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/Geo/GeoPage.h"
#include "Engine/Geo/GeoUVView.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBConvert.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoSceneIndex.h"
#include "Engine/Nodes/Geometry/GeoSdfFileFormat.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Scene/LevelSetDisplay.h"
#include "Engine/Nodes/Scene/SceneDisplayOverrides.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Gui/SceneGuides.h"

#ifdef emit
#define NATRON_GEODISPLAY_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/range3d.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/imaging/hd/basisCurvesSchema.h>
#include <pxr/imaging/hd/basisCurvesTopologySchema.h>
#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/dataSourceLocator.h>
#include <pxr/imaging/hd/extentSchema.h>
#include <pxr/imaging/hd/meshSchema.h>
#include <pxr/imaging/hd/meshTopologySchema.h>
#include <pxr/imaging/hd/primOriginSchema.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/purposeSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/retainedSceneIndex.h>
#include <pxr/imaging/hd/sceneIndexObserver.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/xformSchema.h>
#include <pxr/usd/usdGeom/tokens.h>
#ifdef NATRON_GEODISPLAY_RESTORE_EMIT
#undef NATRON_GEODISPLAY_RESTORE_EMIT
#define emit
#endif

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
// Every prim drawn from the template detail is named with this prefix, which picks skip.
const char* const kTemplatePrefix = "Template";
const char* const kTemplateWireName = "TemplateWire";
const char* const kTemplateCurvesName = "TemplateCurves";
const char* const kTemplatePointsName = "TemplatePoints";
// Subdued and grey, so that the geometry viewed reads over the template beside it.
const GfVec3f kTemplateColour(0.5f, 0.52f, 0.56f);
// The template's primitives are read in runs of about this many, at most a few runs a thread.
const std::size_t kTemplateRunSize = 4096;
// Straight segments per span a template's Bezier curve is drawn with.
const int kTemplateBezierSamples = 16;

// The layer's content changes in place, so one hash stands for it whatever it holds.
const U64 kGuideLayerHash = 0x4e47656f44697370ULL;
const U64 kNodeGuideLayerHash = 0x4e4e6f6465477569ULL;
const char* const kNodeGuideRootName = "NatronNodeGuides";
const U64 kLevelSetLayerHash = 0x4e4c766c53657473ULL;

// The share a view scale must move by before the guides' widths follow it.
const double kViewScaleTolerance = 0.02;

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
    // The template's guides are drawn whole or not at all; only its labels follow the pointer.
    if (labels) {
        const ViewerMarkerSettings& templated = markers.resolved(eViewerMarkerCategoryTemplate);
        for (const LabelKindInfo& kind : kLabelKinds) {
            if (templated.shown[kind.marker] && (templated.visibility[kind.marker] == eViewerMarkerVisibilityNearPointer)) {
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
    // A visualiser's labels write the tuple of `tuple` values at row `number` of an anchor, in
    // the colour given; the other kinds leave these as they are.
    std::vector<double> values;
    int tuple = 0;
    int colour[3] = { 255, 255, 255 };
    bool nearPointer = false;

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
    // One colour per point, when the guide is not drawn in the one colour it is authored with.
    VtVec3fArray colours;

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

std::span<const GfVec3f>
asGfColours(const std::vector<GeoColour3>& colours)
{
    static_assert(sizeof(GeoColour3) == sizeof(GfVec3f) && alignof(GeoColour3) == alignof(GfVec3f),
                  "ramp colours are passed to USD without a copy");

    return std::span<const GfVec3f>(reinterpret_cast<const GfVec3f*>(colours.data()), colours.size());
}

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
       const GeoBounds& b,
       const GfMatrix4d& toWorld = GfMatrix4d(1.0))
{
    const bool identity = toWorld == GfMatrix4d(1.0);
    const auto corner = [&b, &toWorld, identity](int i) {
        const GfVec3d c((i & 1) ? b.max[0] : b.min[0], (i & 2) ? b.max[1] : b.min[1], (i & 4) ? b.max[2] : b.min[2]);

        return GfVec3f(identity ? c : toWorld.Transform(c));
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

// Fills the selected components of @p ctx from @p selection, whose settings are already set; an
// edge selection selects the points at its ends.
void
selectContext(const GeoComponentSelection& selection,
              MarkerContext* ctx)
{
    if ((selection.type == eGeoComponentPoints) || (selection.type == eGeoComponentPrimitives)) {
        ((selection.type == eGeoComponentPoints) ? ctx->selectedPoints : ctx->selectedPrimitives) = selection.elements;
    } else if (selection.type == eGeoComponentEdges) {
        for (const GeoEdge& edge : selection.edges) {
            ctx->selectedPoints.push_back(GeoIndex(edge.p0));
            ctx->selectedPoints.push_back(GeoIndex(edge.p1));
        }
    }
    std::sort(ctx->selectedPoints.begin(), ctx->selectedPoints.end());
    ctx->selectedPoints.erase(std::unique(ctx->selectedPoints.begin(), ctx->selectedPoints.end()), ctx->selectedPoints.end());
    std::sort(ctx->selectedPrimitives.begin(), ctx->selectedPrimitives.end());
    ctx->split = (!ctx->selectedPoints.empty() || !ctx->selectedPrimitives.empty()) && !(*ctx->settings[0] == *ctx->settings[1]);
}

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

/**
 * @brief Adds to @p anchors the labels @p owed asks for of @p detail laid out by its uv attribute
 * @p uvName, at (u, v, 0): point numbers, positions and uvs at each distinct corner uv of a point,
 * so a point split by a seam is labelled on each side, vertex numbers nudged from their corner
 * toward the face's uv centre, and primitive numbers at that centre. Only polygons are laid out
 * in uv, as the UV view draws them.
 **/
void
collectUVLabels(const GeoDetail& detail,
                const std::string& uvName,
                const MarkerContext& ctx,
                const std::array<bool, eLabelCount>& owed,
                LabelAnchors* anchors)
{
    bool onPoints = false;
    const GeoAttribute* uv = geoFindUVAttribute(detail, uvName, &onPoints);
    if (!uv) {
        return;
    }
    const GeoIndexMap& points = detail.pointMap();
    const bool pointKinds = owed[eLabelPointNumbers] || owed[eLabelPointPositions] || owed[eLabelPointUVs];
    std::set<std::tuple<GeoOffset, float, float>> seen;
    std::vector<std::array<double, 3>> corners;
    detail.primitiveMap().forEachLive([&](GeoIndex index, GeoOffset primitive) {
        if (detail.primitiveType(primitive) != eGeoPrimitivePolygon) {
            return;
        }
        const GeoVertexRange vertices = detail.primitiveVertices(primitive);
        if (vertices.count <= 0) {
            return;
        }
        corners.clear();
        std::array<double, 3> centre { 0., 0., 0. };
        for (GeoOffset i = 0; i < vertices.count; ++i) {
            const GeoOffset vertex = vertices.start + i;
            const GeoOffset element = onPoints ? detail.vertexPoint(vertex) : vertex;
            const std::array<double, 3> at { readComponent(*uv, element, 0), readComponent(*uv, element, 1), 0. };
            corners.push_back(at);
            centre[0] += at[0];
            centre[1] += at[1];
        }
        centre[0] /= double(vertices.count);
        centre[1] /= double(vertices.count);
        const bool selected = ctx.primitiveSelected(index);
        if (owed[eLabelPrimitiveNumbers] && ctx.labelled(eViewerMarkerPrimitiveNumbers, selected)) {
            (*anchors)[eLabelPrimitiveNumbers][ctx.labelBucket(selected)].push_back(makeAnchor(centre, index));
        }
        for (GeoOffset i = 0; i < vertices.count; ++i) {
            const std::array<double, 3>& at = corners[std::size_t(i)];
            const GeoOffset point = detail.vertexPoint(vertices.start + i);
            const GeoIndex pointIndex = points.indexFromOffset(point);
            const bool pointSelected = ctx.pointSelected(pointIndex);
            const bool vertexSelected = selected || pointSelected;
            if (owed[eLabelVertexNumbers] && ctx.labelled(eViewerMarkerVertexNumbers, vertexSelected)) {
                (*anchors)[eLabelVertexNumbers][ctx.labelBucket(vertexSelected)].push_back(makeAnchor(inset(at, centre), GeoIndex(i)));
            }
            if (!pointKinds || !seen.emplace(point, float(at[0]), float(at[1])).second) {
                continue;
            }
            const int bucket = ctx.labelBucket(pointSelected);
            if (owed[eLabelPointNumbers] && ctx.labelled(eViewerMarkerPointNumbers, pointSelected)) {
                (*anchors)[eLabelPointNumbers][bucket].push_back(makeAnchor(at, pointIndex));
            }
            if (owed[eLabelPointPositions] && ctx.labelled(eViewerMarkerPointPositions, pointSelected)) {
                const std::array<double, 3> p = detail.pointPosition(point);
                (*anchors)[eLabelPointPositions][bucket].push_back(makeAnchor(at, pointIndex, p[0], p[1], p[2]));
            }
            if (owed[eLabelPointUVs] && ctx.labelled(eViewerMarkerPointUVs, pointSelected)) {
                (*anchors)[eLabelPointUVs][bucket].push_back(makeAnchor(at, pointIndex, at[0], at[1]));
            }
        }
    });
} // collectUVLabels

// Every Marker visualiser prim is named with this prefix and the visualiser's place in the list.
const char* const kVisualiserPrefix = "Visualiser";
const char* const kVisualiserVectorsSuffix = "Vectors";
const char* const kVisualiserLabelKind = "visualiser";
// The elements a vector guide is built from in runs of about this many, at most a few runs a thread.
const std::size_t kVisualiserRunSize = 4096;

std::string
visualiserVectorsName(std::size_t index)
{
    return std::string(kVisualiserPrefix) + std::to_string(index) + kVisualiserVectorsSuffix;
}

/**
 * @brief What a Marker visualiser draws from, besides the detail: its own settings, the length
 * scale of its vectors, and the pick a label shown on the selected components follows. Entries
 * that draw nothing are left default, so an equal one is an unchanged drawing.
 **/
struct VisualiserState {
    bool drawn = false;
    GeoVisualiser visualiser;
    double vectorScale = 0.;
    U64 selection = 0;

    bool operator==(const VisualiserState&) const = default;
};

VisualiserState
visualiserState(const GeoVisualiser& visualiser,
                bool show,
                const ViewerMarkerSettings& displayed,
                U64 selectionVersion)
{
    VisualiserState state;
    if (!show || !visualiser.active || (visualiser.type != eGeoVisualiserMarker)) {
        return state;
    }
    state.drawn = true;
    state.visualiser = visualiser;
    state.visualiser.name.clear();
    if (visualiser.markerStyle == eGeoVisualiserMarkerVector) {
        state.vectorScale = displayed.vectorScale;
        state.visualiser.visibility = eViewerMarkerVisibilityAlways;
    } else if (visualiser.visibility == eViewerMarkerVisibilitySelectedOnly) {
        state.selection = selectionVersion;
    }

    return state;
}

// Whether a visualiser shows labels near the pointer.
bool
visualiserLabelsNearPointer(const std::vector<LabelSet>& sets)
{
    for (const LabelSet& set : sets) {
        if (set.nearPointer && !set.empty()) {
            return true;
        }
    }

    return false;
}

/**
 * @brief The elements of a detail that a visualiser's attribute is read on, in dense order: where
 * each is drawn (a point's position, a vertex's point, a primitive's centre) and the attribute's
 * tuple there. An element with no place has a NaN position.
 **/
struct VisualiserElements {
    GeoAttribClassEnum elementClass = eGeoAttribClassPoint;
    int tuple = 0;
    std::vector<float> positions;
    std::vector<double> values;
    // Per element, whether it is selected; filled only when asked for.
    std::vector<unsigned char> selected;

    std::size_t count() const
    {
        return positions.size() / 3;
    }
};

bool
resolveVisualiserClass(const GeoDetail& detail,
                       const GeoVisualiser& visualiser,
                       GeoAttribClassEnum* cls,
                       const GeoAttribute** attribute)
{
    static const GeoAttribClassEnum order[] = { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive, eGeoAttribClassDetail };
    switch (visualiser.attributeClass) {
    case eGeoVisualiserClassPoint:
        *cls = eGeoAttribClassPoint;
        break;
    case eGeoVisualiserClassVertex:
        *cls = eGeoAttribClassVertex;
        break;
    case eGeoVisualiserClassPrimitive:
        *cls = eGeoAttribClassPrimitive;
        break;
    case eGeoVisualiserClassDetail:
        *cls = eGeoAttribClassDetail;
        break;
    default:
        for (const GeoAttribClassEnum c : order) {
            if (detail.findAttribute(c, visualiser.attribute)) {
                *cls = c;
                *attribute = detail.findAttribute(c, visualiser.attribute);

                return true;
            }
        }

        return false;
    }
    *attribute = detail.findAttribute(*cls, visualiser.attribute);

    return *attribute != nullptr;
}

template <typename T>
void
readVisualiserTuple(const GeoAttribute& attribute,
                    std::size_t offset,
                    double* out)
{
    T buffer[GeoAttribute::kMaxTupleSize];
    const int n = attribute.tupleSize();
    attribute.getTuple<T>(offset, std::span<T>(buffer, std::size_t(n)));
    for (int i = 0; i < n; ++i) {
        out[i] = double(buffer[i]);
    }
}

void
readVisualiserValue(const GeoAttribute& attribute,
                    std::size_t offset,
                    double* out)
{
    switch (attribute.storage()) {
    case eGeoStorageInt32:
        readVisualiserTuple<std::int32_t>(attribute, offset, out);
        break;
    case eGeoStorageInt64:
        readVisualiserTuple<std::int64_t>(attribute, offset, out);
        break;
    case eGeoStorageFloat32:
        readVisualiserTuple<float>(attribute, offset, out);
        break;
    default:
        readVisualiserTuple<double>(attribute, offset, out);
        break;
    }
}

// False, with nothing drawn, for a missing, non-numeric or array attribute, and for one of the
// detail's, which sits on no element.
bool
collectVisualiserElements(const GeoDetail& detail,
                          const GeoVisualiser& visualiser,
                          const MarkerContext& ctx,
                          bool wantSelected,
                          VisualiserElements* elements)
{
    GeoAttribClassEnum cls = eGeoAttribClassPoint;
    const GeoAttribute* attribute = nullptr;
    if (!resolveVisualiserClass(detail, visualiser, &cls, &attribute) || (cls == eGeoAttribClassDetail)) {
        return false;
    }
    if ((attribute->storage() == eGeoStorageString) || (attribute->storage() == eGeoStorageDict) || attribute->isArray()) {
        return false;
    }
    const GeoIndexMap& map = detail.indexMap(cls);
    const GeoIndexMap& points = detail.pointMap();
    const std::size_t count = std::size_t(std::max<GeoIndex>(0, map.size()));
    const int tuple = attribute->tupleSize();
    elements->elementClass = cls;
    elements->tuple = tuple;
    elements->positions.assign(count * 3, std::numeric_limits<float>::quiet_NaN());
    elements->values.assign(count * std::size_t(tuple), 0.);
    if (wantSelected) {
        elements->selected.assign(count, 0);
    }
    geoParallelFor(std::size_t(map.pageCount()), [&](std::size_t page) { map.forEachLiveRunInPage(GeoOffset(page), [&](GeoIndex index, GeoOffset offset, GeoOffset runCount) {
                                                                             for (GeoOffset k = 0; k < runCount; ++k) {
                                                                                 const std::size_t element = std::size_t(index + k);
                                                                                 const GeoOffset at = offset + k;
                                                                                 std::array<double, 3> p;
                                                                                 bool selected = false;
                                                                                 if (cls == eGeoAttribClassPoint) {
                                                                                     p = detail.pointPosition(at);
                                                                                     selected = wantSelected && ctx.pointSelected(GeoIndex(index + k));
                                                                                 } else if (cls == eGeoAttribClassVertex) {
                                                                                     const GeoOffset point = detail.vertexPoint(at);
                                                                                     p = detail.pointPosition(point);
                                                                                     selected = wantSelected && ctx.pointSelected(points.indexFromOffset(point));
                                                                                 } else {
                                                                                     const GeoVertexRange vertices = detail.primitiveVertices(at);
                                                                                     if (vertices.count <= 0) {
                                                                                         continue;
                                                                                     }
                                                                                     p = primitiveCentre(detail, vertices);
                                                                                     selected = wantSelected && ctx.primitiveSelected(GeoIndex(index + k));
                                                                                 }
                                                                                 for (int axis = 0; axis < 3; ++axis) {
                                                                                     elements->positions[element * 3 + std::size_t(axis)] = float(p[std::size_t(axis)]);
                                                                                 }
                                                                                 readVisualiserValue(*attribute, std::size_t(at), elements->values.data() + element * std::size_t(tuple));
                                                                                 if (selected) {
                                                                                     elements->selected[element] = 1;
                                                                                 }
                                                                             }
                                                                         }); }, 1);

    return true;
}

// One segment per element, from its place to the place plus its value times @p scale, appended to @p out.
void
appendVisualiserVectors(const GeoDetail& detail,
                        const GeoVisualiser& visualiser,
                        const VisualiserElements& elements,
                        double scale,
                        GuideBuffer* out)
{
    const std::size_t count = elements.count();
    if (count == 0) {
        return;
    }
    GeoAttribRampResult ramp;
    if (visualiser.vectorColour == eGeoVisualiserVectorColourRampedLength) {
        GeoVisualiser lengths = visualiser;
        lengths.colourMode = eGeoVisualiserColourRamped;
        lengths.reduction = eGeoVisualiserReductionLength;
        ramp = geoAttribRamp(detail, lengths);
    }
    const bool ramped = ramp.ok() && (ramp.elementClass == elements.elementClass) && (ramp.colours.size() == count);
    const std::size_t threads = std::max(1u, std::thread::hardware_concurrency());
    const std::size_t runs = std::clamp<std::size_t>(count / kVisualiserRunSize, 1, threads * 4);
    std::vector<GuideBuffer> parts(runs);
    const int tuple = elements.tuple;
    geoParallelFor(runs, [&](std::size_t r) {
        GuideBuffer& part = parts[r];
        const std::size_t end = count * (r + 1) / runs;
        for (std::size_t i = count * r / runs; i < end; ++i) {
            const float* p = elements.positions.data() + i * 3;
            if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) {
                continue;
            }
            const double* v = elements.values.data() + i * std::size_t(tuple);
            GfVec3f tip;
            for (int axis = 0; axis < 3; ++axis) {
                tip[axis] = float(double(p[axis]) + ((axis < tuple) ? v[axis] : 0.) * scale);
            }
            if (!std::isfinite(tip[0]) || !std::isfinite(tip[1]) || !std::isfinite(tip[2])) {
                continue;
            }
            part.points.push_back(GfVec3f(p[0], p[1], p[2]));
            part.points.push_back(tip);
            if (ramped) {
                part.colours.push_back(GfVec3f(ramp.colours[i][0], ramp.colours[i][1], ramp.colours[i][2]));
                part.colours.push_back(GfVec3f(ramp.colours[i][0], ramp.colours[i][1], ramp.colours[i][2]));
            }
        } }, 1);
    for (const GuideBuffer& part : parts) {
        out->points.insert(out->points.end(), part.points.begin(), part.points.end());
        out->colours.insert(out->colours.end(), part.colours.begin(), part.colours.end());
    }
}

// The labels of one visualiser's elements, which writes each element's tuple where it is.
// @p anchors and @p values are appended to, and handed to bucketLabels() once every detail is in.
void
appendVisualiserLabels(const GeoVisualiser& visualiser,
                       const VisualiserElements& elements,
                       std::vector<LabelAnchor>* anchors,
                       std::vector<double>* values)
{
    const std::size_t row = values->size() / std::size_t(std::max(1, elements.tuple));
    const bool selectedOnly = (visualiser.visibility == eViewerMarkerVisibilitySelectedOnly);
    for (std::size_t i = 0; i < elements.count(); ++i) {
        const float* p = elements.positions.data() + i * 3;
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]) || (selectedOnly && !elements.selected[i])) {
            continue;
        }
        anchors->push_back(makeAnchor({ double(p[0]), double(p[1]), double(p[2]) }, GeoIndex(row + i)));
    }
    values->insert(values->end(), elements.values.begin(), elements.values.end());
}

QString
labelText(LabelKindEnum kind,
          const LabelSet& set,
          const LabelAnchor& anchor)
{
    if (set.tuple > 0) {
        QString text;
        const double* value = set.values.data() + std::size_t(anchor.number) * std::size_t(set.tuple);
        for (int i = 0; i < set.tuple; ++i) {
            text += QString::number(value[i], 'f', 3);
            if (i + 1 < set.tuple) {
                text += QString::fromUtf8(", ");
            }
        }

        return (set.tuple > 1) ? QString::fromUtf8("(") + text + QString::fromUtf8(")") : text;
    }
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
             const std::string& kindName,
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
    const int* rgb = (set.tuple > 0) ? set.colour : kLabelKinds[kind].colour;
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
            const QString text = labelText(kind, set, anchor);
            painter.drawText(at, text);
            --*budget;
            if (paint && paint->keepLabels) {
                GeoLabelPaint::Label label;
                label.kind = kindName;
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

// Paints the viewed geometry's label sets, the selected components' first so that a spent budget
// leaves them painted. @p pointer is null when the pointer is outside the view, which hides the
// labels shown near it.
void
paintLabelSets(QPainter& painter,
               const LabelSets& labels,
               const ViewerMarkerOptions& markers,
               const double m[16],
               int width,
               int height,
               const PointerFilter* pointer,
               int* budget,
               std::size_t* scanned,
               GeoLabelPaint* paint)
{
    QFont font = painter.font();
    for (int k = 0; k < eLabelCount; ++k) {
        const ViewerMarkerEnum marker = kLabelKinds[k].marker;
        for (int bucket = kBucketCount - 1; bucket >= 0; --bucket) {
            const LabelSet& set = labels[k][bucket];
            const ViewerMarkerSettings& settings = bucketSettings(markers, bucket);
            const bool near = (settings.visibility[marker] == eViewerMarkerVisibilityNearPointer);
            if (set.empty() || !settings.shown[marker] || (near && !pointer)) {
                continue;
            }
            font.setPixelSize(std::max(1, settings.labelSize));
            painter.setFont(font);
            const int before = *budget;
            const std::string kindName = viewerMarkerName(marker);
            paintAnchors(painter, set, LabelKindEnum(k), kindName, m, width, height, near ? pointer : nullptr, budget, scanned, paint);
            if (paint && (*budget != before)) {
                paint->kinds[kindName] += before - *budget;
                paint->height = std::max(paint->height, QFontMetrics(font).height());
            }
        }
    }
}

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

// The template's wireframe: its polygon edges, its curves and the points no primitive uses.
struct TemplateWire {
    VtVec3fArray segments;
    GuideBuffer curves;
    VtVec3fArray points;
};

void
addTemplateCurve(const GeoDetail& detail,
                 GeoOffset primitive,
                 GeoPrimitiveTypeEnum type,
                 const GeoVertexRange& vertices,
                 GuideBuffer* curves)
{
    if (type == eGeoPrimitivePolyline) {
        for (GeoOffset i = 0; i < vertices.count; ++i) {
            curves->points.push_back(toVec(detail.pointPosition(detail.vertexPoint(vertices.start + i))));
        }
        curves->counts.push_back(int(vertices.count));

        return;
    }
    try {
        const GeoBezierCurve curve(detail, primitive);
        const int samples = curve.spanCount() * kTemplateBezierSamples;
        if (samples <= 0) {
            return;
        }
        for (int i = 0; i <= samples; ++i) {
            curves->points.push_back(toVec(curve.position(double(i) / kTemplateBezierSamples)));
        }
        curves->counts.push_back(samples + 1);
    } catch (const std::invalid_argument&) {
        // Not a whole Bezier curve, so there is no curve to draw.
    }
}

/**
 * @brief Collects @p detail's wireframe. Its primitives are read in runs in parallel; each run
 * files the polygon edges by their lower point into bands, and the bands are then merged, sorted
 * and deduplicated in parallel, so that an edge shared by several faces is drawn once.
 **/
void
collectTemplateWire(const GeoDetail& detail,
                    TemplateWire* wire)
{
    const GeoIndexMap& primitives = detail.primitiveMap();
    const std::size_t primitiveOffsets = std::size_t(std::max<GeoOffset>(0, primitives.offsetSize()));
    const std::size_t pointOffsets = std::size_t(std::max<GeoOffset>(0, detail.pointMap().offsetSize()));
    if (pointOffsets == 0) {
        return;
    }
    const std::size_t threads = std::max(1u, std::thread::hardware_concurrency());
    const std::size_t runs = std::clamp<std::size_t>(primitiveOffsets / kTemplateRunSize, 1, threads * 4);
    const std::size_t bands = runs;
    std::vector<std::vector<std::vector<GeoEdge>>> filed(runs, std::vector<std::vector<GeoEdge>>(bands));
    std::vector<GuideBuffer> runCurves(runs);
    const std::unique_ptr<std::atomic<bool>[]> used = std::make_unique<std::atomic<bool>[]>(pointOffsets);
    geoParallelFor(runs, [&](std::size_t r) {
        const GeoOffset begin = GeoOffset(primitiveOffsets * r / runs);
        const GeoOffset end = GeoOffset(primitiveOffsets * (r + 1) / runs);
        std::vector<std::vector<GeoEdge>>& byBand = filed[r];
        for (GeoOffset primitive = begin; primitive < end; ++primitive) {
            if (!primitives.isLive(primitive)) {
                continue;
            }
            const GeoVertexRange vertices = detail.primitiveVertices(primitive);
            for (GeoOffset i = 0; i < vertices.count; ++i) {
                const GeoOffset point = detail.vertexPoint(vertices.start + i);
                if ((point >= 0) && (std::size_t(point) < pointOffsets)) {
                    used[std::size_t(point)].store(true, std::memory_order_relaxed);
                }
            }
            const GeoPrimitiveTypeEnum type = detail.primitiveType(primitive);
            if (type == eGeoPrimitivePolygon) {
                geoForEachPrimitiveEdge(detail, primitive, [&](const GeoEdge& edge) {
                    byBand[std::min(bands - 1, std::size_t(edge.p0) * bands / pointOffsets)].push_back(edge);
                });
            } else if (((type == eGeoPrimitivePolyline) || (type == eGeoPrimitiveBezierCurve)) && (vertices.count >= 2)) {
                addTemplateCurve(detail, primitive, type, vertices, &runCurves[r]);
            }
        } }, 2);
    std::vector<std::vector<GeoEdge>> banded(bands);
    geoParallelFor(bands, [&](std::size_t b) {
        std::size_t total = 0;
        for (std::size_t r = 0; r < runs; ++r) {
            total += filed[r][b].size();
        }
        std::vector<GeoEdge>& edges = banded[b];
        edges.reserve(total);
        for (std::size_t r = 0; r < runs; ++r) {
            edges.insert(edges.end(), filed[r][b].begin(), filed[r][b].end());
            std::vector<GeoEdge>().swap(filed[r][b]);
        }
        std::sort(edges.begin(), edges.end());
        edges.erase(std::unique(edges.begin(), edges.end()), edges.end()); }, 2);
    std::vector<std::size_t> starts(bands + 1, 0);
    for (std::size_t b = 0; b < bands; ++b) {
        starts[b + 1] = starts[b] + banded[b].size();
    }
    wire->segments.resize(starts[bands] * 2);
    GfVec3f* const out = wire->segments.data();
    geoParallelFor(bands, [&](std::size_t b) {
        std::size_t at = starts[b] * 2;
        for (const GeoEdge& edge : banded[b]) {
            out[at++] = toVec(detail.pointPosition(edge.p0));
            out[at++] = toVec(detail.pointPosition(edge.p1));
        } }, 2);
    for (const GuideBuffer& curves : runCurves) {
        wire->curves.points.insert(wire->curves.points.end(), curves.points.begin(), curves.points.end());
        wire->curves.counts.insert(wire->curves.counts.end(), curves.counts.begin(), curves.counts.end());
    }
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        if (!used[std::size_t(offset)].load(std::memory_order_relaxed)) {
            wire->points.push_back(toVec(detail.pointPosition(offset)));
        }
    });
} // collectTemplateWire

// What the template's marker guides and labels are built from besides its detail.
std::vector<double>
templateMarkerKey(const ViewerMarkerSettings& settings)
{
    std::vector<double> key { settings.normalScale };
    for (int m = 0; m < eViewerMarkerCount; ++m) {
        key.push_back(settings.shown[m] ? 1. : 0.);
        key.push_back(double(settings.visibility[m]));
    }

    return key;
}

// How far behind its face a back face tint of geometry within @p bounds is set.
double
backfaceOffsetWithin(const GeoBounds& bounds)
{
    const double dx = bounds.max[0] - bounds.min[0], dy = bounds.max[1] - bounds.min[1], dz = bounds.max[2] - bounds.min[2];
    const double diagonal = std::sqrt(dx * dx + dy * dy + dz * dz);

    return ((diagonal > 0.) ? diagonal : 1.) * 0.001;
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
    if (buffer.colours.empty()) {
        setAttribute(prim, "primvars:displayColor", SdfValueTypeNames->Color3fArray, VtValue(VtVec3fArray(1, colour)), SdfVariabilityVarying, true);

        return;
    }
    const char* colourName = "primvars:displayColor";
    if (!layer->GetAttributeAtPath(prim->GetPath().AppendProperty(TfToken(colourName)))) {
        const SdfAttributeSpecHandle attribute = SdfAttributeSpec::New(prim, colourName, SdfValueTypeNames->Color3fArray);
        if (attribute) {
            attribute->SetInfo(TfToken("interpolation"), VtValue(TfToken("vertex")));
        }
    }
    setAttribute(prim, colourName, SdfValueTypeNames->Color3fArray, VtValue(buffer.colours));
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

// The points, normals and faces of @p meshes as one mesh, and its extent.
struct SurfaceArrays {
    VtVec3fArray points;
    VtVec3fArray normals;
    VtIntArray counts;
    VtIntArray indices;
    GfRange3f extent;
};

SurfaceArrays
surfaceArrays(const std::vector<GeoVDBDisplayMeshConstPtr>& meshes)
{
    SurfaceArrays a;
    for (const GeoVDBDisplayMeshConstPtr& mesh : meshes) {
        const int base = int(a.points.size());
        const std::size_t pointCount = mesh->points.size() / 3;
        for (std::size_t i = 0; i < pointCount; ++i) {
            const GfVec3f p(mesh->points[i * 3], mesh->points[i * 3 + 1], mesh->points[i * 3 + 2]);
            a.points.push_back(p);
            a.extent.UnionWith(p);
            a.normals.push_back(GfVec3f(mesh->normals[i * 3], mesh->normals[i * 3 + 1], mesh->normals[i * 3 + 2]));
        }
        a.counts.insert(a.counts.end(), mesh->faceVertexCounts.begin(), mesh->faceVertexCounts.end());
        for (int index : mesh->faceVertexIndices) {
            a.indices.push_back(base + index);
        }
    }

    return a;
}

void
authorSurfaceOver(const SdfPrimSpecHandle& prim,
                  const std::vector<GeoVDBDisplayMeshConstPtr>& meshes)
{
    const SurfaceArrays a = surfaceArrays(meshes);
    VtVec3fArray bounds(2, GfVec3f(0.f));
    if (!a.extent.IsEmpty()) {
        bounds[0] = a.extent.GetMin();
        bounds[1] = a.extent.GetMax();
    }
    setAttribute(prim, "subdivisionScheme", SdfValueTypeNames->Token, VtValue(TfToken("none")), SdfVariabilityUniform);
    setAttribute(prim, "points", SdfValueTypeNames->Point3fArray, VtValue(a.points));
    setAttribute(prim, "normals", SdfValueTypeNames->Normal3fArray, VtValue(a.normals));
    setAttribute(prim, "faceVertexCounts", SdfValueTypeNames->IntArray, VtValue(a.counts));
    setAttribute(prim, "faceVertexIndices", SdfValueTypeNames->IntArray, VtValue(a.indices));
    setAttribute(prim, "extent", SdfValueTypeNames->Float3Array, VtValue(bounds));
}

template <typename T>
void
readDefaultValue(const SdfLayerHandle& layer,
                 const SdfPath& path,
                 const char* name,
                 T* value)
{
    const SdfAttributeSpecHandle attribute = layer->GetAttributeAtPath(path.AppendProperty(TfToken(name)));
    if (!attribute) {
        return;
    }
    const VtValue held = attribute->GetDefaultValue();
    if (held.IsHolding<T>()) {
        *value = held.UncheckedGet<T>();
    }
}

// The arrays the over at @p path holds; false with none there.
bool
readSurfaceOver(const SdfLayerHandle& layer,
                const SdfPath& path,
                SurfaceArrays* arrays)
{
    if (!layer->GetPrimAtPath(path)) {
        return false;
    }
    readDefaultValue(layer, path, "points", &arrays->points);
    readDefaultValue(layer, path, "normals", &arrays->normals);
    readDefaultValue(layer, path, "faceVertexCounts", &arrays->counts);
    readDefaultValue(layer, path, "faceVertexIndices", &arrays->indices);

    return true;
}

// Removes the over at @p path and the ancestors it leaves empty.
void
removeSurfaceOver(const SdfLayerHandle& layer,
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

/**
 * @brief A guide prim of the overlay scene index. Its points, topology and colours are fixed, and
 * other ones take a source of their own added at the same path: Hydra reads an added prim afresh
 * in full, while dirtied locators can leave it pairing some of what it kept with what it read
 * since. Only the width is edited in place, under a mutex as Hydra may read it while it draws.
 **/
class GuidePrimSource
    : public HdContainerDataSource {
public:
    HD_DECLARE_DATASOURCE(GuidePrimSource);

    GuideShapeEnum shape() const
    {
        return _shape;
    }

    static TfToken primType(GuideShapeEnum shape)
    {
        return (shape == eGuideShapePoints) ? HdPrimTypeTokens->points : (shape == eGuideShapeMesh) ? HdPrimTypeTokens->mesh
                                                                                                    : HdPrimTypeTokens->basisCurves;
    }

    // True if the width changed.
    bool setWidth(float width)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_width == width) {
            return false;
        }
        _width = width;

        return true;
    }

    static HdDataSourceLocatorSet widthLocators()
    {
        return HdDataSourceLocatorSet { HdPrimvarsSchema::GetDefaultLocator().Append(HdPrimvarsSchemaTokens->widths), HdExtentSchema::GetDefaultLocator() };
    }

    TfTokenVector GetNames() override
    {
        TfTokenVector names { HdPurposeSchema::GetSchemaToken(), HdPrimvarsSchema::GetSchemaToken(), HdExtentSchema::GetSchemaToken() };
        if (_shape == eGuideShapeMesh) {
            names.push_back(HdMeshSchema::GetSchemaToken());
        } else if (_shape != eGuideShapePoints) {
            names.push_back(HdBasisCurvesSchema::GetSchemaToken());
        }

        return names;
    }

    HdDataSourceBaseHandle Get(const TfToken& name) override
    {
        if (name == HdPurposeSchema::GetSchemaToken()) {
            return HdPurposeSchema::Builder().SetPurpose(HdRetainedTypedSampledDataSource<TfToken>::New(HdRenderTagTokens->guide)).Build();
        }
        if (name == HdPrimvarsSchema::GetSchemaToken()) {
            return primvars();
        }
        if (name == HdExtentSchema::GetSchemaToken()) {
            if (_points.empty()) {
                return HdDataSourceBaseHandle();
            }
            // Points and lines are drawn as wide as their width, past their centres.
            const GfVec3d pad(0.5 * double(width()));

            return HdExtentSchema::Builder()
                .SetMin(HdRetainedTypedSampledDataSource<GfVec3d>::New(_range.GetMin() - pad))
                .SetMax(HdRetainedTypedSampledDataSource<GfVec3d>::New(_range.GetMax() + pad))
                .Build();
        }
        if ((name == HdMeshSchema::GetSchemaToken()) && (_shape == eGuideShapeMesh)) {
            // The fallbacks a Mesh prim of the guide layer takes.
            return HdMeshSchema::Builder()
                .SetTopology(HdMeshTopologySchema::Builder()
                                 .SetFaceVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New(_counts))
                                 .SetFaceVertexIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(_indices))
                                 .SetOrientation(HdMeshTopologySchema::BuildOrientationDataSource(UsdGeomTokens->rightHanded))
                                 .Build())
                .SetSubdivisionScheme(HdRetainedTypedSampledDataSource<TfToken>::New(UsdGeomTokens->catmullClark))
                .SetDoubleSided(HdRetainedTypedSampledDataSource<bool>::New(false))
                .Build();
        }
        if ((name == HdBasisCurvesSchema::GetSchemaToken()) && (_shape != eGuideShapeMesh) && (_shape != eGuideShapePoints)) {
            return HdBasisCurvesSchema::Builder()
                .SetTopology(HdBasisCurvesTopologySchema::Builder()
                                 .SetCurveVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New(_counts))
                                 .SetBasis(HdRetainedTypedSampledDataSource<TfToken>::New(UsdGeomTokens->bezier))
                                 .SetType(HdRetainedTypedSampledDataSource<TfToken>::New(UsdGeomTokens->linear))
                                 .SetWrap(HdRetainedTypedSampledDataSource<TfToken>::New(UsdGeomTokens->nonperiodic))
                                 .Build())
                .Build();
        }

        return HdDataSourceBaseHandle();
    }

private:
    // @p colours holds one colour for the whole guide, or one per point when @p perPoint.
    GuidePrimSource(GuideShapeEnum shape,
                    const GuideBuffer& buffer,
                    float width,
                    const VtVec3fArray& colours,
                    bool perPoint)
        : _shape(shape)
        , _points(buffer.points)
        , _range(pointRange(buffer.points))
        , _indices(meshIndices(shape, buffer.points.size()))
        , _counts((shape == eGuideShapeSegments) ? VtIntArray(buffer.points.size() / 2, 2) : buffer.counts)
        , _colours(colours)
        , _perPoint(perPoint)
        , _width(width)
    {
    }

    static GfRange3d pointRange(const VtVec3fArray& points)
    {
        GfRange3d range;
        for (const GfVec3f& p : points) {
            range.UnionWith(GfVec3d(p));
        }

        return range;
    }

    static VtIntArray meshIndices(GuideShapeEnum shape,
                                  std::size_t pointCount)
    {
        VtIntArray indices;
        if (shape == eGuideShapeMesh) {
            indices.resize(pointCount);
            for (std::size_t i = 0; i < pointCount; ++i) {
                indices[i] = int(i);
            }
        }

        return indices;
    }

    float width() const
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return _width;
    }

    HdContainerDataSourceHandle primvars() const
    {
        std::vector<TfToken> names;
        std::vector<HdDataSourceBaseHandle> sources;
        names.push_back(HdPrimvarsSchemaTokens->points);
        sources.push_back(HdPrimvarSchema::Builder()
                              .SetPrimvarValue(HdRetainedSampledDataSource::New(VtValue(_points)))
                              .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->vertex))
                              .SetRole(HdPrimvarSchema::BuildRoleDataSource(HdPrimvarSchemaTokens->point))
                              .Build());
        if (_shape != eGuideShapeMesh) {
            names.push_back(HdPrimvarsSchemaTokens->widths);
            sources.push_back(HdPrimvarSchema::Builder()
                                  .SetPrimvarValue(HdRetainedSampledDataSource::New(VtValue(VtFloatArray(1, width()))))
                                  .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->constant))
                                  .Build());
        }
        names.push_back(HdTokens->displayColor);
        sources.push_back(HdPrimvarSchema::Builder()
                              .SetPrimvarValue(HdRetainedSampledDataSource::New(VtValue(_colours)))
                              .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(_perPoint ? HdPrimvarSchemaTokens->vertex : HdPrimvarSchemaTokens->constant))
                              .SetRole(HdPrimvarSchema::BuildRoleDataSource(HdPrimvarSchemaTokens->color))
                              .Build());

        return HdPrimvarsSchema::BuildRetained(names.size(), names.data(), sources.data());
    }

    const GuideShapeEnum _shape;
    const VtVec3fArray _points;
    const GfRange3d _range;
    // Each point in order, for a mesh guide.
    const VtIntArray _indices;
    const VtIntArray _counts;
    const VtVec3fArray _colours;
    const bool _perPoint;
    mutable std::mutex _mutex;
    float _width;
};

HD_DECLARE_DATASOURCE_HANDLES(GuidePrimSource);

typedef std::map<std::string, GuidePrimSourceHandle> GuidePrimSources;

/**
 * @brief The isosurface of a volume in the overlay scene index: the mesh authorSurfaceOver()
 * authors in the guide layer, which leaves its colour and opacity to the fallbacks too, so that it
 * looks the same. Its arrays never change, for the reason a guide prim's points do not: a new mesh
 * comes as a new source added at the same path. Only the transform is edited in place.
 **/
class SurfacePrimSource
    : public HdContainerDataSource {
public:
    HD_DECLARE_DATASOURCE(SurfacePrimSource);

    // How many times the arrays at its path were replaced before these.
    U64 version() const
    {
        return _version;
    }

    // What it serves, its version, and the version each of the last reads of its points and of its
    // topology got, 0 before any; looking does not count as a read.
    struct Peek {
        SurfaceArrays arrays;
        U64 version = 0;
        U64 pointsReadVersion = 0;
        U64 topologyReadVersion = 0;
    };

    Peek peek() const
    {
        return Peek { *_arrays, _version, _pointsReadVersion, _topologyReadVersion };
    }

    // Whether @p world differs from the transform held before.
    bool setWorld(const GfMatrix4d& world)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (world == _world) {
            return false;
        }
        _world = world;

        return true;
    }

    TfTokenVector GetNames() override
    {
        return { HdPurposeSchema::GetSchemaToken(), HdPrimOriginSchema::GetSchemaToken(), HdXformSchema::GetSchemaToken(), HdPrimvarsSchema::GetSchemaToken(),
                 HdExtentSchema::GetSchemaToken(), HdMeshSchema::GetSchemaToken() };
    }

    HdDataSourceBaseHandle Get(const TfToken& name) override
    {
        if (name == HdPurposeSchema::GetSchemaToken()) {
            return HdPurposeSchema::Builder().SetPurpose(HdRetainedTypedSampledDataSource<TfToken>::New(HdRenderTagTokens->geometry)).Build();
        }
        if (name == HdPrimOriginSchema::GetSchemaToken()) {
            // A pick reports the scene path of what it hit, and a prim without one hits nothing.
            return GeoSceneIndex::primOriginSource(_volumePath);
        }
        if (name == HdXformSchema::GetSchemaToken()) {
            std::lock_guard<std::mutex> lock(_mutex);
            // Placed as the served prims are, so that no ancestor the merge happens to keep moves it.
            return HdXformSchema::Builder()
                .SetMatrix(HdRetainedTypedSampledDataSource<GfMatrix4d>::New(_world))
                .SetResetXformStack(HdRetainedTypedSampledDataSource<bool>::New(true))
                .Build();
        }
        const SurfaceArrays& arrays = *_arrays;
        if (name == HdPrimvarsSchema::GetSchemaToken()) {
            _pointsReadVersion = _version;
            const TfToken names[] = { HdPrimvarsSchemaTokens->points, HdTokens->normals };
            const HdDataSourceBaseHandle sources[] = {
                HdPrimvarSchema::Builder()
                    .SetPrimvarValue(HdRetainedSampledDataSource::New(VtValue(arrays.points)))
                    .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->vertex))
                    .SetRole(HdPrimvarSchema::BuildRoleDataSource(HdPrimvarSchemaTokens->point))
                    .Build(),
                HdPrimvarSchema::Builder()
                    .SetPrimvarValue(HdRetainedSampledDataSource::New(VtValue(arrays.normals)))
                    .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->vertex))
                    .SetRole(HdPrimvarSchema::BuildRoleDataSource(HdPrimvarSchemaTokens->normal))
                    .Build(),
            };

            return HdPrimvarsSchema::BuildRetained(2, names, sources);
        }
        if (name == HdExtentSchema::GetSchemaToken()) {
            GfVec3d min(0.), max(0.);
            if (!arrays.extent.IsEmpty()) {
                min = GfVec3d(arrays.extent.GetMin());
                max = GfVec3d(arrays.extent.GetMax());
            }

            return HdExtentSchema::Builder()
                .SetMin(HdRetainedTypedSampledDataSource<GfVec3d>::New(min))
                .SetMax(HdRetainedTypedSampledDataSource<GfVec3d>::New(max))
                .Build();
        }
        if (name == HdMeshSchema::GetSchemaToken()) {
            _topologyReadVersion = _version;
            return HdMeshSchema::Builder()
                .SetTopology(HdMeshTopologySchema::Builder()
                                 .SetFaceVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New(arrays.counts))
                                 .SetFaceVertexIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(arrays.indices))
                                 .SetOrientation(HdMeshTopologySchema::BuildOrientationDataSource(UsdGeomTokens->rightHanded))
                                 .Build())
                .SetSubdivisionScheme(HdRetainedTypedSampledDataSource<TfToken>::New(UsdGeomTokens->none))
                .SetDoubleSided(HdRetainedTypedSampledDataSource<bool>::New(false))
                .Build();
        }

        return HdDataSourceBaseHandle();
    }

private:
    SurfacePrimSource(const SdfPath& volumePath,
                      const std::shared_ptr<const SurfaceArrays>& arrays,
                      U64 version,
                      const GfMatrix4d& world)
        : _volumePath(volumePath)
        , _arrays(arrays ? arrays : std::make_shared<const SurfaceArrays>())
        , _version(version)
        , _world(world)
    {
    }

    // The convert's path of the volume shown, as GeoSceneIndex gives its prims.
    const SdfPath _volumePath;
    const std::shared_ptr<const SurfaceArrays> _arrays;
    const U64 _version;
    mutable std::mutex _mutex;
    GfMatrix4d _world;
    std::atomic<U64> _pointsReadVersion { 0 };
    std::atomic<U64> _topologyReadVersion { 0 };
};

HD_DECLARE_DATASOURCE_HANDLES(SurfacePrimSource);

// By their path in the overlay.
typedef std::map<SdfPath, SurfacePrimSourceHandle> SurfacePrimSources;

SdfPath
guideRootPath()
{
    return SdfPath::AbsoluteRootPath().AppendChild(TfToken(kRootName));
}

/**
 * @brief Where an edit authors the guide prims: the guide layer, in one change block, or the
 * overlay scene index with the sources it holds, whose notices send() sends together.
 **/
class GuideWriter {
public:
    explicit GuideWriter(const SdfLayerHandle& layer)
        : _layer(layer)
        , _block(new SdfChangeBlock)
    {
        _root = layer->GetPrimAtPath(guideRootPath());
        if (!_root) {
            _root = SdfPrimSpec::New(layer->GetPseudoRoot(), kRootName, SdfSpecifierDef, "Scope");
        }
        if (_root) {
            setAttribute(_root, "purpose", SdfValueTypeNames->Token, VtValue(TfToken("guide")), SdfVariabilityUniform);
        }
    }

    // @p index maps a convert's paths to the overlay's.
    GuideWriter(const HdRetainedSceneIndexRefPtr& overlay,
                GuidePrimSources* sources,
                const GeoSceneIndex* index,
                SurfacePrimSources* surfaces)
        : _overlay(overlay)
        , _sources(sources)
        , _index(index)
        , _surfaces(surfaces)
    {
    }

    GuideWriter(const GuideWriter&) = delete;
    GuideWriter& operator=(const GuideWriter&) = delete;

    bool valid() const
    {
        return _overlay || _root;
    }

    void author(const std::string& name,
                GuideShapeEnum shape,
                const GuideBuffer& buffer,
                float width,
                const GfVec3f& colour)
    {
        if (!_overlay) {
            const bool existed = existsInLayer(name);
            authorGuide(_layer, _root, name, shape, buffer, width, colour);
            rebuilds += existed ? 0 : 1;

            return;
        }
        if (buffer.colours.empty()) {
            set(name, shape, buffer, width, VtVec3fArray(1, colour), false);
        } else {
            set(name, shape, buffer, width, buffer.colours, true);
        }
    }

    void author(const std::string& name,
                bool curves,
                const VtVec3fArray& points,
                float width,
                const GfVec3f& colour)
    {
        GuideBuffer buffer;
        buffer.points = points;
        author(name, curves ? eGuideShapeSegments : eGuideShapePoints, buffer, width, colour);
    }

    // Points with a colour each.
    void authorColoured(const std::string& name,
                        const VtVec3fArray& points,
                        const VtVec3fArray& colours,
                        float width)
    {
        if (!_overlay) {
            const bool existed = existsInLayer(name);
            authorColouredPoints(_layer, _root, name.c_str(), points, colours, width);
            rebuilds += existed ? 0 : 1;

            return;
        }
        GuideBuffer buffer;
        buffer.points = points;
        set(name, eGuideShapePoints, buffer, width, colours, true);
    }

    void remove(const std::string& name)
    {
        if (!_overlay) {
            if (existsInLayer(name)) {
                removeGuide(_root, name.c_str());
                ++rebuilds;
            }

            return;
        }
        const GuidePrimSources::iterator it = _sources->find(name);
        if (it != _sources->end()) {
            _removed.push_back(HdSceneIndexObserver::RemovedPrimEntry(guideRootPath().AppendChild(TfToken(name))));
            _sources->erase(it);
            ++rebuilds;
        }
    }

    // Sets the width of the guide named @p name, if it is authored, leaving its points as they are.
    bool setWidth(const std::string& name,
                  float width)
    {
        if (!_overlay) {
            return setGuideWidth(_root, name, width);
        }
        const GuidePrimSources::iterator it = _sources->find(name);
        if (it == _sources->end()) {
            return false;
        }
        if (it->second->setWidth(width)) {
            _dirtied.push_back(HdSceneIndexObserver::DirtiedPrimEntry(guideRootPath().AppendChild(TfToken(name)), GuidePrimSource::widthLocators()));
        }

        return true;
    }

    /**
     * @brief Shows the volume at the convert's @p path, whose flattened world transform is
     * @p world, as an isosurface: as @p meshes when given, otherwise as the surface it shows
     * already, if any. In the guide layer that is an over making the volume a mesh; in the
     * overlay, a mesh at the volume's path. That path is free only while the scene index serves
     * no volume: merged with a served prim, the mesh would take its type and stop drawing, so a
     * served prim there is a coding error and no surface is added. Inside a prototype the scene
     * index holds a typeless prim at that path whose instancedBy and xform, the stronger in the
     * merge, have the instancer draw the one mesh once per instance; @p world is then in the
     * prototype root's space, as that xform is.
     * Returns whether anything the renderer reads changed.
     **/
    bool authorSurface(const SdfPath& path,
                       const GfMatrix4d& world,
                       const std::vector<GeoVDBDisplayMeshConstPtr>* meshes)
    {
        if (!_overlay) {
            bool changed = false;
            SdfPrimSpecHandle prim = _layer->GetPrimAtPath(path);
            if (!prim) {
                prim = SdfCreatePrimInLayer(_layer, path);
                changed = true;
            }
            if (!prim) {
                return false;
            }
            // The type is the strongest opinion's: the over makes the volume a mesh here.
            const TfToken meshType("Mesh");
            if (prim->GetTypeName() != meshType) {
                prim->SetTypeName(meshType);
                changed = true;
            }
            if (meshes) {
                authorSurfaceOver(prim, *meshes);
                changed = true;
            }

            return changed;
        }
        const SdfPath overlayPath = _index->indexPath(path);
        const SurfacePrimSources::iterator it = _surfaces->find(overlayPath);
        if ((it != _surfaces->end()) && !meshes) {
            if (!it->second->setWorld(world)) {
                return false;
            }
            _dirtied.push_back(HdSceneIndexObserver::DirtiedPrimEntry(overlayPath, HdXformSchema::GetDefaultLocator()));

            return true;
        }
        if ((it == _surfaces->end()) && !_index->GetPrim(overlayPath).primType.IsEmpty()) {
            TF_CODING_ERROR("The isosurface of %s would merge with the prim served at its path", path.GetText());

            return false;
        }
        std::shared_ptr<const SurfaceArrays> arrays;
        U64 version = 0;
        if (meshes) {
            arrays = std::make_shared<const SurfaceArrays>(surfaceArrays(*meshes));
            version = (it != _surfaces->end()) ? it->second->version() + 1 : 1;
        }
        const SurfacePrimSourceHandle source = SurfacePrimSource::New(path, arrays, version, world);
        if (it != _surfaces->end()) {
            it->second = source;
            ++readds;
        } else {
            _surfaces->emplace(overlayPath, source);
        }
        _added.push_back({ overlayPath, HdPrimTypeTokens->mesh, source });

        return true;
    }

    void removeSurface(const SdfPath& path)
    {
        if (!_overlay) {
            removeSurfaceOver(_layer, path);

            return;
        }
        const SdfPath overlayPath = _index->indexPath(path);
        if (_surfaces->erase(overlayPath)) {
            _removed.push_back(HdSceneIndexObserver::RemovedPrimEntry(overlayPath));
        }
    }

    // Removals go first, so that a guide removed for a new type is added again after.
    void send()
    {
        _block.reset();
        if (!_overlay) {
            return;
        }
        if (!_removed.empty()) {
            _overlay->RemovePrims(_removed);
        }
        if (!_added.empty()) {
            _overlay->AddPrims(_added);
        }
        if (!_dirtied.empty()) {
            _overlay->DirtyPrims(_dirtied);
        }
        _removed.clear();
        _added.clear();
        _dirtied.clear();
    }

    // The guide prims added at a new path or removed. A new source at a path already served is
    // not one: Hydra keeps the prim and reads it again.
    U64 rebuilds = 0;
    // The guide and isosurface prims given a new source at a path already served, which Hydra
    // reads again in full.
    U64 readds = 0;

private:
    bool existsInLayer(const std::string& name) const
    {
        return bool(_layer->GetPrimAtPath(_root->GetPath().AppendChild(TfToken(name))));
    }

    void set(const std::string& name,
             GuideShapeEnum shape,
             const GuideBuffer& buffer,
             float width,
             const VtVec3fArray& colours,
             bool perPoint)
    {
        GuidePrimSources::iterator it = _sources->find(name);
        if ((it != _sources->end()) && (it->second->shape() != shape)) {
            remove(name);
            it = _sources->end();
        }
        const SdfPath path = guideRootPath().AppendChild(TfToken(name));
        if (it != _sources->end()) {
            it->second = GuidePrimSource::New(shape, buffer, width, colours, perPoint);
            _added.push_back({ path, GuidePrimSource::primType(shape), it->second });
            ++readds;

            return;
        }
        if (!_rootAdded && !_overlay->GetPrim(guideRootPath()).dataSource) {
            _rootAdded = true;
            _added.push_back({ guideRootPath(), TfToken(),
                               HdRetainedContainerDataSource::New(HdPurposeSchema::GetSchemaToken(),
                                                                  HdPurposeSchema::Builder().SetPurpose(HdRetainedTypedSampledDataSource<TfToken>::New(HdRenderTagTokens->guide)).Build()) });
        }
        const GuidePrimSourceHandle source = GuidePrimSource::New(shape, buffer, width, colours, perPoint);
        _sources->emplace(name, source);
        _added.push_back({ path, GuidePrimSource::primType(shape), source });
        ++rebuilds;
    }

    SdfLayerHandle _layer;
    SdfPrimSpecHandle _root;
    std::unique_ptr<SdfChangeBlock> _block;
    HdRetainedSceneIndexRefPtr _overlay;
    GuidePrimSources* _sources = nullptr;
    const GeoSceneIndex* _index = nullptr;
    SurfacePrimSources* _surfaces = nullptr;
    HdSceneIndexObserver::RemovedPrimEntries _removed;
    HdRetainedSceneIndex::AddedPrimEntries _added;
    HdSceneIndexObserver::DirtiedPrimEntries _dirtied;
    bool _rootAdded = false;
};

// Whether two columns hold the same pages, which a copy-on-write edit of either would not.
bool
samePages(const GeoAttribute& a,
          const GeoAttribute& b)
{
    const GeoPagedColumn& x = a.values();
    const GeoPagedColumn& y = b.values();
    if ((x.size() != y.size()) || (x.pageCount() != y.pageCount())) {
        return false;
    }
    for (std::size_t i = 0; i < x.pageCount(); ++i) {
        if (x.page(i) != y.page(i)) {
            return false;
        }
    }

    return true;
}

bool
sameMap(const GeoIndexMap& a,
        const GeoIndexMap& b)
{
    return a.sharesDataWith(b) || (a.isTrivial() && b.isTrivial() && (a.offsetSize() == b.offsetSize()));
}

/**
 * @brief Which of what the guides are drawn from differs between a detail and the one it
 * follows, alive both. Attributes and topology are copy-on-write: what an edit leaves alone keeps
 * its slot and pages, so an equal pointer is equal data, and an attribute the guides never read,
 * such as a point scale, changes none of these.
 **/
struct GuideInputChanges {
    // Positions, the element maps and the topology, which every guide is drawn from.
    bool geometry = true;
    // The point, vertex and primitive normals.
    bool normals = true;
    // The packed primitives' transforms, bounds and sources.
    bool packed = true;
    // The members of the highlighted groups.
    bool groups = true;
};

GuideInputChanges
guideInputChanges(const GeoDetail& from,
                  const GeoDetail& to,
                  const std::vector<GeoHighlightGroup>& groups)
{
    GuideInputChanges c;
    if (&from == &to) {
        c.geometry = c.normals = c.packed = c.groups = false;

        return c;
    }
    const auto sameAttribute = [&](GeoAttribClassEnum cls,
                                   const char* name) {
        return from.findAttribute(cls, name) == to.findAttribute(cls, name);
    };
    c.geometry = !((&from.position() == &to.position()) && sameMap(from.pointMap(), to.pointMap()) && sameMap(from.vertexMap(), to.vertexMap())
                   && sameMap(from.primitiveMap(), to.primitiveMap()));
    if (!c.geometry) {
        const std::array<const GeoAttribute*, 5> a = from.topology().columns();
        const std::array<const GeoAttribute*, 5> b = to.topology().columns();
        for (std::size_t i = 0; (i < a.size()) && !c.geometry; ++i) {
            c.geometry = !samePages(*a[i], *b[i]);
        }
    }
    c.normals = !(sameAttribute(eGeoAttribClassPoint, "N") && sameAttribute(eGeoAttribClassVertex, "N") && sameAttribute(eGeoAttribClassPrimitive, "N"));
    c.packed = !(sameAttribute(eGeoAttribClassPrimitive, kGeoPackedXformAttr) && sameAttribute(eGeoAttribClassPrimitive, kGeoPackedBoundsAttr)
                 && sameAttribute(eGeoAttribClassPrimitive, kGeoPackedUSDPathAttr));
    c.groups = false;
    for (const GeoHighlightGroup& group : groups) {
        U64 before = 0, after = 0;
        if (group.type == eGeoComponentEdges) {
            const GeoEdgeGroup* x = from.findEdgeGroup(group.name);
            const GeoEdgeGroup* y = to.findEdgeGroup(group.name);
            before = x ? x->contentHash() : 0;
            after = y ? y->contentHash() : 0;
        } else if ((group.type == eGeoComponentPoints) || (group.type == eGeoComponentPrimitives)) {
            const GeoAttribClassEnum cls = (group.type == eGeoComponentPoints) ? eGeoAttribClassPoint : eGeoAttribClassPrimitive;
            const GeoElementGroup* x = from.findGroup(cls, group.name);
            const GeoElementGroup* y = to.findGroup(cls, group.name);
            before = x ? x->contentHash() : 0;
            after = y ? y->contentHash() : 0;
        }
        if (before != after) {
            c.groups = true;
            break;
        }
    }

    return c;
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

bool
anyLabelShown(const GeoDisplayOptions& options)
{
    const ViewerMarkerSettings& displayed = options.markers.resolved(eViewerMarkerCategoryDisplayed);
    const ViewerMarkerSettings& selected = options.markers.resolved(eViewerMarkerCategorySelected);
    for (int k = 0; k < eLabelCount; ++k) {
        const ViewerMarkerEnum marker = kLabelKinds[k].marker;
        if (displayed.shown[marker] || selected.shown[marker]) {
            return true;
        }
    }

    return false;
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

// Whether @p a and @p b are of the same node, gone or not, without locking either.
bool
sameNode(const NodeWPtr& a,
         const NodeWPtr& b)
{
    return !a.owner_before(b) && !b.owner_before(a);
}

// A volume shown as the isosurface of its level sets.
struct SdfSurface {
    SdfPath path;
    // In the space of the prototype root for a volume inside a prototype, where the instancer
    // places it once per instance.
    GfMatrix4d world { 1.0 };
    // One per level set, in primitive order, once every one is meshed; empty before.
    std::vector<GeoVDBDisplayMeshConstPtr> meshes;
    bool ready = true;
    // In the space world maps from.
    GeoBounds bounds;
    bool inPrototype = false;
    // Each level set and the adaptivity it is meshed at, whether or not its mesh is ready.
    std::vector<GeoVDBDisplayMesher::Request> levelSets;
};

// The volumes of @p convert and of its prototypes, nested ones too, shown as isosurfaces at
// @p adaptivity, and the meshes they lack. A fog volume among a volume's grids keeps it a volume:
// that is the grid a volume is drawn from. A volume inside a prototype is one surface whatever
// the number of instances, meshed once.
void
collectSdfSurfaces(const GeoUsdConvert& convert,
                   bool inPrototype,
                   double adaptivity,
                   GeoVDBDisplayMesher& mesher,
                   std::vector<SdfSurface>* surfaces,
                   std::vector<GeoVDBDisplayMesher::Request>* requests)
{
    const GeoDetail& detail = *convert.detail();
    for (std::size_t partition = 0; partition < convert.partitionCount(); ++partition) {
        for (const std::shared_ptr<const GeoUsdConvert>& prototype : convert.partitionPrototypes(partition)) {
            collectSdfSurfaces(*prototype, true, adaptivity, mesher, surfaces, requests);
        }
        if (convert.partitionKind(partition) != eGeoUsdPrimVolume) {
            continue;
        }
        // GeoSceneIndex serves the other volumes by the same test, so each is drawn once.
        if (!geoVDBVolumeDisplaysAsSurface(detail, convert.partitionPrimitives(partition))) {
            continue;
        }
        std::vector<std::pair<GeoOffset, GeoVDBGridConstPtr>> levelSets;
        for (std::size_t offset : convert.partitionPrimitives(partition)) {
            const GeoVDBGridConstPtr& grid = geoVDB(detail, GeoOffset(offset));
            if (grid && grid->grid() && geoVDBDisplaysAsSurface(*grid->grid())) {
                levelSets.emplace_back(GeoOffset(offset), grid);
            }
        }
        SdfSurface surface;
        surface.path = convert.partitionPath(partition);
        // A prototype's convert holds no spec above the prototype root, so this stops there.
        surface.world = GeoSceneIndex::convertWorld(convert, surface.path);
        surface.inPrototype = inPrototype;
        bool hasBounds = false;
        const double a = geoVDBDisplayAdaptivity(adaptivity);
        for (const std::pair<GeoOffset, GeoVDBGridConstPtr>& levelSet : levelSets) {
            surface.levelSets.push_back(GeoVDBDisplayMesher::Request { levelSet.second, a });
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

void
collectSdfSurfaces(const std::vector<std::shared_ptr<const GeoUsdConvert>>& converts,
                   double adaptivity,
                   GeoVDBDisplayMesher& mesher,
                   std::vector<SdfSurface>* surfaces,
                   std::vector<GeoVDBDisplayMesher::Request>* requests)
{
    for (const std::shared_ptr<const GeoUsdConvert>& convert : converts) {
        collectSdfSurfaces(*convert, false, adaptivity, mesher, surfaces, requests);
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

namespace {

// Reads the boxes of served volumes from their field files on a thread of its own, the newest
// request only, so that a sync holding the stage never waits on a file.
class ServedVolumeBoxReader {
public:
    // Called on the reading thread with a request's volumes, their boxes read.
    using Publish = std::function<void(U64 generation, std::vector<SceneGuides::ServedVolume>&& volumes)>;

    explicit ServedVolumeBoxReader(const Publish& publish)
        : _publish(publish)
        , _thread([this]() { run(); })
    {
    }

    ~ServedVolumeBoxReader()
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _quit = true;
        }
        _changed.notify_all();
        _thread.join();
    }

    ServedVolumeBoxReader(const ServedVolumeBoxReader&) = delete;
    ServedVolumeBoxReader& operator=(const ServedVolumeBoxReader&) = delete;

    // Replaces whatever request is queued; one under way stops at its next volume.
    void request(U64 generation,
                 std::vector<SceneGuides::ServedVolume> volumes)
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _queuedGeneration = generation;
            _queued = std::move(volumes);
            _hasQueued = true;
        }
        _changed.notify_all();
    }

    void cancel()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _hasQueued = false;
        _queued.clear();
        ++_cancels;
    }

    void waitIdle()
    {
        std::unique_lock<std::mutex> lock(_mutex);
        _changed.wait(lock, [this]() { return !_hasQueued && !_busy; });
    }

private:
    void run()
    {
        std::unique_lock<std::mutex> lock(_mutex);
        for (;;) {
            _changed.wait(lock, [this]() { return _quit || _hasQueued; });
            if (_quit) {
                return;
            }
            const U64 generation = _queuedGeneration;
            std::vector<SceneGuides::ServedVolume> volumes = std::move(_queued);
            _hasQueued = false;
            _busy = true;
            const U64 cancels = _cancels;
            lock.unlock();
            bool superseded = false;
            for (SceneGuides::ServedVolume& volume : volumes) {
                volume.box = SceneGuides::readFieldFilesBounds(volume.files);
                std::lock_guard<std::mutex> check(_mutex);
                if (_quit || _hasQueued || (_cancels != cancels)) {
                    superseded = true;
                    break;
                }
            }
            if (!superseded) {
                _publish(generation, std::move(volumes));
            }
            lock.lock();
            _busy = false;
            _changed.notify_all();
        }
    }

    Publish _publish;
    std::mutex _mutex;
    std::condition_variable _changed;
    bool _quit = false;
    bool _hasQueued = false;
    bool _busy = false;
    U64 _queuedGeneration = 0;
    U64 _cancels = 0;
    std::vector<SceneGuides::ServedVolume> _queued;
    std::thread _thread;
};

} // namespace

namespace {

struct UVLabelJob {
    std::vector<GeoDetailConstPtr> details;
    std::string attribute;
    U64 componentVersion = 0;
    ViewerMarkerOptions markers;
    GeoComponentSelection selection;
    std::atomic<bool> done { false };
    LabelSets labels;
};

struct UVLabelNotify {
    // Held while the listener is called, so that clearing it waits for a call in progress.
    std::mutex mutex;
    std::function<void()> listener;
};

void
runUVLabelJob(UVLabelJob& job)
{
    MarkerContext ctx;
    const ViewerMarkerSettings& displayed = job.markers.resolved(eViewerMarkerCategoryDisplayed);
    const ViewerMarkerSettings& selected = job.markers.resolved(eViewerMarkerCategorySelected);
    ctx.settings[0] = &displayed;
    ctx.settings[1] = &selected;
    if (job.details.size() == 1) {
        selectContext(job.selection, &ctx);
    }
    std::array<bool, eLabelCount> owed;
    for (int k = 0; k < eLabelCount; ++k) {
        const ViewerMarkerEnum marker = kLabelKinds[k].marker;
        owed[k] = displayed.shown[marker] || selected.shown[marker];
    }
    LabelAnchors anchors;
    for (const GeoDetailConstPtr& detail : job.details) {
        collectUVLabels(*detail, job.attribute, ctx, owed, &anchors);
    }
    for (int k = 0; k < eLabelCount; ++k) {
        for (int bucket = 0; bucket < kBucketCount; ++bucket) {
            job.labels[k][bucket] = bucketLabels(std::move(anchors[k][bucket]));
        }
    }
    job.done.store(true, std::memory_order_release);
}

} // namespace

struct GeoDisplay::Implementation {
    mutable std::mutex mutex;
    // Under mutex.
    GeoDisplayOptions options;
    std::vector<std::shared_ptr<const GeoUsdConvert>> converts;
    LabelSets labels;
    std::array<LabelSet, eLabelCount> templateLabels;
    // Per visualiser of options, the labels of a Text one, empty for any other.
    std::vector<LabelSet> visualiserLabels;
    // The UV view's labels, laid out in uv, and what they were collected from.
    LabelSets uvLabels;
    std::vector<GeoDetailConstPtr> uvLabelDetails;
    std::string uvLabelAttribute;
    U64 uvLabelComponentVersion = 0;
    ViewerMarkerOptions uvLabelMarkers;
    bool uvLabelsCollected = false;
    // Collecting walks every corner of the geometry, so it runs on a pool thread, one at a time.
    std::shared_ptr<UVLabelJob> uvLabelJob;
    std::shared_ptr<UVLabelNotify> uvLabelNotify = std::make_shared<UVLabelNotify>();
    GeoComponentEnum componentMode = eGeoComponentObjects;
    GeoComponentSelection componentSelection;
    U64 componentVersion = 0;
    std::vector<std::pair<GeoIndex, float>> falloff;
    U64 falloffVersion = 0;
    // The points the selected point guide was last authored with, in its order.
    std::vector<GeoIndex> selectedPoints;
    GeoSceneIndex* sceneIndex = nullptr;
    // What displayOverrides() returns, and what it was painted from: the convert, the scene index
    // its paths were mapped through, null for the stage's, and the visualiser. Need mutex.
    std::shared_ptr<const SceneDisplayOverrides> surfaceColours;
    std::weak_ptr<const GeoUsdConvert> surfaceColoursConvert;
    GeoSceneIndex* surfaceColoursIndex = nullptr;
    std::optional<GeoVisualiser> surfaceColoursVisualiser;
    GeoVisualiserPaint surfaceColoursPaint;
    // Built by prepareEdits() for the next editStage() to take: the template's wire with the hash
    // of the template it is of, and the surface colours with what they were painted from. Thread
    // syncing.
    std::optional<U64> preparedWireHash;
    TemplateWire preparedWire;
    std::weak_ptr<const GeoUsdConvert> preparedColoursConvert;
    GeoSceneIndex* preparedColoursIndex = nullptr;
    std::optional<GeoVisualiser> preparedColoursVisualiser;
    std::shared_ptr<const SceneDisplayOverrides> preparedColours;
    GeoVisualiserPaint preparedColoursPaint;
    bool hasPreparedColours = false;
    // Built by prepareEdits() for the next editStage() to take: the shown labels of one detail,
    // with the label keys and selection version they were collected at, per kind whether it was
    // collected. Thread syncing.
    struct PreparedLabels {
        GeoDetailConstPtr detail;
        std::array<std::vector<double>, eLabelCount> keys;
        U64 componentVersion = 0;
        std::array<bool, eLabelCount> collected {};
        LabelSets labels;
    };
    std::shared_ptr<PreparedLabels> preparedLabels;
    // The convert the served volumes were collected from, the volumes with the boxes read so far,
    // and the generation the reader's next boxes must carry to replace them. Need mutex.
    std::shared_ptr<const GeoUsdConvert> servedVolumesConvert;
    std::shared_ptr<const std::vector<SceneGuides::ServedVolume>> servedVolumes = std::make_shared<const std::vector<SceneGuides::ServedVolume>>();
    U64 servedVolumesGeneration = 0;
    // Held while the listener is called, so that clearing it waits for a call in progress.
    std::mutex servedVolumeListenerMutex;
    std::function<void()> servedVolumeListener;
    // The overlay scene index the guide prims and surfaces were last added to, and whether it
    // holds any of them.
    HdRetainedSceneIndexRefPtr guideOverlay;
    bool guideOverlayHasPrims = false;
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
    // The details editStage() collected the viewed geometry's labels from, and prepareEdits().
    U64 labelCollects = 0;
    U64 preparedLabelCollects = 0;
    // The world size of one logical pixel at the depth the view turns about; 0 before any view.
    double viewScale = 0.;
    std::map<std::string, GeoGuideSummary> guideSummary;
    std::shared_ptr<const SceneOverlayLines> overlay;
    std::vector<std::pair<std::string, GeoDetailConstPtr>> nodeGuides;
    U64 nodeGuideVersion = 0;
    std::map<std::string, GeoGuideSummary> nodeGuideSummary;
    std::string nodeGuideLayerIdentifier;

    std::atomic<bool> staged { false };
    std::atomic<bool> layerStaged { false };
    std::atomic<U64> refreshes { 0 };
    std::atomic<U64> refreshRebuilds { 0 };
    std::atomic<U64> refreshReadds { 0 };
    std::atomic<int> refreshFrame { 0 };
    std::atomic<bool> hasRefreshFrame { false };
    // editStage()'s, read under the stage lock it runs under.
    std::uint64_t stagedAtNs = 0;
    std::atomic<long long> shownPoints { -1 };
    std::atomic<U64> authoredPointerVersion { 0 };
    std::atomic<bool> nodeGuidesStaged { false };
    // Whether the node guide layer last authored holds any guide: guide purpose is drawn only
    // then over a stage that is not viewer geometry, so that stage's own guides show no longer
    // than a node guide does.
    std::atomic<bool> nodeGuidesAuthored { false };
    std::atomic<U64> authoredNodeGuideVersion { 0 };

    // Only while the geometry is staged as a layer: the overlay holds the guides otherwise.
    SdfLayerRefPtr guideLayer;
    SdfLayerRefPtr nodeGuideLayer;
    // The layer the guides were last authored to, null while they are in the overlay.
    SdfLayerRefPtr authoredLayer;
    // The overlay's guide prims, by name, and its surfaces.
    GuidePrimSources guideSources;
    SurfacePrimSources surfaceSources;
    std::shared_ptr<GeoViewerLayer> stagedGeometry;
    // The scene index stagedPayload() left the geometry to, null when it stacked its layer.
    GeoSceneIndex* stagedIndex = nullptr;
    // Whether editSceneIndex() has edited the geometry for the next editStage().
    bool geometryEditedAhead = false;
    // The material assignment of the payload stagedPayload() was last given, which the stack it
    // returns no longer carries.
    std::shared_ptr<const GeoMaterialAssignment> stagedBinding;
    // The syncing thread's: what prepareEdits() worked out for serving preparedDetail from
    // preparedIndex, which editStage() commits while it still applies and drops either way, and
    // the convert it serves, whose field queries may begin once prepare() has adopted into it.
    std::shared_ptr<const GeoSceneIndex::Prepared> prepared;
    std::shared_ptr<const GeoUsdConvert> preparedConvert;
    GeoDetailConstPtr preparedDetail;
    GeoSceneIndex* preparedIndex = nullptr;
    // The syncing thread's: what editStage() replaced, the details and converts last shown among
    // them, held so that finishEdits() frees them after the exclusive lock rather than under it.
    std::vector<std::shared_ptr<const void>> retired;
    bool authored = false;
    // The syncing thread's. converts holds the details authoredDetails names alive, so a pointer
    // equal to one of them is that detail.
    std::vector<const GeoDetail*> authoredDetails;
    GeoDisplayOptions authoredOptions;
    U64 authoredComponentVersion = 0;
    U64 authoredFalloffVersion = 0;
    bool authoredEdgeMarkers = false;
    std::array<std::vector<double>, eGuideCount> authoredGuideKeys;
    std::array<std::vector<double>, eLabelCount> authoredLabelKeys;
    // The hash of the template the template prims were last built from, none while none is drawn,
    // and what its markers and labels were built with.
    std::optional<U64> authoredTemplateHash;
    std::vector<double> authoredTemplateKey;
    // Per visualiser of authoredOptions, what its prims and labels were built from.
    std::vector<VisualiserState> authoredVisualisers;
    // Per detail of authoredDetails, what its guides near the pointer are found through.
    std::vector<GuideAnchorTrees> guideAnchors;
    std::map<std::string, GeoGuideSummary> summary;
    // The view scale the guides' widths were last authored at, 0 for none yet.
    double authoredViewScale = 0.;
    // How far back a tinted back face is set, sized by the details' bounds, which only a drawn
    // back face needs.
    bool backfaceOffsetValid = false;
    double backfaceOffset = 0.;

    // Collects the volumes index serves from served again, when that is a convert they were not
    // collected from, and queues the reading of their boxes. Reads no file: this runs under the
    // stage lock. Until a volume's box lands, the box last read at its path stands in.
    void refreshServedVolumes(const GeoSceneIndex* index,
                              const std::shared_ptr<const GeoUsdConvert>& served)
    {
        std::shared_ptr<const std::vector<SceneGuides::ServedVolume>> previous;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (served == servedVolumesConvert) {
                return;
            }
            previous = servedVolumes;
        }
        std::vector<SceneGuides::ServedVolume> collected;
        if (index && served) {
            for (const SdfPath& path : index->volumePaths()) {
                SceneGuides::ServedVolume volume;
                if (SceneGuides::collectServedVolume(*index, path, &volume)) {
                    collected.push_back(std::move(volume));
                }
            }
        }
        if (!collected.empty() && !previous->empty()) {
            std::unordered_map<std::string, GfRange3d> lastRead;
            for (const SceneGuides::ServedVolume& volume : *previous) {
                if (!volume.box.IsEmpty()) {
                    lastRead.emplace(volume.path, volume.box);
                }
            }
            for (SceneGuides::ServedVolume& volume : collected) {
                const auto it = lastRead.find(volume.path);
                if (it != lastRead.end()) {
                    volume.box = it->second;
                }
            }
        }
        U64 generation = 0;
        std::vector<SceneGuides::ServedVolume> toRead = collected;
        {
            std::lock_guard<std::mutex> lock(mutex);
            servedVolumesConvert = served;
            servedVolumes = std::make_shared<const std::vector<SceneGuides::ServedVolume>>(std::move(collected));
            generation = ++servedVolumesGeneration;
        }
        if (toRead.empty()) {
            volumeBoxReader.cancel();
        } else {
            volumeBoxReader.request(generation, std::move(toRead));
        }
    }

    // On the reader's thread.
    void publishServedVolumeBoxes(U64 generation,
                                  std::vector<SceneGuides::ServedVolume>&& volumes)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (generation != servedVolumesGeneration) {
                return;
            }
            servedVolumes = std::make_shared<const std::vector<SceneGuides::ServedVolume>>(std::move(volumes));
        }
        std::lock_guard<std::mutex> lock(servedVolumeListenerMutex);
        if (servedVolumeListener) {
            servedVolumeListener();
        }
    }

    GeoSceneIndex* targetIndex() const
    {
        std::lock_guard<std::mutex> lock(mutex);

        return sceneIndex;
    }

    void updateSurfaceColours(const std::shared_ptr<const GeoUsdConvert>& convert,
                              GeoSceneIndex* index,
                              const GeoDisplayOptions& shown)
    {
        std::optional<GeoVisualiser> visualiser;
        if (convert && shown.showVisualisers) {
            visualiser = firstActiveColourVisualiser(shown.visualisers);
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            if ((surfaceColoursConvert.lock() == convert) && (surfaceColoursIndex == index) && (surfaceColoursVisualiser == visualiser)) {
                return;
            }
        }
        std::shared_ptr<const SceneDisplayOverrides> painted;
        GeoVisualiserPaint paint;
        if (hasPreparedColours && (preparedColoursConvert.lock() == convert) && (preparedColoursIndex == index) && (preparedColoursVisualiser == visualiser)) {
            painted = std::move(preparedColours);
            paint = std::move(preparedColoursPaint);
        } else if (visualiser) {
            painted = paintSurfaceColours(*convert, index, *visualiser, &paint);
        }
        dropPreparedColours();
        std::lock_guard<std::mutex> lock(mutex);
        surfaceColoursPaint = std::move(paint);
        surfaceColours = painted;
        surfaceColoursConvert = convert;
        surfaceColoursIndex = index;
        surfaceColoursVisualiser = visualiser;
    }

    // Paints ahead the surface colours updateSurfaceColours() would, leaving those shown as they are.
    void prepareSurfaceColours(const std::shared_ptr<const GeoUsdConvert>& convert,
                               GeoSceneIndex* index,
                               const GeoDisplayOptions& shown)
    {
        std::optional<GeoVisualiser> visualiser;
        if (convert && shown.showVisualisers) {
            visualiser = firstActiveColourVisualiser(shown.visualisers);
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            if ((surfaceColoursConvert.lock() == convert) && (surfaceColoursIndex == index) && (surfaceColoursVisualiser == visualiser)) {
                return;
            }
        }
        if (hasPreparedColours && (preparedColoursConvert.lock() == convert) && (preparedColoursIndex == index) && (preparedColoursVisualiser == visualiser)) {
            return;
        }
        dropPreparedColours();
        if (visualiser) {
            preparedColours = paintSurfaceColours(*convert, index, *visualiser, &preparedColoursPaint);
        }
        preparedColoursConvert = convert;
        preparedColoursIndex = index;
        preparedColoursVisualiser = visualiser;
        hasPreparedColours = true;
    }

    void retire(std::shared_ptr<const void> held)
    {
        if (held) {
            retired.push_back(std::move(held));
        }
    }

    // Collects the labels shown on @p detail that the next edit would collect, as it would, unless
    // those prepared already are. Reads authoredDetails and authoredLabelKeys: thread syncing.
    void prepareLabels(const GeoDetailConstPtr& detail,
                       const GeoDisplayOptions& options,
                       const GeoComponentSelection& componentSelection,
                       U64 componentVersion)
    {
        MarkerContext ctx;
        const ViewerMarkerSettings& displayed = options.markers.resolved(eViewerMarkerCategoryDisplayed);
        const ViewerMarkerSettings& selected = options.markers.resolved(eViewerMarkerCategorySelected);
        ctx.settings[0] = &displayed;
        ctx.settings[1] = &selected;
        selectContext(componentSelection, &ctx);
        const bool detailChanged = !authored || (authoredDetails.size() != 1) || (authoredDetails.front() != detail.get());
        std::array<std::vector<double>, eLabelCount> keys;
        std::array<bool, eLabelCount> collect;
        bool anyCollect = false;
        for (int k = 0; k < eLabelCount; ++k) {
            const ViewerMarkerEnum marker = kLabelKinds[k].marker;
            keys[k] = labelKey(LabelKindEnum(k), ctx, componentVersion);
            collect[k] = (detailChanged || (keys[k] != authoredLabelKeys[k])) && (displayed.shown[marker] || selected.shown[marker]);
            anyCollect = anyCollect || collect[k];
        }
        if (!anyCollect) {
            preparedLabels.reset();

            return;
        }
        if (preparedLabels && (preparedLabels->detail == detail) && (preparedLabels->keys == keys) && (preparedLabels->componentVersion == componentVersion)
            && (preparedLabels->collected == collect)) {
            return;
        }
        std::shared_ptr<PreparedLabels> next = std::make_shared<PreparedLabels>();
        next->detail = detail;
        next->keys = std::move(keys);
        next->componentVersion = componentVersion;
        next->collected = collect;
        LabelAnchors anchors;
        collectLabels(*detail, ctx, collect, &anchors);
        for (int k = 0; k < eLabelCount; ++k) {
            if (collect[k]) {
                for (int bucket = 0; bucket < kBucketCount; ++bucket) {
                    next->labels[k][bucket] = bucketLabels(std::move(anchors[k][bucket]));
                }
            }
        }
        preparedLabels = std::move(next);
        std::lock_guard<std::mutex> lock(mutex);
        ++preparedLabelCollects;
    }

    void dropPreparedServe()
    {
        prepared.reset();
        preparedConvert.reset();
        preparedDetail.reset();
        preparedIndex = nullptr;
    }

    void dropPreparedColours()
    {
        preparedColours.reset();
        preparedColoursConvert.reset();
        preparedColoursIndex = nullptr;
        preparedColoursVisualiser.reset();
        preparedColoursPaint = GeoVisualiserPaint();
        hasPreparedColours = false;
    }

    // Needs mutex.
    void clearSurfaceColours()
    {
        surfaceColours.reset();
        surfaceColoursConvert.reset();
        surfaceColoursIndex = nullptr;
        surfaceColoursVisualiser.reset();
        surfaceColoursPaint = GeoVisualiserPaint();
    }

    static std::shared_ptr<const SceneDisplayOverrides> paintSurfaceColours(const GeoUsdConvert& convert,
                                                                            GeoSceneIndex* index,
                                                                            const GeoVisualiser& visualiser,
                                                                            GeoVisualiserPaint* paint)
    {
        paint->visualiser = visualiser;
        const GeoDetailConstPtr detail = convert.detail();
        if (!detail) {
            return std::shared_ptr<const SceneDisplayOverrides>();
        }
        const GeoAttribRampResult ramp = geoAttribRamp(*detail, visualiser);
        paint->hasRange = ramp.hasRange;
        paint->rangeMin = ramp.rangeMin;
        paint->rangeMax = ramp.rangeMax;
        paint->error = ramp.error;
        if (!ramp.ok()) {
            return std::shared_ptr<const SceneDisplayOverrides>();
        }
        auto overrides = std::make_shared<SceneDisplayOverrides>();
        const auto colours = asGfColours(ramp.colours);
        for (std::size_t part = 0; part < convert.partitionCount(); ++part) {
            GeoUsdConvert::ElementValues values = convert.partitionElementValues(part, ramp.elementClass, colours);
            if (values.interpolation.IsEmpty()) {
                continue;
            }
            const SdfPath& path = convert.partitionPath(part);
            SceneDisplayOverride& entry = (*overrides)[index ? index->indexPath(path) : path];
            entry.displayColor = std::move(values.values);
            entry.interpolation = values.interpolation;
        }
        if (overrides->empty()) {
            return std::shared_ptr<const SceneDisplayOverrides>();
        }

        return overrides;
    }

    // Whether the staged geometry is served from @p index, the scene index in force now.
    bool servesFromIndex(GeoSceneIndex* index) const
    {
        return stagedGeometry && index && (index == stagedIndex);
    }

    // The assignment @p index should serve: the staged one while the geometry is served from it.
    std::shared_ptr<const GeoMaterialAssignment> bindingFor(GeoSceneIndex* index) const
    {
        return servesFromIndex(index) ? stagedBinding : std::shared_ptr<const GeoMaterialAssignment>();
    }

    // Whether @p index serves another assignment than bindingFor() names. Each sync may carry a new
    // assignment object for the same binding, so they are told apart by content.
    bool bindingOwed(GeoSceneIndex* index) const
    {
        if (!index) {
            return false;
        }
        const std::shared_ptr<const GeoMaterialAssignment> served = index->materialBindings();
        const std::shared_ptr<const GeoMaterialAssignment> wanted = bindingFor(index);
        if (!served || !wanted) {
            return served != wanted;
        }

        return served->hash != wanted->hash;
    }

    struct AuthoredSurface {
        // Empty while it waits for its first, or for its first from another node.
        std::vector<GeoVDBDisplayMeshConstPtr> meshes;
        // The node the detail last shown at the path was evaluated from.
        NodeWPtr sourceNode;
    };
    // What the over at the path of each volume shown as an isosurface holds.
    std::map<SdfPath, AuthoredSurface> authoredSurfaces;
    // The mesher's landed count the surfaces were last collected at.
    std::atomic<U64> surfacesLanded { 0 };
    std::atomic<int> sdfSurfaces { 0 };
    std::atomic<int> sdfPending { 0 };
    // Whether syncs collect what probeSdfSurfaces() reads, and whether the next one owes it a
    // collection because probing was turned on since the last.
    std::atomic<bool> sdfProbing { false };
    std::function<void()> layerRefreshedHook;
    std::atomic<bool> sdfProbeOwed { false };
    // What probeSdfSurfaces() reads: each volume the last collection of surfaces showed. Needs
    // mutex.
    struct SdfProbeEntry {
        SdfPath path;
        bool ready = false;
        // Weak, so a probe never keeps a grid or a mesh the view has let go.
        std::vector<std::pair<std::weak_ptr<const GeoVDBGrid>, double>> levelSets;
        std::vector<std::weak_ptr<const GeoVDBDisplayMesh>> authored;
        // The overlay's source, read when probed; null once it leaves the overlay.
        SurfacePrimSourceHandle source;
        // An over in the guide layer is read at the sync instead, as only that thread edits it.
        bool layerServed = false;
        SurfaceArrays layerArrays;
    };
    std::vector<SdfProbeEntry> sdfProbe;

    // Last, so its thread stops before anything its listener reaches goes.
    GeoVDBDisplayMesher mesher;
    // Meshes of its own: request() replaces a mesher's whole queue, so sharing one would have
    // each cancel the other's work.
    LevelSetDisplay levelSets;
    SdfLayerRefPtr levelSetLayer;
    // After the mesher, so it stops first; its thread reaches the members above.
    ServedVolumeBoxReader volumeBoxReader { [this](U64 generation, std::vector<SceneGuides::ServedVolume>&& volumes) {
        publishServedVolumeBoxes(generation, std::move(volumes));
    } };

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

    // The overlay the guides are authored to now: @p index's while the geometry is served from it.
    HdRetainedSceneIndexRefPtr overlayFor(GeoSceneIndex* index) const
    {
        return servesFromIndex(index) ? index->overlay() : HdRetainedSceneIndexRefPtr();
    }

    // Whether guide prims are left in an overlay they are no longer authored to, or were taken
    // out of the one they are.
    bool overlayStale(GeoSceneIndex* index) const
    {
        const HdRetainedSceneIndexRefPtr target = overlayFor(index);
        std::lock_guard<std::mutex> lock(mutex);

        return (guideOverlayHasPrims && (guideOverlay != target)) || (!guideOverlayHasPrims && hasOverlaySources());
    }

    // Needs mutex.
    bool hasOverlaySources() const
    {
        return !guideSources.empty() || !surfaceSources.empty();
    }

    // Needs mutex. Drops @p source from what probeSdfSurfaces() reads, or every source for null.
    void forgetProbeSources(const SurfacePrimSourceHandle* source)
    {
        for (SdfProbeEntry& entry : sdfProbe) {
            if (!source || (entry.source == *source)) {
                entry.source.reset();
            }
        }
    }

    // Needs mutex. Takes the guide root and the surfaces out of guideOverlay, keeping their
    // sources, so that whether they are owed again is still known.
    void removeOverlayPrims()
    {
        HdSceneIndexObserver::RemovedPrimEntries entries { HdSceneIndexObserver::RemovedPrimEntry(guideRootPath()) };
        for (const auto& surface : surfaceSources) {
            entries.push_back(HdSceneIndexObserver::RemovedPrimEntry(surface.first));
        }
        guideOverlay->RemovePrims(entries);
        guideOverlayHasPrims = false;
        forgetProbeSources(nullptr);
    }

    // Needs no lock held. A merge folds an overlay mesh into a prim served at the same path, and
    // authorSurface never puts one where a prim is served, so one already there must leave first.
    void removeSurfacesUnder(const GeoSceneIndex& index,
                             const HdSceneIndexObserver::AddedPrimEntries& added)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!guideOverlay || authoredSurfaces.empty()) {
            return;
        }
        std::map<SdfPath, decltype(authoredSurfaces)::iterator> byOverlayPath;
        for (auto it = authoredSurfaces.begin(); it != authoredSurfaces.end(); ++it) {
            byOverlayPath.emplace(index.indexPath(it->first), it);
        }
        HdSceneIndexObserver::RemovedPrimEntries entries;
        for (const HdSceneIndexObserver::AddedPrimEntry& entry : added) {
            if (byOverlayPath.empty()) {
                break;
            }
            if (entry.primType.IsEmpty()) {
                continue;
            }
            const auto found = byOverlayPath.find(entry.primPath);
            if (found == byOverlayPath.end()) {
                continue;
            }
            const SurfacePrimSources::iterator source = surfaceSources.find(found->first);
            if (source != surfaceSources.end()) {
                forgetProbeSources(&source->second);
                surfaceSources.erase(source);
                entries.push_back(HdSceneIndexObserver::RemovedPrimEntry(found->first));
            }
            authoredSurfaces.erase(found->second);
            byOverlayPath.erase(found);
        }
        if (!entries.empty()) {
            guideOverlay->RemovePrims(entries);
        }
    }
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
            std::vector<SdfPath> purposed { convertOptions.rootPath };
            for (std::size_t partition = 0; partition < convert.partitionCount(); ++partition) {
                purposed.push_back(convert.partitionPath(partition));
            }
            for (const SdfPath& path : purposed) {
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
            setAttribute(root, "purpose", SdfValueTypeNames->Token, VtValue(guidePurpose), SdfVariabilityUniform);
        }
    }
    authoredNodeGuideVersion = version;
    nodeGuidesAuthored = !authored.empty();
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
    _imp->levelSets.setAdaptivity(options.sdfAdaptivity);

    return true;
}

GeoDisplayOptions
GeoDisplay::getOptions() const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return _imp->options;
}

ScenePayload
GeoDisplay::stagedPayload(const ScenePayload& payload,
                          std::string* error)
{
    bool nodeGuides;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        nodeGuides = !_imp->nodeGuides.empty();
    }
    const bool geometry = payload.getGeometry() != nullptr;
    // Stacked whenever geometry is viewed, so that guides coming and going only edit the layer.
    if ((geometry || nodeGuides) && !payload.isEmpty()) {
        if (!_imp->nodeGuideLayer) {
            _imp->nodeGuideLayer = SdfLayer::CreateAnonymous("natron-node-guides");
            std::lock_guard<std::mutex> lock(_imp->mutex);
            _imp->nodeGuideLayerIdentifier = _imp->nodeGuideLayer->GetIdentifier();
        }
        _imp->nodeGuidesStaged = true;
    } else if (_imp->nodeGuidesStaged.exchange(false)) {
        _imp->nodeGuidesAuthored = false;
        std::lock_guard<std::mutex> lock(_imp->mutex);
        _imp->nodeGuideSummary.clear();
        // Authored afresh once staged again, which brings the summary back.
        _imp->authoredNodeGuideVersion = ~U64(0);
    }
    ScenePayload staged = stagedGeometryPayload(payload, error);
    if (_imp->nodeGuidesStaged) {
        staged = SceneOps::appendLayer(staged, _imp->nodeGuideLayer, kNodeGuideLayerHash).withDrawRules(staged.getDrawRules()).withGeometry(staged.getGeometry());
    }
    if (payload.isEmpty()) {
        _imp->levelSets.reset();
        _imp->levelSetLayer.Reset();

        return staged;
    }
    if (!_imp->levelSetLayer) {
        _imp->levelSetLayer = SdfLayer::CreateAnonymous("natron-level-set-display");
    }

    return SceneOps::appendLayer(staged, _imp->levelSetLayer, kLevelSetLayerHash).withDrawRules(payload.getDrawRules());
}

ScenePayload
GeoDisplay::stagedGeometryPayload(const ScenePayload& payload,
                                  std::string* error)
{
    const std::shared_ptr<GeoViewerLayer>& geometry = payload.getGeometry();
    if (_imp->stagedGeometry && (_imp->stagedGeometry != geometry)) {
        _imp->stagedGeometry->closeLayer();
    }
    if (!geometry) {
        _imp->stagedGeometry.reset();
        _imp->stagedBinding.reset();
        _imp->stagedIndex = nullptr;
        _imp->dropPreparedServe();
        _imp->layerStaged = false;
        if (_imp->staged.exchange(false)) {
            _imp->authored = false;
            _imp->authoredDetails.clear();
            _imp->guideAnchors.clear();
            _imp->summary.clear();
            _imp->backfaceOffsetValid = false;
            _imp->authoredTemplateHash.reset();
            _imp->authoredTemplateKey.clear();
            _imp->authoredVisualisers.clear();
            _imp->guideLayer.Reset();
            _imp->preparedWireHash.reset();
            _imp->preparedWire = TemplateWire();
            _imp->preparedLabels.reset();
            _imp->dropPreparedColours();
            std::lock_guard<std::mutex> lock(_imp->mutex);
            _imp->converts.clear();
            _imp->clearSurfaceColours();
            _imp->selectedPoints.clear();
            _imp->labels = LabelSets();
            _imp->templateLabels = std::array<LabelSet, eLabelCount>();
            _imp->visualiserLabels.clear();
            _imp->guideSummary.clear();
            _imp->mesher.request(std::vector<GeoVDBDisplayMesher::Request>());
            _imp->sdfSurfaces = 0;
            _imp->sdfPending = 0;
            _imp->sdfProbe.clear();
        }

        return payload;
    }
    GeoSceneIndex* const index = _imp->targetIndex();
    bool layerStaged = false;
    const ScenePayload base = SceneOps::withGeometryLayer(payload, !index, &layerStaged, error);
    _imp->stagedGeometry = geometry;
    _imp->stagedBinding = payload.getGeometryBinding();
    _imp->stagedIndex = index;
    _imp->layerStaged = layerStaged;
    _imp->staged = true;
    if (index) {
        _imp->guideLayer.Reset();

        return base.withDrawRules(payload.getDrawRules());
    }
    if (!_imp->guideLayer) {
        _imp->guideLayer = SdfLayer::CreateAnonymous("natron-geometry-display");
    }

    return SceneOps::appendLayer(base, _imp->guideLayer, kGuideLayerHash).withDrawRules(payload.getDrawRules());
}

void
GeoDisplay::setGeometrySceneIndex(GeoSceneIndex* sceneIndex)
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    if (sceneIndex == _imp->sceneIndex) {
        return;
    }
    _imp->sceneIndex = sceneIndex;
    // The view may draw from that overlay again before this editor's next sync, or never sync it
    // again once it hands the view to another editor.
    if (_imp->guideOverlayHasPrims && (!sceneIndex || (sceneIndex->overlay() != _imp->guideOverlay))) {
        _imp->removeOverlayPrims();
    }
}

namespace {

// Whether the open layer of @p geometry holds another detail than the one it would be refreshed
// to, as GeoLayers::refresh() tells them apart.
bool
layerRefreshOwed(const GeoViewerLayer& geometry)
{
    const std::string& identifier = geometry.getIdentifier();
    const std::shared_ptr<const GeoUsdConvert> convert = geometry.layerConvert();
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

// The template served with @p geometry's frame, if it has one drawn.
std::optional<GeoViewerLayer::Template>
drawnTemplate(const GeoViewerLayer& geometry)
{
    std::optional<GeoViewerLayer::Template> shown = geometry.getTemplate();
    if (shown && !shown->detail) {
        shown.reset();
    }

    return shown;
}

std::optional<U64>
templateHashOf(const GeoViewerLayer& geometry)
{
    const std::optional<GeoViewerLayer::Template> shown = drawnTemplate(geometry);

    return shown ? std::optional<U64>(shown->hash) : std::nullopt;
}

} // namespace

bool
GeoDisplay::hasPendingEdits() const
{
    return hasGeometryEdits() || (_imp->levelSetLayer && _imp->levelSets.hasPendingEdits());
}

bool
GeoDisplay::setTimeCode(double timeCode)
{
    return _imp->levelSets.setTimeCode(timeCode);
}

bool
GeoDisplay::hasGeometryEdits() const
{
    if (_imp->nodeGuidesOwed()) {
        return true;
    }
    GeoSceneIndex* const index = _imp->targetIndex();
    const bool fromIndex = _imp->servesFromIndex(index);
    if ((index && !fromIndex && index->convert()) || _imp->overlayStale(index) || _imp->bindingOwed(index)) {
        return true;
    }
    // A renderer switched since the staging restages the geometry at the sync it asks for.
    if (!_imp->staged || (index != _imp->stagedIndex) || (!fromIndex && !_imp->guideLayer)) {
        return false;
    }
    if (!_imp->authored || (templateHashOf(*_imp->stagedGeometry) != _imp->authoredTemplateHash)) {
        return true;
    }
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        if (!(_imp->options == _imp->authoredOptions) || (_imp->componentVersion != _imp->authoredComponentVersion)
            || (_imp->falloffVersion != _imp->authoredFalloffVersion) || (_imp->viewScale != _imp->authoredViewScale) || _imp->nearPointerOwed()) {
            return true;
        }
    }
    if (((_imp->sdfPending > 0) && (_imp->mesher.getLandedCount() != _imp->surfacesLanded)) || _imp->sdfProbeOwed) {
        return true;
    }
    std::shared_ptr<const GeoUsdConvert> convert;
    if (fromIndex) {
        convert = index->convert();
        if (!convert || (convert->detail() != _imp->stagedGeometry->getDetail())) {
            return true;
        }
    } else {
        if (layerRefreshOwed(*_imp->stagedGeometry)) {
            return true;
        }
        convert = _imp->stagedGeometry->layerConvert();
    }
    if (convert && convert->detail()) {
        return (_imp->authoredDetails.size() != 1) || (_imp->authoredDetails.front() != convert->detail().get());
    }

    return !_imp->authoredDetails.empty();
}

void
GeoDisplay::prepareEdits()
{
    // For a caller that never called finishEdits() after the last edit.
    _imp->retired.clear();
    if (!_imp->staged || !_imp->stagedGeometry) {
        _imp->dropPreparedServe();
        _imp->preparedWireHash.reset();
        _imp->preparedWire = TemplateWire();
        _imp->preparedLabels.reset();
        _imp->dropPreparedColours();

        return;
    }
    GeoSceneIndex* const index = _imp->targetIndex();
    const bool fromIndex = _imp->servesFromIndex(index);
    std::shared_ptr<const GeoUsdConvert> convert;
    if (fromIndex) {
        // getDetail() rather than readDetail(): only the edit that serves it counts as a read.
        const GeoDetailConstPtr detail = _imp->stagedGeometry->getDetail();
        const std::shared_ptr<const GeoUsdConvert> served = index->convert();
        if (served && (served->detail() == detail)) {
            _imp->dropPreparedServe();
            convert = served;
        } else if (detail) {
            if (!_imp->prepared || (detail != _imp->preparedDetail) || (index != _imp->preparedIndex)) {
                _imp->dropPreparedServe();
                const std::shared_ptr<GeoUsdConvert> next = std::make_shared<GeoUsdConvert>(detail, GeoUsdConvertOptions());
                _imp->prepared = index->prepare(next);
                _imp->preparedConvert = next;
                _imp->preparedDetail = detail;
                _imp->preparedIndex = index;
            }
            convert = _imp->preparedConvert;
        } else {
            _imp->dropPreparedServe();
        }
    } else {
        _imp->dropPreparedServe();
        if ((index == _imp->stagedIndex) && !layerRefreshOwed(*_imp->stagedGeometry)) {
            convert = _imp->stagedGeometry->layerConvert();
        }
    }
    GeoDisplayOptions options;
    GeoComponentSelection componentSelection;
    U64 componentVersion = 0;
    bool labelShown = false;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        options = _imp->options;
        labelShown = anyLabelShown(options);
        if (labelShown) {
            componentSelection = _imp->componentSelection;
        }
        componentVersion = _imp->componentVersion;
    }
    if (convert && convert->detail()) {
        _imp->prepareSurfaceColours(convert, fromIndex ? index : nullptr, options);
        if (labelShown) {
            _imp->prepareLabels(convert->detail(), options, componentSelection, componentVersion);
        } else {
            _imp->preparedLabels.reset();
        }
    } else {
        _imp->preparedLabels.reset();
    }
    const std::optional<GeoViewerLayer::Template> shownTemplate = drawnTemplate(*_imp->stagedGeometry);
    if (shownTemplate && (!_imp->authored || (shownTemplate->hash != _imp->authoredTemplateHash)) && (shownTemplate->hash != _imp->preparedWireHash)) {
        _imp->preparedWire = TemplateWire();
        collectTemplateWire(*shownTemplate->detail, &_imp->preparedWire);
        _imp->preparedWireHash = shownTemplate->hash;
    }
}

void
GeoDisplay::prepareSharedEdits(const SceneStage& stage)
{
    if (_imp->levelSetLayer) {
        _imp->levelSets.prepare(stage.getStage(), _imp->levelSetLayer);
    }
}

bool
GeoDisplay::editStage(SceneStage& stage,
                      bool* renderChanged)
{
    bool edited = false;
    if (std::exchange(_imp->geometryEditedAhead, false)) {
        if (renderChanged) {
            *renderChanged = false;
        }
    } else {
        edited = editGeometry(stage, renderChanged);
    }
    // After the geometry, so that a native volume it already shows as a mesh is no longer a
    // volume here.
    const UsdStageRefPtr& usdStage = stage.getStage();
    const bool composed = _imp->levelSetLayer && usdStage && usdStage->HasLocalLayer(_imp->levelSetLayer);
    if (composed && _imp->levelSets.edit(usdStage, _imp->levelSetLayer)) {
        edited = true;
        if (renderChanged) {
            *renderChanged = true;
        }
    }

    return edited;
}

bool
GeoDisplay::editSceneIndex(SceneStage& stage,
                           bool* renderChanged)
{
    _imp->geometryEditedAhead = false;
    // With a scene index, editGeometry() edits that and its overlay, never the stage.
    if (!_imp->targetIndex()) {
        if (renderChanged) {
            *renderChanged = false;
        }

        return false;
    }
    const bool edited = editGeometry(stage, renderChanged);
    _imp->geometryEditedAhead = true;

    return edited;
}

bool
GeoDisplay::editGeometry(SceneStage& stage,
                         bool* renderChanged)
{
    if (renderChanged) {
        *renderChanged = false;
    }
    const bool nodeGuidesEdited = _imp->authorNodeGuides();
    const std::shared_ptr<const GeoSceneIndex::Prepared> prepared = std::move(_imp->prepared);
    const GeoDetailConstPtr preparedDetail = std::move(_imp->preparedDetail);
    GeoSceneIndex* const preparedIndex = std::exchange(_imp->preparedIndex, nullptr);
    _imp->retire(prepared);
    _imp->retire(preparedDetail);
    _imp->retire(std::move(_imp->preparedConvert));
    const std::shared_ptr<Implementation::PreparedLabels> preparedLabels = std::move(_imp->preparedLabels);
    _imp->retire(preparedLabels);
    GeoSceneIndex* const index = _imp->targetIndex();
    const bool fromIndex = _imp->servesFromIndex(index);
    bool edited = false;
    if (index && !fromIndex && index->materialBindings()) {
        index->setMaterialBindings(nullptr);
        edited = true;
    }
    if (index && !fromIndex && index->convert()) {
        _imp->retire(index->servedPrims());
        index->update(nullptr);
        edited = true;
    }
    // The guides leave an overlay they are no longer authored to, and are authored again in full
    // wherever they go.
    const HdRetainedSceneIndexRefPtr guideOverlay = _imp->overlayFor(index);
    const SdfLayerRefPtr layer = (!fromIndex && _imp->staged && (index == _imp->stagedIndex)) ? _imp->guideLayer : SdfLayerRefPtr();
    bool retargeted = (layer != _imp->authoredLayer);
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        const bool removedElsewhere = !_imp->guideOverlayHasPrims && _imp->hasOverlaySources();
        if ((guideOverlay != _imp->guideOverlay) || removedElsewhere) {
            if (_imp->guideOverlayHasPrims) {
                _imp->removeOverlayPrims();
                edited = true;
            }
            _imp->guideOverlay = guideOverlay;
            _imp->guideOverlayHasPrims = false;
            _imp->guideSources.clear();
            _imp->surfaceSources.clear();
            _imp->forgetProbeSources(nullptr);
            retargeted = true;
        }
    }
    if (retargeted) {
        _imp->authoredLayer = layer;
        _imp->authored = false;
        _imp->summary.clear();
        _imp->authoredSurfaces.clear();
        std::lock_guard<std::mutex> lock(_imp->mutex);
        _imp->sdfProbe.clear();
    }
    if (!fromIndex) {
        _imp->refreshServedVolumes(nullptr, nullptr);
    }
    if (!_imp->staged || (!guideOverlay && !layer)) {
        {
            std::lock_guard<std::mutex> lock(_imp->mutex);
            _imp->clearSurfaceColours();
            _imp->sdfProbe.clear();
        }
        _imp->sdfProbeOwed = false;
        if (renderChanged) {
            *renderChanged = edited;
        }

        return edited || nodeGuidesEdited;
    }
    std::shared_ptr<const GeoUsdConvert> convert;
    NodeWPtr sourceNode;
    // False when the node the shown detail came from is not known for sure.
    bool sourceKnown = true;
    if (fromIndex) {
        const GeoDetailConstPtr detail = _imp->stagedGeometry->readDetail(&sourceNode);
        const std::shared_ptr<const GeoUsdConvert> served = index->convert();
        if (!served || (served->detail() != detail)) {
            const auto beforeAdding = [&](const HdSceneIndexObserver::AddedPrimEntries& added) {
                _imp->removeSurfacesUnder(*index, added);
            };
            _imp->retire(index->servedPrims());
            if (prepared && (preparedIndex == index) && (preparedDetail == detail)) {
                index->commit(*prepared, beforeAdding);
            } else {
                index->update(std::make_shared<GeoUsdConvert>(detail, GeoUsdConvertOptions()), beforeAdding);
            }
            edited = true;
            // Showing the geometry at all is not an edit of it in place.
            if (served) {
                ++_imp->refreshes;
            }
        }
        if (_imp->bindingOwed(index)) {
            index->setMaterialBindings(_imp->stagedBinding);
            edited = true;
        }
        convert = index->convert();
        _imp->refreshServedVolumes(index, convert);
    } else if (index == _imp->stagedIndex) {
        ResyncCounter counter(stage.getStage());
        bool layerEdited = false;
        std::string error;
        _imp->stagedGeometry->refreshLayer(&layerEdited, &error);
        if (layerEdited) {
            edited = true;
            ++_imp->refreshes;
            _imp->refreshRebuilds += counter.resyncs;
        }
        convert = _imp->stagedGeometry->layerConvert();
        if (_imp->layerRefreshedHook) {
            _imp->layerRefreshedHook();
        }
        // The layer reads its detail itself, so a detail served since then has another node.
        sourceKnown = convert && (convert->detail() == _imp->stagedGeometry->getDetail(&sourceNode));
    }
    if (renderChanged) {
        *renderChanged = edited;
    }
    int frame = 0;
    if (_imp->stagedGeometry->getServedFrame(&frame)) {
        if (edited || !_imp->hasRefreshFrame || (_imp->refreshFrame != frame)) {
            _imp->stagedAtNs = std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        }
        _imp->refreshFrame = frame;
        _imp->hasRefreshFrame = true;
    }

    _imp->shownPoints = (convert && convert->detail()) ? (long long)convert->detail()->pointCount() : -1LL;

    std::vector<std::shared_ptr<const GeoUsdConvert>> converts;
    std::vector<const GeoDetail*> details;
    if (convert && convert->detail()) {
        details.push_back(convert->detail().get());
        converts.push_back(convert);
    }
    GeoDisplayOptions options;
    GeoComponentEnum componentMode;
    GeoComponentSelection componentSelection;
    U64 componentVersion;
    std::vector<std::pair<GeoIndex, float>> falloff;
    U64 falloffVersion;
    U64 pointerVersion;
    double viewScale = 0.;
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
        viewScale = _imp->viewScale;
        convertsChanged = (converts != _imp->converts);
        // Also keeps the details last authored alive while the new ones are compared with them.
        for (const std::shared_ptr<const GeoUsdConvert>& last : _imp->converts) {
            _imp->retire(last);
        }
    }
    _imp->updateSurfaceColours(convert, fromIndex ? index : nullptr, options);

    const ViewerMarkerOptions& markers = options.markers;
    const ViewerMarkerSettings& displayed = markers.resolved(eViewerMarkerCategoryDisplayed);
    const ViewerMarkerSettings& selected = markers.resolved(eViewerMarkerCategorySelected);
    ctx.settings[0] = &displayed;
    ctx.settings[1] = &selected;
    // Components are numbered, and so selected, in the one detail viewed only.
    const bool single = (converts.size() == 1);
    if (single) {
        selectContext(componentSelection, &ctx);
    }
    // Picking points shows every point as a marker, so that what can be picked is seen.
    const bool markAllPoints = (componentMode == eGeoComponentPoints) && single;
    const bool markAllEdges = (componentMode == eGeoComponentEdges) && single;

    // Each guide and label set is rebuilt only for a change of what it is drawn from: a pick
    // touches the selection's guides and only those markers and labels kept by category or shown
    // on the selected components alone, which on a dense mesh leaves every other point's marker
    // and label as it is. The pointer moving rebuilds only the guides shown near it, from the
    // components near it.
    const bool detailsChanged = !_imp->authored || (details != _imp->authoredDetails);
    GuideInputChanges inputs;
    if (_imp->authored && (details.size() == _imp->authoredDetails.size())) {
        inputs.geometry = inputs.normals = inputs.packed = inputs.groups = false;
        for (std::size_t d = 0; d < details.size(); ++d) {
            const GuideInputChanges c = guideInputChanges(*_imp->authoredDetails[d], *details[d], options.highlightGroups);
            inputs.geometry = inputs.geometry || c.geometry;
            inputs.normals = inputs.normals || c.normals;
            inputs.packed = inputs.packed || c.packed;
            inputs.groups = inputs.groups || c.groups;
        }
    }
    const bool pointerMoved = (pointerVersion != _imp->authoredPointerVersion);
    std::array<bool, eGuideCount> guideOwed;
    GuideBuckets nearOwed {};
    std::array<std::vector<double>, eGuideCount> guideKeys;
    bool anyGuideOwed = false, anyNearOwed = false;
    for (int g = 0; g < eGuideCount; ++g) {
        guideKeys[g] = guideKey(MarkerGuideEnum(g), ctx, markAllPoints, componentVersion);
        const bool readsNormals = (g == eGuideNormals) || (g == eGuidePrimitiveNormals);
        guideOwed[g] = inputs.geometry || (readsNormals && inputs.normals) || (guideKeys[g] != _imp->authoredGuideKeys[g]);
        for (int bucket = 0; bucket < kBucketCount; ++bucket) {
            nearOwed[g][bucket] = !guideOwed[g] && pointerMoved && guideNearPointer(MarkerGuideEnum(g), bucket, ctx, markAllPoints);
            anyNearOwed = anyNearOwed || nearOwed[g][bucket];
        }
        anyGuideOwed = anyGuideOwed || guideOwed[g] || anyNearOwed;
    }
    // A hidden kind is still owed, so that labels of an older detail are cleared, but has nothing
    // to collect; showing it again changes its key, which collects it from the detail then viewed.
    std::array<bool, eLabelCount> labelOwed;
    std::array<bool, eLabelCount> labelCollect;
    std::array<std::vector<double>, eLabelCount> labelKeys;
    bool anyLabelOwed = false, anyLabelCollect = false;
    for (int k = 0; k < eLabelCount; ++k) {
        const ViewerMarkerEnum marker = kLabelKinds[k].marker;
        labelKeys[k] = labelKey(LabelKindEnum(k), ctx, componentVersion);
        labelOwed[k] = detailsChanged || (labelKeys[k] != _imp->authoredLabelKeys[k]);
        labelCollect[k] = labelOwed[k] && (displayed.shown[marker] || selected.shown[marker]);
        anyLabelOwed = anyLabelOwed || labelOwed[k];
    }
    // Labels prepareEdits() collected at the same keys, from the same detail and selection, are
    // those this edit would collect.
    std::array<bool, eLabelCount> labelPrepared {};
    const bool preparedLabelsApply = preparedLabels && single && (preparedLabels->detail.get() == details.front())
        && (preparedLabels->componentVersion == componentVersion);
    for (int k = 0; k < eLabelCount; ++k) {
        labelPrepared[k] = preparedLabelsApply && labelCollect[k] && preparedLabels->collected[k] && (preparedLabels->keys[k] == labelKeys[k]);
        labelCollect[k] = labelCollect[k] && !labelPrepared[k];
        anyLabelCollect = anyLabelCollect || labelCollect[k];
    }
    const bool highlightOwed = inputs.geometry || inputs.packed || inputs.groups || (options.highlightGroups != _imp->authoredOptions.highlightGroups);
    const bool packedOwed = inputs.geometry || inputs.packed;
    const bool selectionOwed = inputs.geometry || inputs.packed || (componentVersion != _imp->authoredComponentVersion);
    const bool falloffOwed = (inputs.geometry && !falloff.empty()) || (falloffVersion != _imp->authoredFalloffVersion);
    const bool edgeMarkersOwed = inputs.geometry || (markAllEdges != _imp->authoredEdgeMarkers);
    // Read before the meshes are looked up, so one landing after that brings another edit.
    const U64 landed = _imp->mesher.getLandedCount();
    // Any new detail or convert: the volumes are found through the convert's partitions, and only
    // a surface whose meshes differ is authored again.
    const bool surfacesOwed = detailsChanged || convertsChanged || (options.sdfAdaptivity != _imp->authoredOptions.sdfAdaptivity)
        || ((_imp->sdfPending > 0) && (landed != _imp->surfacesLanded)) || _imp->sdfProbeOwed;
    const bool optionsChanged = !(options == _imp->authoredOptions);
    // A Marker visualiser is built again for another detail, attribute or setting of its own, and
    // not for a size, which only changes the width of its prims.
    const std::size_t visualiserCount = options.visualisers.size();
    std::vector<VisualiserState> visualiserStates(visualiserCount);
    std::vector<bool> visualiserOwed(visualiserCount, false);
    std::vector<bool> visualiserGone(visualiserCount, false);
    bool anyVisualiserOwed = _imp->authoredVisualisers.size() != visualiserCount;
    for (std::size_t i = 0; i < visualiserCount; ++i) {
        const GeoVisualiser& visualiser = options.visualisers[i];
        visualiserStates[i] = visualiserState(visualiser, options.showVisualisers, displayed, componentVersion);
        const bool authoredBefore = (i < _imp->authoredVisualisers.size());
        if (!visualiserStates[i].drawn) {
            visualiserGone[i] = authoredBefore && _imp->authoredVisualisers[i].drawn;
        } else {
            bool changed = !authoredBefore || (visualiserStates[i] != _imp->authoredVisualisers[i]) || inputs.geometry;
            for (std::size_t d = 0; !changed && (d < details.size()); ++d) {
                for (const GeoAttribClassEnum cls : { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive }) {
                    if (_imp->authoredDetails[d]->findAttribute(cls, visualiser.attribute) != details[d]->findAttribute(cls, visualiser.attribute)) {
                        changed = true;
                        break;
                    }
                }
            }
            visualiserOwed[i] = changed;
        }
        anyVisualiserOwed = anyVisualiserOwed || visualiserOwed[i] || visualiserGone[i];
    }
    const bool viewScaleChanged = (viewScale != _imp->authoredViewScale);
    // The template is rebuilt only for another template, or for markers or labels turned on or
    // off on it: a size alone changes its widths.
    const std::optional<GeoViewerLayer::Template> shownTemplate = drawnTemplate(*_imp->stagedGeometry);
    const std::optional<U64> templateHash = shownTemplate ? std::optional<U64>(shownTemplate->hash) : std::nullopt;
    const ViewerMarkerSettings& templated = markers.resolved(eViewerMarkerCategoryTemplate);
    const std::vector<double> templateKey = templateMarkerKey(templated);
    const bool templateWireOwed = !_imp->authored || (templateHash != _imp->authoredTemplateHash);
    const bool templateMarkersOwed = templateWireOwed || (templateKey != _imp->authoredTemplateKey);
    _imp->authoredOptions = options;
    _imp->authoredComponentVersion = componentVersion;
    _imp->authoredFalloffVersion = falloffVersion;
    _imp->authoredPointerVersion = pointerVersion;
    _imp->authoredViewScale = viewScale;
    if (!anyGuideOwed && !anyLabelOwed && !highlightOwed && !selectionOwed && !falloffOwed && !edgeMarkersOwed && !convertsChanged && !optionsChanged
        && !surfacesOwed && !viewScaleChanged && !templateMarkersOwed && !anyVisualiserOwed) {
        return edited || nodeGuidesEdited;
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
            if (surface.ready || (surface.bounds == GeoBounds())) {
                continue;
            }
            if (!surface.inPrototype) {
                addBox(&sdfPendingBounds, surface.bounds);
            } else if (guideOverlay) {
                // One box per instance, where the instancer draws the volume's isosurface. The guide
                // layer has no scene index to place them by, so it shows none.
                for (const GfMatrix4d& world : SceneGuides::drawnTransforms(*index, index->indexPath(surface.path))) {
                    addBox(&sdfPendingBounds, surface.bounds, world);
                }
            }
        }
    }
    if (inputs.geometry) {
        _imp->backfaceOffsetValid = false;
        _imp->guideAnchors.clear();
    }
    // Sized in screen pixels, so that markers keep their size on screen as the geometry spreads
    // or the camera moves; a camera move only resizes them. With no view yet, one pixel is taken
    // as a thousandth of a scene unit.
    const double worldPerPixel = (viewScale > 0.) ? viewScale : 0.001;
    const float markerWidth = float(kViewerMarkerPointPixels * worldPerPixel);
    const float lineWidth = float(kViewerMarkerLinePixels * worldPerPixel);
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
    // The back faces are set back by a share of the bounds rather than of a pixel, so that their
    // points stay as they are when the view moves.
    if (!_imp->backfaceOffsetValid
        && (guideBuilt[eGuideBackfaces] || nearOwed[eGuideBackfaces][0] || nearOwed[eGuideBackfaces][1])) {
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
        _imp->backfaceOffset = diagonal * 0.001;
        _imp->backfaceOffsetValid = true;
    }
    ctx.backfaceOffset = _imp->backfaceOffset;
    if (anyNearOwed) {
        _imp->guideAnchors.resize(details.size());
    }
    MarkerGuides guides;
    ExtraGuides extras;
    LabelSets labels;
    U64 labelCollects = 0;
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
            if (highlightOwed || packedOwed) {
                collectExtraGuides(detail, options, highlightOwed, packedOwed, &extras);
            }
            if (anyLabelCollect) {
                collectLabels(detail, ctx, labelCollect, &anchors);
                ++labelCollects;
            }
        }
        for (int k = 0; k < eLabelCount; ++k) {
            if (labelCollect[k]) {
                for (int bucket = 0; bucket < kBucketCount; ++bucket) {
                    labels[k][bucket] = bucketLabels(std::move(anchors[k][bucket]));
                }
            } else if (labelPrepared[k]) {
                labels[k] = std::move(preparedLabels->labels[k]);
            }
        }
    }
    std::vector<GuideBuffer> visualiserVectors(visualiserCount);
    std::vector<LabelSet> visualiserLabelSets(visualiserCount);
    for (std::size_t i = 0; i < visualiserCount; ++i) {
        if (!visualiserOwed[i]) {
            continue;
        }
        const GeoVisualiser& visualiser = options.visualisers[i];
        const bool vectors = (visualiser.markerStyle == eGeoVisualiserMarkerVector);
        const bool wantSelected = !vectors && (visualiser.visibility == eViewerMarkerVisibilitySelectedOnly);
        std::vector<LabelAnchor> anchors;
        std::vector<double> values;
        int tuple = 0;
        for (const std::shared_ptr<const GeoUsdConvert>& convert : converts) {
            const GeoDetail& detail = *convert->detail();
            VisualiserElements elements;
            if (!collectVisualiserElements(detail, visualiser, ctx, wantSelected, &elements)) {
                continue;
            }
            if (vectors) {
                appendVisualiserVectors(detail, visualiser, elements, displayed.vectorScale, &visualiserVectors[i]);
            } else {
                tuple = elements.tuple;
                appendVisualiserLabels(visualiser, elements, &anchors, &values);
            }
        }
        if (!vectors && !anchors.empty()) {
            LabelSet set = bucketLabels(std::move(anchors));
            set.values = std::move(values);
            set.tuple = tuple;
            for (int c = 0; c < 3; ++c) {
                set.colour[c] = std::clamp(int(std::lround(visualiser.fixedColour[std::size_t(c)] * 255.f)), 0, 255);
            }
            set.nearPointer = (visualiser.visibility == eViewerMarkerVisibilityNearPointer);
            visualiserLabelSets[i] = std::move(set);
        }
    }
    if (selectionOwed && single) {
        collectSelectionGuides(*converts.front()->detail(), componentSelection, &selectedPoints, &extras);
    }
    VtVec3fArray edgeMarkers;
    if (edgeMarkersOwed && markAllEdges) {
        collectEdgeMarkers(*converts.front()->detail(), &edgeMarkers);
    }
    // The template has no selection and is not rebuilt as the pointer moves: its marker guides
    // shown on selected components or near the pointer only are empty, and its labels shown near
    // the pointer are told apart at paint.
    TemplateWire templateWire;
    MarkerGuides templateGuides;
    std::array<LabelSet, eLabelCount> templateLabels;
    if (shownTemplate) {
        const GeoDetail& detail = *shownTemplate->detail;
        if (templateWireOwed) {
            if (_imp->preparedWireHash == templateHash) {
                templateWire = std::move(_imp->preparedWire);
                _imp->preparedWire = TemplateWire();
                _imp->preparedWireHash.reset();
            } else {
                collectTemplateWire(detail, &templateWire);
            }
        }
        if (templateMarkersOwed) {
            MarkerContext templateCtx;
            templateCtx.settings[0] = &templated;
            templateCtx.settings[1] = &templated;
            GuideBuckets wanted {};
            bool anyWanted = false;
            for (int g = 0; g < eGuideCount; ++g) {
                wanted[g][0] = templated.shown[kMarkerGuides[g].marker];
                anyWanted = anyWanted || wanted[g][0];
            }
            if (wanted[eGuideBackfaces][0] && (detail.pointCount() > 0)) {
                templateCtx.backfaceOffset = backfaceOffsetWithin(geoDetailBounds(detail));
            }
            if (anyWanted) {
                collectMarkerGuides(detail, GuideCollector(detail, templateCtx, wanted, false, &templateGuides));
            }
            std::array<bool, eLabelCount> labelled;
            bool anyLabelled = false;
            for (int k = 0; k < eLabelCount; ++k) {
                labelled[k] = templated.shown[kLabelKinds[k].marker];
                anyLabelled = anyLabelled || labelled[k];
            }
            if (anyLabelled) {
                LabelAnchors anchors;
                collectLabels(detail, templateCtx, labelled, &anchors);
                for (int k = 0; k < eLabelCount; ++k) {
                    templateLabels[k] = bucketLabels(std::move(anchors[k][0]));
                }
            }
        }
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
    const std::unique_ptr<GuideWriter> writer(guideOverlay ? new GuideWriter(guideOverlay, &_imp->guideSources, index, &_imp->surfaceSources)
                                                           : new GuideWriter(layer));
    const auto removed = [&summary, &writer](const std::string& name) {
        writer->remove(name);
        summary.erase(name);
    };
    const auto resized = [&summary, &writer](const std::string& name,
                                             float width) {
        if (writer->setWidth(name, width)) {
            summary[name].width = width;
        }
    };
    {
        if (writer->valid()) {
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
                            resized(name, width);
                        }
                        continue;
                    }
                    const GuideBuffer& buffer = guides[g][bucket];
                    // The point picks look the layer's markers up by number, so there they are
                    // authored even empty.
                    const bool keep = !guideOverlay && (g == eGuidePointMarkers) && markAllPoints && (bucket == 0);
                    if ((guideBuilt[g] || nearOwed[g][bucket]) && (keep || !buffer.points.empty())) {
                        writer->author(name, info.shape, buffer, width, GfVec3f(info.colour[0], info.colour[1], info.colour[2]));
                        authored(name, buffer.elementCount(info.shape), width);
                    } else {
                        removed(name);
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
                    removed(name);
                }
                for (std::size_t g = 0; g < options.highlightGroups.size(); ++g) {
                    const std::array<float, 3>& c = options.highlightGroups[g].colour;
                    const GfVec3f colour(c[0], c[1], c[2]);
                    const std::string pointsName = kHighlightPointsName + std::to_string(g);
                    const std::string edgesName = kHighlightEdgesName + std::to_string(g);
                    const HighlightGuides empty;
                    const HighlightGuides& built = (g < extras.highlights.size()) ? extras.highlights[g] : empty;
                    if (!built.points.empty()) {
                        writer->author(pointsName, false, built.points, highlightPoint, colour);
                        authored(pointsName, int(built.points.size()), highlightPoint);
                    } else {
                        removed(pointsName);
                    }
                    if (!built.edges.empty()) {
                        writer->author(edgesName, true, built.edges, highlightLine, colour);
                        authored(edgesName, int(built.edges.size() / 2), highlightLine);
                    } else {
                        removed(edgesName);
                    }
                }
            } else {
                for (std::size_t g = 0; g < options.highlightGroups.size(); ++g) {
                    resized(kHighlightPointsName + std::to_string(g), highlightPoint);
                    resized(kHighlightEdgesName + std::to_string(g), highlightLine);
                }
            }
            const float packedLine = viewerMarkerLineWidth(displayed, lineWidth, false);
            if (packedOwed) {
                if (!extras.packedBounds.empty()) {
                    writer->author(kPackedBoundsName, true, extras.packedBounds, packedLine, GfVec3f(0.35f, 0.9f, 0.45f));
                    authored(kPackedBoundsName, int(extras.packedBounds.size() / 2), packedLine);
                } else {
                    removed(kPackedBoundsName);
                }
            } else {
                resized(kPackedBoundsName, packedLine);
            }
            const float edgeLine = viewerMarkerLineWidth(displayed, lineWidth, false);
            if (edgeMarkersOwed) {
                if (!edgeMarkers.empty()) {
                    writer->author(kEdgeMarkersName, true, edgeMarkers, edgeLine, kEdgeMarkerColour);
                    authored(kEdgeMarkersName, int(edgeMarkers.size() / 2), edgeLine);
                } else {
                    removed(kEdgeMarkersName);
                }
            } else {
                resized(kEdgeMarkersName, edgeLine);
            }
            const float selectedPoint = viewerMarkerPointWidth(selected, markerWidth, true);
            const float selectedLine = viewerMarkerLineWidth(selected, lineWidth, true);
            if (selectionOwed) {
                if (!extras.selectedPoints.empty()) {
                    writer->author(kSelectedPointsName, false, extras.selectedPoints, selectedPoint, kSelectionColour);
                    authored(kSelectedPointsName, int(extras.selectedPoints.size()), selectedPoint);
                } else {
                    removed(kSelectedPointsName);
                }
                if (!extras.selectedPrimitives.empty()) {
                    writer->author(kSelectedPrimitivesName, true, extras.selectedPrimitives, selectedLine, kSelectionColour);
                    authored(kSelectedPrimitivesName, int(extras.selectedPrimitives.size() / 2), selectedLine);
                } else {
                    removed(kSelectedPrimitivesName);
                }
                if (!extras.selectedEdges.empty()) {
                    writer->author(kSelectedEdgesName, true, extras.selectedEdges, selectedLine, kSelectionColour);
                    authored(kSelectedEdgesName, int(extras.selectedEdges.size() / 2), selectedLine);
                } else {
                    removed(kSelectedEdgesName);
                }
            } else {
                resized(kSelectedPointsName, selectedPoint);
                resized(kSelectedPrimitivesName, selectedLine);
                resized(kSelectedEdgesName, selectedLine);
            }
            if (falloffOwed) {
                if (!falloffPoints.empty()) {
                    writer->authorColoured(kFalloffPointsName, falloffPoints, falloffColours, markerWidth * 2.5f);
                } else {
                    writer->remove(kFalloffPointsName);
                }
            } else {
                writer->setWidth(kFalloffPointsName, markerWidth * 2.5f);
            }
            const float pendingLine = viewerMarkerLineWidth(displayed, lineWidth, false);
            if (surfacesOwed) {
                if (!sdfPendingBounds.empty()) {
                    writer->author(kSdfPendingName, true, sdfPendingBounds, pendingLine, kSdfPendingColour);
                    authored(kSdfPendingName, int(sdfPendingBounds.size() / 2), pendingLine);
                } else {
                    removed(kSdfPendingName);
                }
            } else {
                resized(kSdfPendingName, pendingLine);
            }
            const float templateLine = viewerMarkerLineWidth(templated, lineWidth, false);
            const float templatePoint = viewerMarkerPointWidth(templated, markerWidth, false);
            if (templateWireOwed) {
                if (!templateWire.segments.empty()) {
                    writer->author(kTemplateWireName, true, templateWire.segments, templateLine, kTemplateColour);
                    authored(kTemplateWireName, int(templateWire.segments.size() / 2), templateLine);
                } else {
                    removed(kTemplateWireName);
                }
                if (!templateWire.curves.counts.empty()) {
                    writer->author(kTemplateCurvesName, eGuideShapeCurves, templateWire.curves, templateLine, kTemplateColour);
                    authored(kTemplateCurvesName, templateWire.curves.elementCount(eGuideShapeCurves), templateLine);
                } else {
                    removed(kTemplateCurvesName);
                }
                if (!templateWire.points.empty()) {
                    writer->author(kTemplatePointsName, false, templateWire.points, templatePoint, kTemplateColour);
                    authored(kTemplatePointsName, int(templateWire.points.size()), templatePoint);
                } else {
                    removed(kTemplatePointsName);
                }
            } else {
                resized(kTemplateWireName, templateLine);
                resized(kTemplateCurvesName, templateLine);
                resized(kTemplatePointsName, templatePoint);
            }
            for (int g = 0; g < eGuideCount; ++g) {
                const MarkerGuideInfo& info = kMarkerGuides[g];
                const std::string name = std::string(kTemplatePrefix) + info.name;
                float width = 0.f;
                if (info.shape == eGuideShapePoints) {
                    width = viewerMarkerPointWidth(templated, markerWidth, false) * ((g == eGuideVertexMarkers) ? 0.75f : 1.f);
                } else if (info.shape != eGuideShapeMesh) {
                    width = viewerMarkerLineWidth(templated, lineWidth, false);
                }
                if (!templateMarkersOwed) {
                    if (info.shape != eGuideShapeMesh) {
                        resized(name, width);
                    }
                    continue;
                }
                const GuideBuffer& buffer = templateGuides[g][0];
                if (!buffer.points.empty()) {
                    writer->author(name, info.shape, buffer, width, GfVec3f(info.colour[0], info.colour[1], info.colour[2]));
                    authored(name, buffer.elementCount(info.shape), width);
                } else {
                    removed(name);
                }
            }
        }
        if (writer->valid()) {
            const float visualiserLine = viewerMarkerLineWidth(displayed, lineWidth, false);
            std::set<std::string> visualiserNames;
            for (std::size_t i = 0; i < visualiserCount; ++i) {
                const VisualiserState& state = visualiserStates[i];
                if (!state.drawn || (state.visualiser.markerStyle != eGeoVisualiserMarkerVector)) {
                    continue;
                }
                const std::string name = visualiserVectorsName(i);
                visualiserNames.insert(name);
                if (!visualiserOwed[i]) {
                    resized(name, visualiserLine);
                    continue;
                }
                const GuideBuffer& buffer = visualiserVectors[i];
                if (buffer.points.empty()) {
                    removed(name);
                    continue;
                }
                // A prim drawn in one colour and one drawn per point differ in their colour's
                // interpolation. Its summary entry stays, so that its version keeps counting up.
                if ((i < _imp->authoredVisualisers.size()) && (_imp->authoredVisualisers[i].visualiser.vectorColour != state.visualiser.vectorColour)) {
                    writer->remove(name);
                }
                const std::array<float, 3>& c = state.visualiser.fixedColour;
                writer->author(name, eGuideShapeSegments, buffer, visualiserLine, GfVec3f(c[0], c[1], c[2]));
                authored(name, buffer.elementCount(eGuideShapeSegments), visualiserLine);
            }
            // A visualiser dropped or turned off leaves its prim behind.
            std::vector<std::string> staleVisualisers;
            for (const auto& entry : summary) {
                if ((entry.first.compare(0, std::strlen(kVisualiserPrefix), kVisualiserPrefix) == 0) && !visualiserNames.count(entry.first)) {
                    staleVisualisers.push_back(entry.first);
                }
            }
            for (const std::string& name : staleVisualisers) {
                removed(name);
            }
        }
        if (surfacesOwed) {
            std::set<SdfPath> shown;
            int ready = 0, pending = 0;
            for (const SdfSurface& surface : surfaces) {
                shown.insert(surface.path);
                const auto entry = _imp->authoredSurfaces.emplace(surface.path, Implementation::AuthoredSurface());
                Implementation::AuthoredSurface& held = entry.first->second;
                // With the node unknown, new geometry may be another node's.
                const bool sameSource = sourceKnown ? sameNode(held.sourceNode, sourceNode) : !detailsChanged;
                // A volume waiting for new meshes keeps showing the ones it has only while they
                // are of the same node: one node's result never stands in for another's.
                const bool meshesOwed = surface.ready ? (held.meshes != surface.meshes) : (!sameSource && !held.meshes.empty());
                const std::vector<GeoVDBDisplayMeshConstPtr> meshes = surface.ready ? surface.meshes : std::vector<GeoVDBDisplayMeshConstPtr>();
                const bool changed = writer->authorSurface(surface.path, surface.world, meshesOwed ? &meshes : nullptr);
                if (changed || entry.second) {
                    surfacesRenderChanged = true;
                }
                if (meshesOwed) {
                    held.meshes = meshes;
                }
                if (sourceKnown) {
                    held.sourceNode = sourceNode;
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
                writer->removeSurface(it->first);
                it = _imp->authoredSurfaces.erase(it);
                surfacesRenderChanged = true;
            }
            _imp->surfacesLanded = landed;
            _imp->sdfSurfaces = ready;
            _imp->sdfPending = pending;
        }
        writer->send();
        if (surfacesOwed && _imp->sdfProbing) {
            std::vector<Implementation::SdfProbeEntry> probe;
            for (const SdfSurface& surface : surfaces) {
                Implementation::SdfProbeEntry entry;
                entry.path = surface.path;
                entry.ready = surface.ready;
                for (const GeoVDBDisplayMesher::Request& levelSet : surface.levelSets) {
                    entry.levelSets.emplace_back(levelSet.grid, levelSet.adaptivity);
                }
                const auto authored = _imp->authoredSurfaces.find(surface.path);
                if (authored != _imp->authoredSurfaces.end()) {
                    entry.authored.assign(authored->second.meshes.begin(), authored->second.meshes.end());
                }
                if (guideOverlay) {
                    const SurfacePrimSources::const_iterator source = _imp->surfaceSources.find(index->indexPath(surface.path));
                    if (source != _imp->surfaceSources.end()) {
                        entry.source = source->second;
                    }
                } else if (layer) {
                    entry.layerServed = readSurfaceOver(layer, surface.path, &entry.layerArrays);
                }
                probe.push_back(std::move(entry));
            }
            std::lock_guard<std::mutex> lock(_imp->mutex);
            _imp->sdfProbe = std::move(probe);
        }
        _imp->sdfProbeOwed = false;
    }
    if (_imp->authored && detailsChanged) {
        _imp->refreshRebuilds += writer->rebuilds;
        _imp->refreshReadds += writer->readds;
    }
    if (guideOverlay) {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        _imp->guideOverlayHasPrims = _imp->hasOverlaySources();
    }
    if (surfacesRenderChanged && renderChanged) {
        *renderChanged = true;
    }
    _imp->authored = true;
    _imp->authoredEdgeMarkers = markAllEdges;
    _imp->authoredDetails = details;
    _imp->authoredGuideKeys = guideKeys;
    _imp->authoredLabelKeys = labelKeys;
    _imp->authoredTemplateHash = templateHash;
    _imp->authoredTemplateKey = templateKey;
    _imp->authoredVisualisers = std::move(visualiserStates);
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        _imp->converts.swap(converts);
        _imp->labelCollects += labelCollects;
        _imp->visualiserLabels.resize(visualiserCount);
        for (std::size_t i = 0; i < visualiserCount; ++i) {
            if (visualiserOwed[i] || visualiserGone[i]) {
                _imp->visualiserLabels[i] = std::move(visualiserLabelSets[i]);
            }
        }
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
                std::swap(_imp->labels[k], labels[k]);
            }
        }
        if (templateMarkersOwed) {
            _imp->templateLabels = std::move(templateLabels);
        }
        _imp->guideSummary = summary;
    }
    if (anyLabelOwed) {
        _imp->retire(std::make_shared<const LabelSets>(std::move(labels)));
    }

    return true;
} // GeoDisplay::editStage

void
GeoDisplay::finishEdits()
{
    _imp->retired.clear();
}

bool
GeoDisplay::showsGuidePurpose() const
{
    return _imp->staged || (_imp->nodeGuidesStaged && _imp->nodeGuidesAuthored);
}

bool
GeoDisplay::stagesGeometryLayer() const
{
    return _imp->layerStaged;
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
GeoDisplay::getLabelCollectCount() const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return _imp->labelCollects;
}

U64
GeoDisplay::getPreparedLabelCollectCount() const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return _imp->preparedLabelCollects;
}

U64
GeoDisplay::getRefreshRebuildCount() const
{
    return _imp->refreshRebuilds;
}

U64
GeoDisplay::getRefreshReaddCount() const
{
    return _imp->refreshReadds;
}

long long
GeoDisplay::getShownPointCount() const
{
    return _imp->shownPoints;
}

bool
GeoDisplay::getStagedFrame(int* frame,
                           std::uint64_t* stagedAtNs) const
{
    if (!_imp->hasRefreshFrame) {
        return false;
    }
    if (frame) {
        *frame = _imp->refreshFrame;
    }
    if (stagedAtNs) {
        *stagedAtNs = _imp->stagedAtNs;
    }

    return true;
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
    paintLabelSets(painter, _imp->labels, markers, viewProjection, width, height, _imp->pointerInside ? &pointer : nullptr, &budget, &scanned, paint);
    // After the viewed geometry's, which keep the budget first. Reported under the Template
    // category's knob names, so that they are told apart from the viewed geometry's.
    const ViewerMarkerSettings& templated = markers.resolved(eViewerMarkerCategoryTemplate);
    for (int k = 0; k < eLabelCount; ++k) {
        const ViewerMarkerEnum marker = kLabelKinds[k].marker;
        const LabelSet& set = _imp->templateLabels[k];
        const bool near = (templated.visibility[marker] == eViewerMarkerVisibilityNearPointer);
        if (set.empty() || !templated.shown[marker] || (near && !_imp->pointerInside)) {
            continue;
        }
        font.setPixelSize(std::max(1, templated.labelSize));
        painter.setFont(font);
        const int before = budget;
        const std::string kindName = viewerMarkerKnobName(marker, eViewerMarkerCategoryTemplate);
        paintAnchors(painter, set, LabelKindEnum(k), kindName, viewProjection, width, height, near ? &pointer : nullptr, &budget, &scanned, paint);
        if (paint && (budget != before)) {
            paint->kinds[kindName] += before - budget;
            paint->height = std::max(paint->height, QFontMetrics(font).height());
        }
    }
    // After the template's: a visualiser's labels are the last to spend the budget.
    const ViewerMarkerSettings& displayed = markers.resolved(eViewerMarkerCategoryDisplayed);
    for (const LabelSet& set : _imp->visualiserLabels) {
        if (set.empty() || (set.nearPointer && !_imp->pointerInside)) {
            continue;
        }
        font.setPixelSize(std::max(1, displayed.labelSize));
        painter.setFont(font);
        const int before = budget;
        paintAnchors(painter, set, eLabelPointNumbers, kVisualiserLabelKind, viewProjection, width, height, set.nearPointer ? &pointer : nullptr, &budget, &scanned, paint);
        if (paint && (budget != before)) {
            paint->kinds[kVisualiserLabelKind] += before - budget;
            paint->height = std::max(paint->height, QFontMetrics(font).height());
        }
    }
    painter.restore();
    if (paint) {
        paint->painted = kMaxLabelsPerPaint - budget;
    }

    return kMaxLabelsPerPaint - budget;
} // GeoDisplay::paintLabels

int
GeoDisplay::paintUVLabels(QPainter& painter,
                          const std::string& uvAttribute,
                          const double uvToClip[16],
                          int width,
                          int height,
                          const QPointF* pointer,
                          GeoLabelPaint* paint) const
{
    if ((width <= 0) || (height <= 0)) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(_imp->mutex);
    const ViewerMarkerOptions& markers = _imp->options.markers;
    std::vector<GeoDetailConstPtr> details;
    for (const std::shared_ptr<const GeoUsdConvert>& convert : _imp->converts) {
        if (convert && convert->detail()) {
            details.push_back(convert->detail());
        }
    }
    const auto isCurrent = [&]() {
        return _imp->uvLabelsCollected && (details == _imp->uvLabelDetails) && (uvAttribute == _imp->uvLabelAttribute)
            && (_imp->componentVersion == _imp->uvLabelComponentVersion) && (markers == _imp->uvLabelMarkers);
    };
    const auto adopt = [&](LabelSets labels) {
        _imp->uvLabels = std::move(labels);
        _imp->uvLabelDetails = details;
        _imp->uvLabelAttribute = uvAttribute;
        _imp->uvLabelComponentVersion = _imp->componentVersion;
        _imp->uvLabelMarkers = markers;
        _imp->uvLabelsCollected = true;
    };
    if (!isCurrent()) {
        bool anyOwed = false;
        for (int k = 0; k < eLabelCount; ++k) {
            const ViewerMarkerEnum marker = kLabelKinds[k].marker;
            anyOwed = anyOwed || markers.resolved(eViewerMarkerCategoryDisplayed).shown[marker] || markers.resolved(eViewerMarkerCategorySelected).shown[marker];
        }
        std::shared_ptr<UVLabelJob>& job = _imp->uvLabelJob;
        if (!anyOwed || details.empty()) {
            adopt(LabelSets());
        } else if (job && job->done.load(std::memory_order_acquire)) {
            if ((job->details == details) && (job->attribute == uvAttribute) && (job->componentVersion == _imp->componentVersion)
                && (job->markers == markers)) {
                adopt(std::move(job->labels));
            }
            job.reset();
        }
        if (!isCurrent() && !job) {
            job = std::make_shared<UVLabelJob>();
            job->details = details;
            job->attribute = uvAttribute;
            job->componentVersion = _imp->componentVersion;
            job->markers = markers;
            job->selection = _imp->componentSelection;
            (void)QtConcurrent::run([job, notify = _imp->uvLabelNotify]() {
                runUVLabelJob(*job);
                std::lock_guard<std::mutex> lock(notify->mutex);
                if (notify->listener) {
                    notify->listener();
                }
            });
        }
        // Labels of other geometry or another attribute would sit in the wrong places.
        if (!isCurrent() && ((details != _imp->uvLabelDetails) || (uvAttribute != _imp->uvLabelAttribute))) {
            _imp->uvLabels = LabelSets();
            _imp->uvLabelDetails = details;
            _imp->uvLabelAttribute = uvAttribute;
            _imp->uvLabelsCollected = false;
        }
    } else if (_imp->uvLabelJob && _imp->uvLabelJob->done.load(std::memory_order_acquire)) {
        _imp->uvLabelJob.reset();
    }
    painter.save();
    int budget = kMaxLabelsPerPaint;
    std::size_t scanned = 0;
    const PointerFilter filter { pointer ? pointer->x() : 0., pointer ? pointer->y() : 0. };
    paintLabelSets(painter, _imp->uvLabels, markers, uvToClip, width, height, pointer ? &filter : nullptr, &budget, &scanned, paint);
    painter.restore();
    if (paint) {
        paint->painted = kMaxLabelsPerPaint - budget;
    }

    return kMaxLabelsPerPaint - budget;
} // GeoDisplay::paintUVLabels

bool
GeoDisplay::labelsNearPointer() const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return usesNearPointer(_imp->options.markers, true);
}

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

    return usesNearPointer(_imp->options.markers, true) || visualiserLabelsNearPointer(_imp->visualiserLabels);
}

bool
GeoDisplay::setViewScale(double worldPerPixel)
{
    if (!(worldPerPixel > 0.) || !std::isfinite(worldPerPixel)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(_imp->mutex);
    const double current = _imp->viewScale;
    // Small moves keep the widths, so that a slow dolly re-authors them only now and then.
    if ((current > 0.) && (std::abs(worldPerPixel - current) <= kViewScaleTolerance * current)) {
        return false;
    }
    _imp->viewScale = worldPerPixel;

    return true;
}

bool
GeoDisplay::getMarkerPixels(double* pixels) const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    const std::map<std::string, GeoGuideSummary>::const_iterator it = _imp->guideSummary.find(kMarkerGuides[eGuidePointMarkers].name);
    if (!(_imp->viewScale > 0.) || (it == _imp->guideSummary.end()) || !(it->second.width > 0.f)) {
        return false;
    }
    *pixels = double(it->second.width) / _imp->viewScale;

    return true;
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

std::shared_ptr<const SceneDisplayOverrides>
GeoDisplay::displayOverrides() const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return _imp->surfaceColours;
}

GeoVisualiserPaint
GeoDisplay::surfacePaint() const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return _imp->surfaceColoursPaint;
}

std::shared_ptr<const std::vector<SceneGuides::ServedVolume>>
GeoDisplay::servedVolumes() const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    return _imp->servedVolumes;
}

void
GeoDisplay::setUVLabelListener(const std::function<void()>& listener)
{
    std::shared_ptr<UVLabelNotify> notify;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        notify = _imp->uvLabelNotify;
    }
    std::lock_guard<std::mutex> lock(notify->mutex);
    notify->listener = listener;
}

void
GeoDisplay::setServedVolumeListener(const std::function<void()>& listener)
{
    std::lock_guard<std::mutex> lock(_imp->servedVolumeListenerMutex);
    _imp->servedVolumeListener = listener;
}

void
GeoDisplay::waitServedVolumeBoxes()
{
    _imp->volumeBoxReader.waitIdle();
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

namespace {

template <typename T>
U64
digestBytes(const T* data,
            std::size_t count)
{
    U64 hash = 14695981039346656037ULL;
    const unsigned char* bytes = reinterpret_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < count * sizeof(T); ++i) {
        hash = (hash ^ bytes[i]) * 1099511628211ULL;
    }

    return hash;
}

void
includeInBounds(GeoSdfSurfaceProbe::Arrays* summary,
                double x,
                double y,
                double z)
{
    const double p[3] = { x, y, z };
    for (int axis = 0; axis < 3; ++axis) {
        if (!summary->hasBounds || (p[axis] < summary->bounds.min[axis])) {
            summary->bounds.min[axis] = p[axis];
        }
        if (!summary->hasBounds || (p[axis] > summary->bounds.max[axis])) {
            summary->bounds.max[axis] = p[axis];
        }
    }
    summary->hasBounds = true;
}

// Adds faces indexing @p pointCount points to @p summary.
template <typename Counts, typename Indices>
void
summariseFaces(const Counts& counts,
               const Indices& indices,
               long long pointCount,
               GeoSdfSurfaceProbe::Arrays* summary)
{
    summary->faces += (long long)counts.size();
    summary->indices += (long long)indices.size();
    for (const int count : counts) {
        summary->countSum += count;
        if (count < 3) {
            ++summary->badFaces;
        }
    }
    for (const int index : indices) {
        if ((index < 0) || (index >= pointCount)) {
            ++summary->badIndices;
        }
    }
}

GeoSdfSurfaceProbe::Arrays
summariseMeshes(const std::vector<GeoVDBDisplayMeshConstPtr>& meshes)
{
    GeoSdfSurfaceProbe::Arrays summary;
    for (const GeoVDBDisplayMeshConstPtr& mesh : meshes) {
        const long long pointCount = (long long)(mesh->points.size() / 3);
        summary.points += pointCount;
        summary.normals += (long long)(mesh->normals.size() / 3);
        for (long long i = 0; i < pointCount; ++i) {
            includeInBounds(&summary, mesh->points[i * 3], mesh->points[i * 3 + 1], mesh->points[i * 3 + 2]);
        }
        summariseFaces(mesh->faceVertexCounts, mesh->faceVertexIndices, pointCount, &summary);
    }

    return summary;
}

GeoSdfSurfaceProbe::Arrays
summariseArrays(const SurfaceArrays& arrays)
{
    GeoSdfSurfaceProbe::Arrays summary;
    summary.points = (long long)arrays.points.size();
    summary.normals = (long long)arrays.normals.size();
    for (const GfVec3f& p : arrays.points) {
        includeInBounds(&summary, p[0], p[1], p[2]);
    }
    summariseFaces(arrays.counts, arrays.indices, summary.points, &summary);
    summary.pointsDigest = digestBytes(arrays.points.cdata(), arrays.points.size());
    summary.countsDigest = digestBytes(arrays.counts.cdata(), arrays.counts.size());
    summary.indicesDigest = digestBytes(arrays.indices.cdata(), arrays.indices.size());

    return summary;
}

} // namespace

std::vector<GeoSdfSurfaceProbe>
GeoDisplay::probeSdfSurfaces(bool withReference) const
{
    std::vector<Implementation::SdfProbeEntry> entries;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        entries = _imp->sdfProbe;
    }
    std::vector<GeoSdfSurfaceProbe> probes;
    for (const Implementation::SdfProbeEntry& entry : entries) {
        GeoSdfSurfaceProbe probe;
        probe.path = entry.path.GetString();
        probe.ready = entry.ready;
        probe.grids = int(entry.levelSets.size());
        probe.referenceMeshed = withReference;
        std::vector<GeoVDBDisplayMeshConstPtr> cached;
        GeoSdfSurfaceProbe::Arrays reference;
        for (const std::pair<std::weak_ptr<const GeoVDBGrid>, double>& levelSet : entry.levelSets) {
            const GeoVDBGridConstPtr held = levelSet.first.lock();
            if (!held || !held->grid()) {
                probe.referenceMeshed = false;
                continue;
            }
            const openvdb::GridBase& grid = *held->grid();
            probe.voxelSize = geoVDBVoxelSize(grid);
            probe.activeVoxels += geoVDBActiveVoxelCount(grid);
            probe.adaptivity = levelSet.second;
            if (GeoVDBDisplayMeshConstPtr mesh = _imp->mesher.peek(*held, levelSet.second)) {
                cached.push_back(std::move(mesh));
            }
            if (!withReference) {
                continue;
            }
            GeoSdfToPolygonsParams params;
            params.adaptivity = levelSet.second;
            GeoDetailBuilder out;
            std::string error;
            if (!geoSdfToPolygons(grid, params, nullptr, out, &error)) {
                probe.referenceMeshed = false;
                probe.referenceError = error;
                continue;
            }
            const GeoDetail polygons = out.finish();
            probe.referencePoints += (long long)polygons.pointCount();
            probe.referencePolygons += (long long)polygons.primitiveCount();
            polygons.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
                const std::array<double, 3> p = polygons.pointPosition(point);
                includeInBounds(&reference, p[0], p[1], p[2]);
            });
        }
        probe.referenceHasBounds = reference.hasBounds;
        probe.referenceBounds = reference.bounds;
        probe.cached = !entry.levelSets.empty() && (cached.size() == entry.levelSets.size());
        probe.mesher = summariseMeshes(cached);
        probe.surfaceArrays = summariseArrays(surfaceArrays(cached));
        std::vector<GeoVDBDisplayMeshConstPtr> authored;
        for (const std::weak_ptr<const GeoVDBDisplayMesh>& mesh : entry.authored) {
            if (GeoVDBDisplayMeshConstPtr m = mesh.lock()) {
                authored.push_back(std::move(m));
            }
        }
        probe.authored = summariseArrays(surfaceArrays(authored));
        if (entry.source) {
            const SurfacePrimSource::Peek peek = entry.source->peek();
            probe.served = true;
            probe.servedArrays = summariseArrays(peek.arrays);
            probe.servedVersion = peek.version;
            probe.pointsReadVersion = peek.pointsReadVersion;
            probe.topologyReadVersion = peek.topologyReadVersion;
        } else if (entry.layerServed) {
            probe.served = true;
            probe.servedArrays = summariseArrays(entry.layerArrays);
        }
        probes.push_back(std::move(probe));
    }

    return probes;
}

int
GeoDisplay::getLevelSetSurfaceCount() const
{
    return _imp->levelSets.getSurfaceCount();
}

int
GeoDisplay::getLevelSetPendingCount() const
{
    return _imp->levelSets.getPendingCount();
}

bool
GeoDisplay::setSdfProbing(bool probing)
{
    if (!probing) {
        _imp->sdfProbing = false;
        _imp->sdfProbeOwed = false;
        std::lock_guard<std::mutex> lock(_imp->mutex);
        _imp->sdfProbe.clear();

        return false;
    }
    if (_imp->sdfProbing.exchange(true)) {
        return false;
    }
    _imp->sdfProbeOwed = true;

    return true;
}

bool
GeoDisplay::isSdfProbeOwed() const
{
    return _imp->sdfProbeOwed;
}

void
GeoDisplay::setLayerRefreshedHook(const std::function<void()>& hook)
{
    _imp->layerRefreshedHook = hook;
}

void
GeoDisplay::setSdfMesherStartHook(const std::function<void()>& hook)
{
    _imp->mesher.setStartHook(hook);
}

void
GeoDisplay::setMeshListener(const std::function<void()>& listener)
{
    _imp->mesher.setListener(listener);
    _imp->levelSets.setListener(listener);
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

bool
GeoDisplay::isTemplatePath(const std::string& path)
{
    const std::string prefix = guideRootPath().AppendChild(TfToken(kTemplatePrefix)).GetString();

    return path.compare(0, prefix.size(), prefix) == 0;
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
