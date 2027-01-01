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

#include "GeoPaintSurface.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <exception>
#include <utility>

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QString>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Geo/GeoFileFormat.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribPaintStroke.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {

double
dot(const std::array<double, 3>& a,
    const std::array<double, 3>& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

const GeoAttribute*
findFloat64(const GeoDetail& detail,
            GeoAttribClassEnum cls,
            const char* name,
            int tupleSize)
{
    const GeoAttribute* attribute = detail.findAttribute(cls, name);
    if (!attribute || (attribute->storage() != eGeoStorageFloat64) || (attribute->tupleSize() != tupleSize)) {
        return nullptr;
    }

    return attribute;
}

QString
trText(const char* text)
{
    return QCoreApplication::translate("GeoPaintSurface", text);
}

} // anon namespace

GeoPlanarPoint
GeoPaintSurfacePlane::toPlane(const std::array<double, 3>& world) const
{
    return GeoPlanarPoint { dot(world, u), dot(world, v) };
}

std::array<double, 3>
GeoPaintSurfacePlane::toWorld(const GeoPlanarPoint& p) const
{
    std::array<double, 3> world;
    for (int i = 0; i < 3; ++i) {
        world[i] = normal[i] * offset + u[i] * p[0] + v[i] * p[1];
    }

    return world;
}

bool
GeoPaintSurfacePlane::matches(const GeoPaintSurfacePlane& other) const
{
    return (dot(normal, other.normal) > 1. - 1e-9) && (std::abs(offset - other.offset) < 1e-9 * std::max(1., std::abs(offset)));
}

bool
geoPaintSurfacePlane(const std::array<double, 3>& center,
                     const std::array<double, 3>& direction,
                     GeoPaintSurfacePlane* plane)
{
    GeoPaintSurfacePlane result;
    if (!geoPlanarFrame(direction, &result.normal, &result.u, &result.v)) {
        return false;
    }
    result.offset = dot(result.normal, center);
    if (!std::isfinite(result.offset)) {
        return false;
    }
    *plane = result;

    return true;
}

GeoDetail
geoPaintSurfaceStore(const GeoPaintSurfaceLayers& layers)
{
    std::vector<GeoPlanarRing> rings;
    std::vector<std::size_t> ringLayer;
    std::size_t pointTotal = 0;
    for (std::size_t l = 0; l < layers.size(); ++l) {
        for (const GeoPlanarPolygon& polygon : layers[l].region) {
            rings.push_back(geoPlanarBridgeHoles(polygon));
            ringLayer.push_back(l);
            pointTotal += rings.back().size();
        }
    }
    GeoDetailBuilder b;
    b.setPointPrecision64(true);
    if (rings.empty()) {
        return b.finish();
    }
    const GeoOffset firstPoint = b.appendPoints((GeoIndex)pointTotal);
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> points;
    counts.reserve(rings.size());
    points.reserve(pointTotal);
    for (const GeoPlanarRing& ring : rings) {
        counts.push_back((std::int32_t)ring.size());
        for (std::size_t i = 0; i < ring.size(); ++i) {
            points.push_back(firstPoint + (GeoOffset)points.size());
        }
    }
    const GeoOffset firstPrimitive = b.appendPrimitives(eGeoPrimitivePolygon, counts, points);
    GeoAttribute& planePosition = b.addAttribute(eGeoAttribClassPoint,
                                                 GeoAttributeDesc { kGeoPaintSurfaceAttribPlanePosition, eGeoStorageFloat64, 2 });
    GeoAttribute& planeNormal = b.addAttribute(eGeoAttribClassPrimitive,
                                               GeoAttributeDesc { kGeoPaintSurfaceAttribPlaneNormal, eGeoStorageFloat64, 3, eGeoTypeInfoNormal });
    GeoAttribute& planeOffset = b.addAttribute(eGeoAttribClassPrimitive,
                                               GeoAttributeDesc { kGeoPaintSurfaceAttribPlaneOffset, eGeoStorageFloat64, 1 });
    GeoOffset point = firstPoint;
    for (std::size_t r = 0; r < rings.size(); ++r) {
        const GeoPaintSurfacePlane& plane = layers[ringLayer[r]].plane;
        const GeoOffset primitive = firstPrimitive + (GeoOffset)r;
        planeNormal.setTuple<double>(primitive, std::span<const double>(plane.normal.data(), 3));
        planeOffset.set<double>(primitive, plane.offset);
        for (const GeoPlanarPoint& p : rings[r]) {
            const std::array<double, 3> world = plane.toWorld(p);
            b.setPointPosition(point, world[0], world[1], world[2]);
            planePosition.setTuple<double>(point, std::span<const double>(p.data(), 2));
            ++point;
        }
    }

    return b.finish();
}

bool
geoPaintSurfaceRead(const GeoDetail& stored,
                    GeoPaintSurfaceLayers* layers,
                    std::string* error)
{
    layers->clear();
    if (stored.primitiveCount() == 0) {
        return true;
    }
    const GeoAttribute* planePosition = findFloat64(stored, eGeoAttribClassPoint, kGeoPaintSurfaceAttribPlanePosition, 2);
    const GeoAttribute* planeNormal = findFloat64(stored, eGeoAttribClassPrimitive, kGeoPaintSurfaceAttribPlaneNormal, 3);
    const GeoAttribute* planeOffset = findFloat64(stored, eGeoAttribClassPrimitive, kGeoPaintSurfaceAttribPlaneOffset, 1);
    if (!planePosition || !planeNormal || !planeOffset) {
        *error = "the geometry is not a painted surface: it lacks the " kGeoPaintSurfaceAttribPlanePosition ", " kGeoPaintSurfaceAttribPlaneNormal " or " kGeoPaintSurfaceAttribPlaneOffset " attribute.";

        return false;
    }
    std::vector<std::vector<GeoPlanarRing>> rings;
    for (GeoIndex i = 0; i < stored.primitiveCount(); ++i) {
        const GeoOffset primitive = stored.primitiveMap().offsetFromIndex(i);
        if (stored.primitiveType(primitive) != eGeoPrimitivePolygon) {
            *error = "the geometry is not a painted surface: it holds a primitive that is not a polygon.";

            return false;
        }
        std::array<double, 3> normal;
        planeNormal->getTuple<double>(primitive, std::span<double>(normal.data(), 3));
        GeoPaintSurfacePlane plane;
        if (!geoPaintSurfacePlane({ 0., 0., 0. }, normal, &plane)) {
            *error = "the geometry is not a painted surface: a polygon's plane has no normal.";

            return false;
        }
        plane.offset = planeOffset->get<double>(primitive);
        if (!std::isfinite(plane.offset)) {
            *error = "the geometry is not a painted surface: a polygon's plane has no offset.";

            return false;
        }
        std::size_t layer = 0;
        while ((layer < layers->size()) && !(*layers)[layer].plane.matches(plane)) {
            ++layer;
        }
        if (layer == layers->size()) {
            layers->push_back(GeoPaintSurfaceLayer { plane, GeoPlanarRegion() });
            rings.emplace_back();
        }
        const GeoVertexRange vertices = stored.primitiveVertices(primitive);
        GeoPlanarRing ring;
        ring.reserve((std::size_t)vertices.count);
        for (GeoOffset v = 0; v < vertices.count; ++v) {
            const GeoOffset point = stored.vertexPoint(vertices.start + v);
            GeoPlanarPoint p;
            planePosition->getTuple<double>(point, std::span<double>(p.data(), 2));
            ring.push_back(p);
        }
        rings[layer].push_back(std::move(ring));
    }
    for (std::size_t l = 0; l < layers->size(); ++l) {
        (*layers)[l].region = geoPlanarFromRings(rings[l]);
    }
    layers->erase(std::remove_if(layers->begin(), layers->end(),
                                 [](const GeoPaintSurfaceLayer& layer) { return layer.region.empty(); }),
                  layers->end());

    return true;
}

GeoDetail
geoPaintSurfaceMesh(const GeoDetail& stored)
{
    GeoDetailBuilder b;
    b.setPointPrecision64(true);
    const GeoAttribute* planePosition = findFloat64(stored, eGeoAttribClassPoint, kGeoPaintSurfaceAttribPlanePosition, 2);
    const GeoAttribute* planeNormal = findFloat64(stored, eGeoAttribClassPrimitive, kGeoPaintSurfaceAttribPlaneNormal, 3);
    const GeoAttribute* planeOffset = findFloat64(stored, eGeoAttribClassPrimitive, kGeoPaintSurfaceAttribPlaneOffset, 1);
    if (!planePosition || !planeNormal || !planeOffset || (stored.primitiveCount() == 0)) {
        return b.finish();
    }
    struct Piece {
        GeoOffset primitive;
        GeoOffset firstPoint;
        std::vector<GeoOffset> points;
        std::vector<std::array<std::size_t, 3>> triangles;
    };
    std::vector<Piece> pieces;
    std::size_t pointTotal = 0;
    std::size_t triangleTotal = 0;
    for (GeoIndex i = 0; i < stored.primitiveCount(); ++i) {
        Piece piece;
        piece.primitive = stored.primitiveMap().offsetFromIndex(i);
        const GeoVertexRange vertices = stored.primitiveVertices(piece.primitive);
        std::vector<std::array<double, 2>> ring((std::size_t)vertices.count);
        for (GeoOffset v = 0; v < vertices.count; ++v) {
            const GeoOffset point = stored.vertexPoint(vertices.start + v);
            piece.points.push_back(point);
            planePosition->getTuple<double>(point, std::span<double>(ring[(std::size_t)v].data(), 2));
        }
        piece.triangles = geoEarClip(ring);
        piece.firstPoint = (GeoOffset)pointTotal;
        pointTotal += piece.points.size();
        triangleTotal += piece.triangles.size();
        pieces.push_back(std::move(piece));
    }
    if (triangleTotal == 0) {
        return b.finish();
    }
    const GeoOffset firstPoint = b.appendPoints((GeoIndex)pointTotal);
    std::vector<std::int32_t> counts(triangleTotal, 3);
    std::vector<GeoOffset> corners;
    corners.reserve(triangleTotal * 3);
    for (const Piece& piece : pieces) {
        for (const std::array<std::size_t, 3>& triangle : piece.triangles) {
            for (std::size_t corner : triangle) {
                corners.push_back(firstPoint + piece.firstPoint + (GeoOffset)corner);
            }
        }
    }
    const GeoOffset firstPrimitive = b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);
    GeoAttribute& outPlanePosition = b.addAttribute(eGeoAttribClassPoint,
                                                    GeoAttributeDesc { kGeoPaintSurfaceAttribPlanePosition, eGeoStorageFloat64, 2 });
    GeoAttribute& outNormal = b.addAttribute(eGeoAttribClassPoint,
                                             GeoAttributeDesc { "N", eGeoStorageFloat32, 3, eGeoTypeInfoNormal });
    GeoAttribute& outPlaneNormal = b.addAttribute(eGeoAttribClassPrimitive,
                                                  GeoAttributeDesc { kGeoPaintSurfaceAttribPlaneNormal, eGeoStorageFloat64, 3, eGeoTypeInfoNormal });
    GeoAttribute& outPlaneOffset = b.addAttribute(eGeoAttribClassPrimitive,
                                                  GeoAttributeDesc { kGeoPaintSurfaceAttribPlaneOffset, eGeoStorageFloat64, 1 });
    GeoOffset primitive = firstPrimitive;
    for (const Piece& piece : pieces) {
        std::array<double, 3> normal;
        planeNormal->getTuple<double>(piece.primitive, std::span<double>(normal.data(), 3));
        const double offset = planeOffset->get<double>(piece.primitive);
        const std::array<float, 3> normalF { (float)normal[0], (float)normal[1], (float)normal[2] };
        for (std::size_t p = 0; p < piece.points.size(); ++p) {
            const GeoOffset out = firstPoint + piece.firstPoint + (GeoOffset)p;
            const std::array<double, 3> position = stored.pointPosition(piece.points[p]);
            b.setPointPosition(out, position[0], position[1], position[2]);
            std::array<double, 2> planar;
            planePosition->getTuple<double>(piece.points[p], std::span<double>(planar.data(), 2));
            outPlanePosition.setTuple<double>(out, std::span<const double>(planar.data(), 2));
            outNormal.setTuple<float>(out, std::span<const float>(normalF.data(), 3));
        }
        for (std::size_t t = 0; t < piece.triangles.size(); ++t) {
            outPlaneNormal.setTuple<double>(primitive, std::span<const double>(normal.data(), 3));
            outPlaneOffset.set<double>(primitive, offset);
            ++primitive;
        }
    }

    return b.finish();
}

bool
geoPaintSurfaceStroke(GeoPaintSurfaceLayers* layers,
                      const GeoPaintSurfacePlane& plane,
                      std::span<const std::array<double, 3>> points,
                      double radius,
                      int resolution,
                      bool erase)
{
    if (points.empty() || !(radius > 0.) || !std::isfinite(radius)) {
        return false;
    }
    std::size_t layer = 0;
    while ((layer < layers->size()) && !(*layers)[layer].plane.matches(plane)) {
        ++layer;
    }
    if (erase && (layer == layers->size())) {
        return false;
    }
    const GeoPaintSurfacePlane& target = (layer < layers->size()) ? (*layers)[layer].plane : plane;
    std::vector<GeoPlanarPoint> planar;
    planar.reserve(points.size());
    for (const std::array<double, 3>& p : points) {
        const GeoPlanarPoint q = target.toPlane(p);
        if (!std::isfinite(q[0]) || !std::isfinite(q[1])) {
            return false;
        }
        planar.push_back(q);
    }
    const GeoPlanarRegion stroke = geoPlanarStrokeOutline(planar, radius, resolution);
    const double strokeArea = geoPlanarRegionArea(stroke);
    if (!(strokeArea > 0.)) {
        return false;
    }
    if (layer == layers->size()) {
        layers->push_back(GeoPaintSurfaceLayer { plane, stroke });

        return true;
    }
    GeoPaintSurfaceLayer& edited = (*layers)[layer];
    GeoPlanarRegion result = erase ? geoPlanarSubtract(edited.region, stroke) : geoPlanarUnion(edited.region, stroke);
    // Booleans rebuild every polygon, so an unchanged area is the only sign nothing changed.
    if (std::abs(geoPlanarRegionArea(result) - geoPlanarRegionArea(edited.region)) <= 1e-9 * strokeArea) {
        return false;
    }
    if (result.empty()) {
        layers->erase(layers->begin() + (std::ptrdiff_t)layer);
    } else {
        edited.region = std::move(result);
    }

    return true;
}

GeoPaintSurfaceSummary
geoPaintSurfaceSummarize(const GeoPaintSurfaceLayers& layers)
{
    GeoPaintSurfaceSummary summary;
    for (const GeoPaintSurfaceLayer& layer : layers) {
        summary.polygons += (int)layer.region.size();
        for (const GeoPlanarPolygon& polygon : layer.region) {
            summary.holes += (int)polygon.holes.size();
        }
        summary.area += geoPlanarRegionArea(layer.region);
    }

    return summary;
}

GeoPaintSurfaceEditCommand::GeoPaintSurfaceEditCommand(const NodePtr& node,
                                                       const GeoPaintSurfaceState& before,
                                                       const GeoPaintSurfaceState& after,
                                                       const std::string& text)
    : UndoCommand(text)
    , _node(node)
    , _before(before)
    , _after(after)
{
}

void
GeoPaintSurfaceEditCommand::undo()
{
    apply(_before);
}

void
GeoPaintSurfaceEditCommand::redo()
{
    apply(_after);
}

bool
GeoPaintSurfaceEditCommand::isObsolete() const
{
    return _before == _after;
}

void
GeoPaintSurfaceEditCommand::apply(const GeoPaintSurfaceState& state)
{
    const NodePtr node = _node.lock();
    GeoPaintSurface* effect = node ? dynamic_cast<GeoPaintSurface*>(node->getEffectInstance().get()) : nullptr;
    if (effect) {
        effect->setEditState(state);
    }
}

GeoPaintSurface::GeoPaintSurface(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoPaintSurface::~GeoPaintSurface()
{
}

const NodeSpec*
GeoPaintSurface::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoPaintSurface::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(trText("Main").toStdString());
    // Knobs that only shape the strokes painted next: the surface keeps what they made, so
    // changing them changes no output.
    auto brushOnly = [](const KnobIPtr& knob) {
        knob->setHashExempt(true);
        knob->setEvaluateOnChange(false);
    };
    auto finish = [&page](const KnobIPtr& knob,
                          const char* name,
                          const QString& toolTip) {
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setAnimationEnabled(false);
        page->addKnob(knob);
    };
    auto createButton = [this, &page](const QString& label,
                                      const char* name,
                                      const QString& toolTip) {
        KnobButtonPtr knob = createKnob<KnobButton>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        page->addKnob(knob);

        return knob;
    };
    auto createVector = [this, &finish](const QString& label,
                                        const char* name,
                                        const QString& toolTip,
                                        const std::array<double, 3>& defaultValue) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label.toStdString(), 3);
        for (int i = 0; i < 3; ++i) {
            knob->setDefaultValue(defaultValue[i], i);
        }
        finish(knob, name, toolTip);

        return knob;
    };
    auto createColor = [this, &finish](const QString& label,
                                       const char* name,
                                       const QString& toolTip,
                                       const std::array<double, 3>& defaultValue) {
        KnobColorPtr knob = createKnob<KnobColor>(label.toStdString(), 3);
        for (int i = 0; i < 3; ++i) {
            knob->setDefaultValue(defaultValue[i], i);
        }
        finish(knob, name, toolTip);

        return knob;
    };
    auto createSeparator = [this, &page](const QString& label,
                                         const char* name) {
        KnobSeparatorPtr knob = createKnob<KnobSeparator>(label.toStdString());
        knob->setName(name);
        knob->setIsPersistent(false);
        page->addKnob(knob);
    };

    {
        KnobButtonPtr knob = createButton(trText("Reset All Changes"), kGeoPaintSurfaceParamResetAllChanges,
                                          trText("Empties the surface and clears Geometry File, as one undo step."));
        knob->setInViewerContextLabel(trText("Reset All Changes"));
        _resetAllChanges = knob;
    }

    createSeparator(trText("Stroke"), "strokeSeparator");
    {
        KnobDoublePtr knob = createKnob<KnobDouble>(trText("Radius").toStdString());
        knob->setDefaultValue(1.);
        knob->setMinimum(0.);
        knob->setDisplayMinimum(0.01);
        knob->setDisplayMaximum(10.);
        finish(knob, kGeoPaintSurfaceParamRadius,
               trText("The brush radius in scene units, measured in the projection plane. In the viewer, the "
                      "mouse wheel or Ctrl+Shift and dragging resizes it; Shift and the wheel resizes it finer."));
        brushOnly(knob);
        knob->setInViewerContextLabel(trText("Radius"));
        _radius = knob;
    }
    {
        KnobIntPtr knob = createKnob<KnobInt>(trText("Resolution").toStdString());
        knob->setDefaultValue(8);
        knob->setMinimum(2);
        knob->setDisplayMinimum(2);
        knob->setDisplayMaximum(64);
        finish(knob, kGeoPaintSurfaceParamResolution,
               trText("How many straight edges make up each half circle of the brush outline."));
        brushOnly(knob);
        _resolution = knob;
    }
    {
        KnobDoublePtr knob = createVector(trText("Projection Center"), kGeoPaintSurfaceParamProjectionCenter,
                                          trText("A point on the plane new strokes are painted in. Moving the plane "
                                                 "leaves what is already painted where it is."),
                                          { 0., 0., 0. });
        brushOnly(knob);
        _projectionCenter = knob;
    }
    {
        // Left in the hash so that a zero direction reports its error as soon as it is typed.
        KnobDoublePtr knob = createVector(trText("Projection Direction"), kGeoPaintSurfaceParamProjectionDirection,
                                          trText("The normal of the plane new strokes are painted in; the viewer's "
                                                 "cursor is cast onto the plane. Areas painted in other planes are "
                                                 "kept apart and never merged."),
                                          { 0., 1., 0. });
        _projectionDirection = knob;
    }

    createSeparator(trText("Brush"), "brushSeparator");
    {
        KnobColorPtr knob = createColor(trText("Paint Color"), kGeoPaintSurfaceParamPaintColor,
                                        trText("The colour the viewer draws the brush and a stroke in while painting."),
                                        { 0.4, 0.8, 0.4 });
        brushOnly(knob);
        _paintColor = knob;
    }
    {
        KnobColorPtr knob = createColor(trText("Erase Color"), kGeoPaintSurfaceParamEraseColor,
                                        trText("The colour the viewer draws the brush and a stroke in while erasing."),
                                        { 0.8, 0.4, 0.4 });
        brushOnly(knob);
        _eraseColor = knob;
    }
    {
        KnobDoublePtr knob = createKnob<KnobDouble>(trText("Opacity").toStdString());
        knob->setDefaultValue(1.);
        knob->setMinimum(0.);
        knob->setMaximum(1.);
        finish(knob, kGeoPaintSurfaceParamOpacity,
               trText("The opacity the viewer draws a stroke with while painting. It changes only the preview."));
        brushOnly(knob);
        _opacity = knob;
    }

    createSeparator(trText("Snapshot"), "snapshotSeparator");
    {
        KnobOutputFilePtr knob = createKnob<KnobOutputFile>(trText("Geometry File").toStdString());
        knob->setFileExtensions({ kGeoFileExtension });
        finish(knob, kGeoPaintSurfaceParamGeometryFile,
               trText("A file holding the surface, read when the project holds none. A stroke painted over "
                      "it goes to the project, and Move Stash To New File writes it back."));
        _geometryFile = knob;
    }
    _moveStashToNewFile = createButton(trText("Move Stash To New File"), kGeoPaintSurfaceParamMoveStashToNewFile,
                                       trText("Writes the surface the project holds to Geometry File, or next to the "
                                              "saved project when it is empty, and keeps only the path in the project."));
    _loadStashFromFile = createButton(trText("Load Stash From File"), kGeoPaintSurfaceParamLoadStashFromFile,
                                      trText("Reads Geometry File into the project and clears the path. A file that "
                                             "cannot be read changes nothing."));
    {
        KnobStringPtr knob = createKnob<KnobString>(trText("Stash").toStdString());
        knob->setSecret(true);
        finish(knob, kGeoPaintSurfaceParamStash, trText("The painted surface, as encoded geometry."));
        _stash = knob;
    }

    addKnobToViewerUI(_radius.lock());
    addKnobToViewerUI(_resetAllChanges.lock());
}

bool
GeoPaintSurface::knobChanged(KnobI* k,
                             ValueChangedReasonEnum /*reason*/,
                             ViewSpec /*view*/,
                             double /*time*/,
                             bool /*originatedFromMainThread*/)
{
    if (!k) {
        return false;
    }
    const std::string name = k->getName();
    std::string error;
    if (name == kGeoPaintSurfaceParamResetAllChanges) {
        resetAllChanges();
    } else if (name == kGeoPaintSurfaceParamMoveStashToNewFile) {
        if (!moveStashToNewFile(&error)) {
            Notifications::error(trText("Move Stash To New File").toStdString(), error);
        }
    } else if (name == kGeoPaintSurfaceParamLoadStashFromFile) {
        if (!loadStashFromFile(&error)) {
            Notifications::error(trText("Load Stash From File").toStdString(), error);
        }
    } else {
        return false;
    }

    return true;
}

GeoPaintSurfaceState
GeoPaintSurface::getEditState() const
{
    GeoPaintSurfaceState state;
    if (const KnobStringPtr stash = _stash.lock()) {
        state.stash = stash->getValue();
    }
    if (const KnobOutputFilePtr file = _geometryFile.lock()) {
        state.file = file->getValue();
    }

    return state;
}

void
GeoPaintSurface::setEditState(const GeoPaintSurfaceState& state)
{
    const GeoPaintSurfaceState current = getEditState();
    beginChanges();
    if (current.stash != state.stash) {
        _stash.lock()->setValue(state.stash);
    }
    if (current.file != state.file) {
        _geometryFile.lock()->setValue(state.file);
    }
    endChanges();
}

void
GeoPaintSurface::pushEdit(const GeoPaintSurfaceState& after,
                          const std::string& text)
{
    const GeoPaintSurfaceState before = getEditState();
    if (before == after) {
        return;
    }
    pushUndoCommand(UndoCommandPtr(new GeoPaintSurfaceEditCommand(getNode(), before, after, text)));
}

bool
GeoPaintSurface::strokePlane(GeoPaintSurfacePlane* plane,
                             std::string* error) const
{
    const KnobDoublePtr center = _projectionCenter.lock();
    const KnobDoublePtr direction = _projectionDirection.lock();
    std::array<double, 3> c;
    std::array<double, 3> d;
    for (int i = 0; i < 3; ++i) {
        c[i] = center->getValue(i);
        d[i] = direction->getValue(i);
    }
    if (!geoPaintSurfacePlane(c, d, plane)) {
        *error = "Projection Direction has no length.";

        return false;
    }

    return true;
}

double
GeoPaintSurface::brushRadius() const
{
    return _radius.lock()->getValue();
}

void
GeoPaintSurface::setBrushRadius(double radius)
{
    _radius.lock()->setValue(std::max(0., radius));
}

int
GeoPaintSurface::brushResolution() const
{
    return std::max(2, _resolution.lock()->getValue());
}

std::array<double, 3>
GeoPaintSurface::paintColor() const
{
    const KnobColorPtr knob = _paintColor.lock();

    return { knob->getValue(0), knob->getValue(1), knob->getValue(2) };
}

std::array<double, 3>
GeoPaintSurface::eraseColor() const
{
    const KnobColorPtr knob = _eraseColor.lock();

    return { knob->getValue(0), knob->getValue(1), knob->getValue(2) };
}

double
GeoPaintSurface::brushOpacity() const
{
    return _opacity.lock()->getValue();
}

std::string
GeoPaintSurface::expandPath(const std::string& path) const
{
    std::string expanded = path;
    const AppInstancePtr app = getApp();
    if (app && app->getProject()) {
        app->getProject()->canonicalizePath(expanded);
    }

    return expanded;
}

bool
GeoPaintSurface::fileKey(const std::string& path,
                         std::string* expanded,
                         std::string* key,
                         std::string* error) const
{
    *expanded = expandPath(path);
    const QFileInfo info(QString::fromStdString(*expanded));
    if (!info.isFile()) {
        *error = "Cannot read " + *expanded + ": no such file.";

        return false;
    }
    *key = "file:" + std::to_string(info.size()) + ":" + std::to_string(info.lastModified().toMSecsSinceEpoch()) + ":" + *expanded;

    return true;
}

bool
GeoPaintSurface::decodeSurface(const GeoDetail& stored,
                               const std::string& source,
                               Shown* shown,
                               std::string* error)
{
    auto layers = std::make_shared<GeoPaintSurfaceLayers>();
    std::string readError;
    if (!geoPaintSurfaceRead(stored, layers.get(), &readError)) {
        *error = "Cannot read the surface from " + source + ": " + readError;

        return false;
    }
    shown->layers = layers;
    shown->stored = std::make_shared<const GeoDetail>(stored);
    shown->mesh = std::make_shared<const GeoDetail>(geoPaintSurfaceMesh(stored));

    return true;
}

bool
GeoPaintSurface::shownSurface(const GeoPaintSurfaceState& state,
                              Shown* shown,
                              std::string* error) const
{
    std::string key;
    std::string expanded;
    if (!state.stash.empty()) {
        key = "stash:" + state.stash;
    } else if (!state.file.empty()) {
        if (!fileKey(state.file, &expanded, &key, error)) {
            return false;
        }
    } else {
        key = "empty";
    }
    {
        std::lock_guard<std::mutex> guard(_lock);
        if (_shown.mesh && (_shown.key == key)) {
            *shown = _shown;

            return true;
        }
    }
    Shown result;
    result.key = key;
    if (!state.stash.empty()) {
        GeoDetail stored;
        std::string decodeError;
        if (!geoPaintDecodeDetail(state.stash, &stored, &decodeError)) {
            *error = "Cannot read the surface the project holds: " + decodeError;

            return false;
        }
        if (!decodeSurface(stored, "the project", &result, error)) {
            return false;
        }
    } else if (!state.file.empty()) {
        GeoDetail stored;
        try {
            stored = geoFileRead(expanded);
        } catch (const std::exception& e) {
            *error = "Cannot read " + expanded + ": " + e.what();

            return false;
        }
        if (!decodeSurface(stored, expanded, &result, error)) {
            return false;
        }
    } else {
        result.layers = std::make_shared<GeoPaintSurfaceLayers>();
        result.stored = std::make_shared<const GeoDetail>(geoPaintSurfaceStore(GeoPaintSurfaceLayers()));
        result.mesh = std::make_shared<const GeoDetail>(geoPaintSurfaceMesh(*result.stored));
    }
    {
        std::lock_guard<std::mutex> guard(_lock);
        _shown = result;
    }
    *shown = std::move(result);

    return true;
}

bool
GeoPaintSurface::currentLayers(std::shared_ptr<const GeoPaintSurfaceLayers>* layers,
                               std::string* error) const
{
    Shown shown;
    if (!shownSurface(getEditState(), &shown, error)) {
        return false;
    }
    *layers = shown.layers;

    return true;
}

std::shared_ptr<GeoPaintSurfaceEditCommand>
GeoPaintSurface::makeStrokeCommand(std::span<const std::array<double, 3>> points,
                                   bool erase,
                                   std::string* error)
{
    GeoPaintSurfacePlane plane;
    if (!strokePlane(&plane, error)) {
        return nullptr;
    }
    const GeoPaintSurfaceState before = getEditState();
    Shown shown;
    if (!shownSurface(before, &shown, error)) {
        return nullptr;
    }
    GeoPaintSurfaceLayers layers = *shown.layers;
    if (!geoPaintSurfaceStroke(&layers, plane, points, brushRadius(), brushResolution(), erase)) {
        return nullptr;
    }
    GeoPaintSurfaceState after = before;
    // An empty stash means "read Geometry File", so a surface erased to nothing over a file is
    // still stashed.
    after.stash = (layers.empty() && before.file.empty()) ? std::string() : geoPaintEncodeDetail(geoPaintSurfaceStore(layers));

    return std::make_shared<GeoPaintSurfaceEditCommand>(getNode(), before, after,
                                                        (erase ? trText("Erase Surface") : trText("Paint Surface")).toStdString());
}

bool
GeoPaintSurface::applyStroke(std::span<const std::array<double, 3>> points,
                             bool erase,
                             std::string* error)
{
    std::string localError;
    const std::shared_ptr<GeoPaintSurfaceEditCommand> command = makeStrokeCommand(points, erase, error ? error : &localError);
    if (!command || command->isObsolete()) {
        return false;
    }
    pushUndoCommand(command);

    return true;
}

std::string
GeoPaintSurface::defaultFilePath(std::string* error) const
{
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project || !project->hasProjectBeenSavedByUser()) {
        *error = "Save the project first: without a path, the file goes next to the project.";

        return std::string();
    }
    const std::string name = getNode()->getScriptName_mt_safe() + "_surface." + kGeoFileExtension;

    return QDir(project->getProjectPath()).filePath(QString::fromStdString(name)).toStdString();
}

bool
GeoPaintSurface::moveStashToNewFile(std::string* error)
{
    const GeoPaintSurfaceState before = getEditState();
    if (before.stash.empty()) {
        *error = "The project holds no surface to move.";

        return false;
    }
    Shown shown;
    if (!shownSurface(before, &shown, error)) {
        return false;
    }
    std::string path = before.file;
    if (path.empty()) {
        path = defaultFilePath(error);
        if (path.empty()) {
            return false;
        }
    }
    const std::string expanded = expandPath(path);
    try {
        geoFileWrite(*shown.stored, expanded);
    } catch (const std::exception& e) {
        *error = "Cannot write " + expanded + ": " + e.what();

        return false;
    }
    pushEdit(GeoPaintSurfaceState { std::string(), path }, trText("Move Stash To New File").toStdString());

    return true;
}

bool
GeoPaintSurface::loadStashFromFile(std::string* error)
{
    const GeoPaintSurfaceState before = getEditState();
    if (before.file.empty()) {
        *error = "Geometry File is empty.";

        return false;
    }
    Shown shown;
    if (!shownSurface(GeoPaintSurfaceState { std::string(), before.file }, &shown, error)) {
        return false;
    }
    pushEdit(GeoPaintSurfaceState { geoPaintEncodeDetail(*shown.stored), std::string() },
             trText("Load Stash From File").toStdString());

    return true;
}

void
GeoPaintSurface::resetAllChanges()
{
    pushEdit(GeoPaintSurfaceState(), trText("Reset All Changes").toStdString());
}

StatusEnum
GeoPaintSurface::renderGeometry(const GeoRenderActionArgs& /*args*/,
                                GeoDetailConstPtr* outputDetail,
                                std::string* errorMessage)
{
    GeoPaintSurfacePlane plane;
    if (!strokePlane(&plane, errorMessage)) {
        return eStatusFailed;
    }
    Shown shown;
    if (!shownSurface(getEditState(), &shown, errorMessage)) {
        return eStatusFailed;
    }
    *outputDetail = shown.mesh;

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
