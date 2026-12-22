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

#include "GeoAttribPaintInteract.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include <QtConcurrentRun>
#include <QtCore/QObject>
#include <QtCore/QTimer>

#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribPaint.h"
#include "Engine/Nodes/Geometry/GeoAttribPaintBrush.h"
#include "Engine/Nodes/Geometry/GeoPaintMesh.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr int kFlushIntervalMs = 16;

template <typename K>
std::shared_ptr<K>
knobOf(const GeoAttribPaint* node,
       const char* name)
{
    return std::dynamic_pointer_cast<K>(node->getKnobByName(name));
}

double
doubleOf(const GeoAttribPaint* node,
         const char* name,
         int dimension = 0)
{
    const KnobDoublePtr knob = knobOf<KnobDouble>(node, name);

    return knob ? knob->getValue(dimension) : 0.;
}

bool
boolOf(const GeoAttribPaint* node,
       const char* name)
{
    const KnobBoolPtr knob = knobOf<KnobBool>(node, name);

    return knob && knob->getValue();
}

int
choiceOf(const GeoAttribPaint* node,
         const char* name)
{
    const KnobChoicePtr knob = knobOf<KnobChoice>(node, name);

    return knob ? knob->getValue() : 0;
}

void
hashIndexMap(ContentHasher& hasher,
             const GeoIndexMap& map)
{
    hasher.appendI64(map.offsetSize());
    hasher.appendI64(map.size());
    if (map.isTrivial()) {
        return;
    }
    for (GeoOffset p = 0; p < map.pageCount(); ++p) {
        if (const GeoIndexMap::LivePage* live = map.livePage(p)) {
            hasher.appendI64(p);
            hasher.appendBytes(live->words.data(), sizeof(live->words));
        }
    }
}

// A hash of what buildGeoPaintMesh() reads: the index maps, the topology, P, N and uv. Painted
// attributes are left out, so a displayed detail that differs from the input only by them hashes
// as the input does.
U64
meshHash(const GeoDetail& detail)
{
    ContentHasher hasher;
    hashIndexMap(hasher, detail.pointMap());
    hashIndexMap(hasher, detail.vertexMap());
    hashIndexMap(hasher, detail.primitiveMap());
    hasher.appendU64(detail.topology().contentHash());
    const GeoAttribute* p = detail.findAttribute(eGeoAttribClassPoint, "P");
    const GeoAttribute* n = detail.findAttribute(eGeoAttribClassPoint, "N");
    hasher.appendU64(p ? p->contentHash() : 0);
    hasher.appendU64(n ? n->contentHash() : 0);
    for (int c = 0; c < kGeoAttribClassCount; ++c) {
        const GeoAttribute* uv = detail.findAttribute((GeoAttribClassEnum)c, "uv");
        hasher.appendU64(uv ? uv->contentHash() : 0);
    }

    return hasher.finalize();
}

} // namespace

GeoAttribPaintInteract::GeoAttribPaintInteract(GeoAttribPaint* node)
    : _node(node)
    , _flushTimer(new QTimer())
    , _evaluating(std::make_shared<std::atomic<bool>>(false))
    , _displayedMesh(std::make_shared<DisplayedMesh>())
{
    _flushTimer->setSingleShot(true);
    QObject::connect(_flushTimer.get(), &QTimer::timeout, [this]() { flush(); });
}

GeoAttribPaintInteract::~GeoAttribPaintInteract()
{
}

GeoPaintOperationEnum
GeoAttribPaintInteract::operationFor(Qt::MouseButton button,
                                     Qt::KeyboardModifiers modifiers) const
{
    const bool middle = (button == Qt::MiddleButton);
    if ((button != Qt::LeftButton) && !middle) {
        return eGeoPaintOperationPaintFG;
    }
    const char* name;
    if (modifiers & Qt::ShiftModifier) {
        name = middle ? kGeoAttribPaintParamShiftMiddleButtonOperation : kGeoAttribPaintParamShiftLeftButtonOperation;
    } else if (modifiers & Qt::ControlModifier) {
        name = middle ? kGeoAttribPaintParamCtrlMiddleButtonOperation : kGeoAttribPaintParamCtrlLeftButtonOperation;
    } else {
        name = middle ? kGeoAttribPaintParamMiddleButtonOperation : kGeoAttribPaintParamLeftButtonOperation;
    }

    return (GeoPaintOperationEnum)std::clamp(choiceOf(_node, name), 0, (int)eGeoPaintOperationSampleBG);
}

void
GeoAttribPaintInteract::requestEvaluation(double time)
{
    if (_evaluating->exchange(true)) {
        return;
    }
    const NodePtr node = _node->getNode();
    const EffectInstanceWPtr weak = node ? node->getEffectInstance() : EffectInstancePtr();
    const std::shared_ptr<std::atomic<bool>> evaluating = _evaluating;
    QtConcurrent::run([weak, evaluating, time]() {
        {
            // The worker may hold the last reference to the node; it is released on the main thread.
            SceneNodeAuthoring::EffectReleasedOnMainThread held(weak.lock());
            if (held.get()) {
                GeoDetailConstPtr detail;
                std::string error;
                (void)held.get()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0)), &detail, &error);
            }
        }
        *evaluating = false;
    });
}

U64
GeoAttribPaintInteract::meshHashOf(const GeoDetailConstPtr& detail,
                                   MeshHashMemo* memo)
{
    if (!detail) {
        return 0;
    }
    if (memo->detail.lock() != detail) {
        memo->detail = detail;
        memo->hash = meshHash(*detail);
    }

    return memo->hash;
}

bool
GeoAttribPaintInteract::hitSource(const GeoDetailConstPtr& displayed,
                                  double time,
                                  HitSource* source)
{
    const std::shared_ptr<const GeoAttribPaint::PaintContext> context = _node->getPaintContext();
    if (!context || !context->mesh) {
        requestEvaluation(time);
        _message = "The node has not cooked yet; paint again once it has.";

        return false;
    }
    source->input = context->input;
    source->inputMesh = context->mesh;
    source->detail = context->input;
    source->mesh = context->mesh;
    if (!displayed || !boolOf(_node, kGeoAttribPaintParamPaintOnDisplayedNode)) {
        return true;
    }
    if (displayed->pointCount() != context->input->pointCount()) {
        _message = "Paint On Displayed Node: the displayed geometry has " + std::to_string(displayed->pointCount())
            + " points but the input has " + std::to_string(context->input->pointCount()) + ", so it cannot be painted.";

        return false;
    }
    const U64 hash = meshHashOf(displayed, &_displayedHash);
    if (hash == meshHashOf(context->input, &_inputHash)) {
        // The same geometry as the input, so the input's mesh indexes it.
        source->detail = displayed;

        return true;
    }
    const std::shared_ptr<DisplayedMesh> cell = _displayedMesh;
    std::lock_guard<std::mutex> guard(cell->lock);
    if (cell->mesh && (cell->hash == hash)) {
        source->detail = displayed;
        source->mesh = cell->mesh;

        return true;
    }
    _message = "Paint On Displayed Node: preparing the displayed geometry; paint again in a moment.";
    if (!cell->building || (cell->hash != hash)) {
        cell->building = true;
        cell->hash = hash;
        cell->mesh.reset();
        QtConcurrent::run([cell, displayed, hash]() {
            auto mesh = std::make_shared<GeoPaintMesh>();
            std::string error;
            const bool built = buildGeoPaintMesh(*displayed, [cell, hash]() {
                std::lock_guard<std::mutex> guard(cell->lock);

                return cell->hash != hash; }, mesh.get(), &error);
            std::lock_guard<std::mutex> guard(cell->lock);
            if (cell->hash == hash) {
                cell->building = false;
                if (built) {
                    cell->mesh = mesh;
                }
            }
        });
    }

    return false;
}

bool
GeoAttribPaintInteract::hitTest(const HitSource& source,
                                double u,
                                double v,
                                double pressure,
                                double spraySize,
                                GeoPaintSample* sample) const
{
    sample->camera = _camera;
    sample->viewWidth = _viewWidth;
    sample->viewHeight = _viewHeight;
    sample->u = u;
    sample->v = v;
    sample->pressure = pressure;
    if (!geoPaintRaycast(*source.mesh, sample)
        && !geoPaintHitFallback(*source.detail, *source.mesh, _camera, u, v, spraySize, sample)) {
        return false;
    }
    if (source.detail != source.input) {
        // Carry the hit on the displayed geometry to the same spot of the input.
        GeoPaintSample placed;
        if (!geoPaintPlaceSample(*source.input, *source.inputMesh, eGeoPaintRecachePrimitiveUV, *sample, &placed, spraySize)) {
            return false;
        }
        *sample = placed;
    }

    return true;
}

bool
GeoAttribPaintInteract::resolveStroke(GeoPaintOperationEnum operation,
                                      GeoPaintStroke* stroke)
{
    std::vector<GeoAttribPaintAttribute> attributes;
    std::string error;
    if (!_node->getAttributes(&attributes, &error)) {
        _message = error;

        return false;
    }
    const KnobChoicePtr choice = knobOf<KnobChoice>(_node, kGeoAttribPaintParamAttribute);
    const std::string name = choice ? choice->getActiveEntry().id : std::string();
    const auto it = std::find_if(attributes.begin(), attributes.end(), [&name](const GeoAttribPaintAttribute& a) { return a.name == name; });
    if (it == attributes.end()) {
        _message = "The Attribute \"" + name + "\" is not in the Attributes table.";

        return false;
    }
    *stroke = GeoPaintStroke();
    stroke->attribute = it->name;
    stroke->attribType = it->type;
    switch (operation) {
    case eGeoPaintOperationSmooth:
        stroke->operation = eGeoPaintStrokeSmooth;
        break;
    case eGeoPaintOperationErase:
        stroke->operation = eGeoPaintStrokeErase;
        break;
    default:
        stroke->operation = eGeoPaintStrokePaint;
        break;
    }
    const bool background = (operation == eGeoPaintOperationPaintBG);
    if (it->type == eGeoPaintAttribColor) {
        const char* knob = background ? kGeoAttribPaintParamBackgroundColor : kGeoAttribPaintParamForegroundColor;
        const KnobColorPtr color = knobOf<KnobColor>(_node, knob);
        for (int c = 0; c < 3; ++c) {
            stroke->value[c] = color ? color->getValue(c) : 0.;
        }
    } else if (it->type == eGeoPaintAttribFloat) {
        stroke->value[0] = doubleOf(_node, background ? kGeoAttribPaintParamBackgroundFloat : kGeoAttribPaintParamForegroundFloat);
    } else {
        const KnobIntPtr integer = knobOf<KnobInt>(_node, background ? kGeoAttribPaintParamBackgroundInteger : kGeoAttribPaintParamForegroundInteger);
        stroke->intValue = integer ? integer->getValue() : 0;
    }
    stroke->mode = (GeoPaintModeEnum)std::clamp(choiceOf(_node, kGeoAttribPaintParamPaintMode), 0, (int)eGeoPaintModeMultiply);
    stroke->shape = (GeoPaintShapeEnum)std::clamp(choiceOf(_node, kGeoAttribPaintParamShape), 0, (int)eGeoPaintShapeNearestPoint);
    stroke->radius = doubleOf(_node, kGeoAttribPaintParamRadius);
    stroke->spraySize = doubleOf(_node, kGeoAttribPaintParamSpraySize);
    stroke->opacity = doubleOf(_node, kGeoAttribPaintParamOpacity);
    stroke->softEdge = doubleOf(_node, kGeoAttribPaintParamSoftEdge);
    stroke->connectedOnly = boolOf(_node, kGeoAttribPaintParamConnectedOnly);
    stroke->frontFaceOnly = boolOf(_node, kGeoAttribPaintParamFrontFaceOnly);
    stroke->visibleOnly = boolOf(_node, kGeoAttribPaintParamVisibleOnly);
    stroke->visibilityBias = doubleOf(_node, kGeoAttribPaintParamVisibilityBias);
    stroke->opacityPressure = doubleOf(_node, kGeoAttribPaintParamOpacityPressure);
    stroke->radiusPressure = doubleOf(_node, kGeoAttribPaintParamRadiusPressure);
    const KnobStringPtr group = knobOf<KnobString>(_node, kGeoAttribPaintParamGroup);
    stroke->group = group ? group->getValue() : std::string();
    stroke->mirror = boolOf(_node, kGeoAttribPaintParamEnableMirroring);
    for (int c = 0; c < 3; ++c) {
        stroke->mirrorOrigin[c] = doubleOf(_node, kGeoAttribPaintParamOrigin, c);
        stroke->mirrorDirection[c] = doubleOf(_node, kGeoAttribPaintParamDirection, c);
    }

    return true;
}

bool
GeoAttribPaintInteract::sampleValue(const GeoPaintSample& sample,
                                    bool background)
{
    const std::shared_ptr<const GeoAttribPaint::PaintContext> context = _node->getPaintContext();
    const GeoDetailConstPtr output = context ? context->output : GeoDetailConstPtr();
    GeoPaintStroke stroke;
    if (!output || !context->mesh || !resolveStroke(eGeoPaintOperationPaintFG, &stroke)) {
        if (_message.empty()) {
            _message = "The node has not cooked yet; sample again once it has.";
        }

        return false;
    }
    const GeoAttribute* attribute = output->findAttribute(eGeoAttribClassPoint, stroke.attribute);
    if (!attribute || attribute->isArray() || (attribute->storage() == eGeoStorageString)) {
        _message = "The output has no point attribute \"" + stroke.attribute + "\" to sample.";

        return false;
    }
    // Corner point numbers and their weights; one corner for a hit on a point.
    std::vector<std::pair<GeoIndex, double>> corners;
    const std::int64_t triangle = (sample.primitive >= 0) ? context->mesh->triangleOf(sample.primitive, sample.primitiveTriangle) : -1;
    if (triangle >= 0) {
        for (int k = 0; k < 3; ++k) {
            corners.emplace_back(context->mesh->cornerPoints[(std::size_t)triangle][k], sample.barycentrics[k]);
        }
    } else if (sample.point >= 0) {
        corners.emplace_back(sample.point, 1.);
    } else {
        _message = "Nothing to sample under the pen.";

        return false;
    }
    const GeoIndexMap& map = output->pointMap();
    auto component = [&](GeoIndex point, int c) {
        const std::size_t offset = (std::size_t)map.offsetFromIndex(point);
        switch (attribute->storage()) {
        case eGeoStorageFloat32:
            return (double)attribute->get<float>(offset, c);
        case eGeoStorageFloat64:
            return attribute->get<double>(offset, c);
        case eGeoStorageInt32:
            return (double)attribute->get<std::int32_t>(offset, c);
        case eGeoStorageInt64:
            return (double)attribute->get<std::int64_t>(offset, c);
        case eGeoStorageString:
            break;
        }

        return 0.;
    };
    _node->setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOnCreateNewCommand);
    if (stroke.attribType == eGeoPaintAttribInteger) {
        const auto nearest = std::max_element(corners.begin(), corners.end(),
                                              [](const std::pair<GeoIndex, double>& a, const std::pair<GeoIndex, double>& b) { return a.second < b.second; });
        const KnobIntPtr knob = knobOf<KnobInt>(_node, background ? kGeoAttribPaintParamBackgroundInteger : kGeoAttribPaintParamForegroundInteger);
        if (knob) {
            knob->setValueFromPlugin((int)std::llround(component(nearest->first, 0)), ViewSpec::all(), 0);
        }
    } else {
        const int tuple = std::min(attribute->tupleSize(), (stroke.attribType == eGeoPaintAttribColor) ? 3 : 1);
        std::array<double, 3> value = { 0., 0., 0. };
        for (const auto& corner : corners) {
            for (int c = 0; c < tuple; ++c) {
                value[c] += corner.second * component(corner.first, c);
            }
        }
        if (stroke.attribType == eGeoPaintAttribColor) {
            const KnobColorPtr knob = knobOf<KnobColor>(_node, background ? kGeoAttribPaintParamBackgroundColor : kGeoAttribPaintParamForegroundColor);
            for (int c = 0; (c < 3) && knob; ++c) {
                knob->setValueFromPlugin(value[c], ViewSpec::all(), c);
            }
        } else {
            const KnobDoublePtr knob = knobOf<KnobDouble>(_node, background ? kGeoAttribPaintParamBackgroundFloat : kGeoAttribPaintParamForegroundFloat);
            if (knob) {
                knob->setValueFromPlugin(value[0], ViewSpec::all(), 0);
            }
        }
    }
    _node->setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOff);

    return true;
}

bool
GeoAttribPaintInteract::penDown(const SceneRaster::ExplicitCamera& camera,
                                int viewWidth,
                                int viewHeight,
                                double u,
                                double v,
                                double pressure,
                                double /*timestamp*/,
                                double time,
                                Qt::MouseButton button,
                                Qt::KeyboardModifiers modifiers,
                                const GeoDetailConstPtr& displayed)
{
    if (_penDown) {
        endStroke();
    }
    _message.clear();
    _camera = camera;
    _viewWidth = viewWidth;
    _viewHeight = viewHeight;
    _displayed = displayed;
    HitSource source;
    if (!hitSource(displayed, time, &source)) {
        return false;
    }
    const GeoPaintOperationEnum operation = operationFor(button, modifiers);
    if ((operation == eGeoPaintOperationSampleFG) || (operation == eGeoPaintOperationSampleBG)) {
        GeoPaintSample sample;
        if (!hitTest(source, u, v, pressure, doubleOf(_node, kGeoAttribPaintParamSpraySize), &sample)) {
            _message = "Nothing to sample under the pen.";

            return false;
        }

        return sampleValue(sample, operation == eGeoPaintOperationSampleBG);
    }
    GeoPaintStroke stroke;
    if (!resolveStroke(operation, &stroke)) {
        return false;
    }
    _stroke = std::move(stroke);
    _source = source;
    _penDown = true;
    _sinceFlush.start();
    penMotion(u, v, pressure, 0.);

    return true;
}

bool
GeoAttribPaintInteract::penMotion(double u,
                                  double v,
                                  double pressure,
                                  double /*timestamp*/)
{
    if (!_penDown) {
        return false;
    }
    GeoPaintSample sample;
    const bool hit = hitTest(_source, u, v, pressure, _stroke.spraySize, &sample);
    // Only Screen and Fill paint without a hit.
    if (!hit && (_stroke.shape != eGeoPaintShapeScreen) && (_stroke.shape != eGeoPaintShapeFill)) {
        return true;
    }
    if (!hit) {
        sample = GeoPaintSample();
        sample.camera = _camera;
        sample.viewWidth = _viewWidth;
        sample.viewHeight = _viewHeight;
        sample.u = u;
        sample.v = v;
        sample.pressure = pressure;
    }
    _stroke.samples.push_back(sample);
    _dirty = true;
    const qint64 elapsed = _sinceFlush.elapsed();
    if (elapsed >= kFlushIntervalMs) {
        flush();
    } else if (!_flushTimer->isActive()) {
        _flushTimer->start(int(kFlushIntervalMs - elapsed));
    }

    return true;
}

void
GeoAttribPaintInteract::flush()
{
    _flushTimer->stop();
    if (!_penDown || !_dirty) {
        return;
    }
    _dirty = false;
    _sinceFlush.restart();
    const KnobStringPtr knob = _node->getActiveStrokeKnob();
    if (knob) {
        knob->setValue(encodeStrokes(std::vector<GeoPaintStroke>(1, _stroke)));
    }
}

bool
GeoAttribPaintInteract::penUp(std::string* before,
                              std::string* after,
                              bool* bypassTurnedOff)
{
    if (bypassTurnedOff) {
        *bypassTurnedOff = false;
    }
    if (!_penDown) {
        return false;
    }
    _flushTimer->stop();
    _dirty = false;
    _penDown = false;
    const KnobStringPtr knob = _node->getStrokeGeometryKnob();
    const std::string previous = knob ? knob->getValue() : std::string();
    GeoAttribPaint::StrokeSet current;
    std::string error;
    std::vector<GeoPaintStroke> strokes;
    if (_node->currentStrokes(&current, &error)) {
        strokes = *current.strokes;
    }
    const bool painted = !_stroke.samples.empty();
    if (painted) {
        strokes.push_back(_stroke);
    }
    const std::string next = painted ? encodeStrokes(strokes) : previous;
    _node->commitStrokes(next);
    if (painted && boolOf(_node, kGeoAttribPaintParamUpdatePointCacheOnStroke)) {
        const KnobBoolPtr bypass = knobOf<KnobBool>(_node, kGeoAttribPaintParamBypassPointCache);
        if (bypass && bypass->getValue()) {
            bypass->setValue(false);
            if (bypassTurnedOff) {
                *bypassTurnedOff = true;
            }
        }
    }
    _stroke = GeoPaintStroke();
    _source = HitSource();
    if (before) {
        *before = previous;
    }
    if (after) {
        *after = next;
    }

    return true;
}

void
GeoAttribPaintInteract::endStroke()
{
    EndedStroke ended;
    if (!penUp(&ended.before, &ended.after, &ended.bypassTurnedOff) || (ended.before == ended.after)) {
        return;
    }
    if (_ended) {
        // Two strokes ended before the caller took the first: one change from the first's before.
        _ended->after = ended.after;
        _ended->bypassTurnedOff = _ended->bypassTurnedOff || ended.bypassTurnedOff;
    } else {
        _ended = ended;
    }
}

bool
GeoAttribPaintInteract::takeEndedStroke(std::string* before,
                                        std::string* after,
                                        bool* bypassTurnedOff)
{
    if (!_ended) {
        return false;
    }
    *before = _ended->before;
    *after = _ended->after;
    *bypassTurnedOff = _ended->bypassTurnedOff;
    _ended.reset();

    return true;
}

void
GeoAttribPaintInteract::resizeBrush(double factor)
{
    if (!(factor > 0.)) {
        return;
    }
    const bool screen = choiceOf(_node, kGeoAttribPaintParamShape) == (int)eGeoPaintShapeScreen;
    const KnobDoublePtr knob = knobOf<KnobDouble>(_node, screen ? kGeoAttribPaintParamSpraySize : kGeoAttribPaintParamRadius);
    if (knob) {
        knob->setValue(knob->getValue() * factor);
    }
}

bool
GeoAttribPaintInteract::brushPreview(const SceneRaster::ExplicitCamera& camera,
                                     int viewWidth,
                                     int viewHeight,
                                     double u,
                                     double v,
                                     const GeoDetailConstPtr& displayed,
                                     BrushPreview* preview)
{
    *preview = BrushPreview();
    const std::shared_ptr<const GeoAttribPaint::PaintContext> context = _node->getPaintContext();
    if (!context || !context->mesh) {
        return false;
    }
    HitSource source;
    source.input = context->input;
    source.inputMesh = context->mesh;
    source.detail = context->input;
    source.mesh = context->mesh;
    const U64 displayedHash = (displayed && boolOf(_node, kGeoAttribPaintParamPaintOnDisplayedNode)) ? meshHashOf(displayed, &_displayedHash) : 0;
    if (displayedHash && (displayedHash == meshHashOf(context->input, &_inputHash))) {
        source.detail = displayed;
    } else if (displayedHash) {
        std::lock_guard<std::mutex> guard(_displayedMesh->lock);
        if (!_displayedMesh->mesh || (_displayedMesh->hash != displayedHash)) {
            return false;
        }
        source.detail = displayed;
        source.mesh = _displayedMesh->mesh;
    }
    const bool screen = choiceOf(_node, kGeoAttribPaintParamShape) == (int)eGeoPaintShapeScreen;
    const double spraySize = doubleOf(_node, kGeoAttribPaintParamSpraySize);
    preview->screenSpace = screen;
    preview->radius = screen ? spraySize : doubleOf(_node, kGeoAttribPaintParamRadius);
    const SceneRaster::ExplicitCamera savedCamera = _camera;
    const int savedWidth = _viewWidth;
    const int savedHeight = _viewHeight;
    _camera = camera;
    _viewWidth = viewWidth;
    _viewHeight = viewHeight;
    GeoPaintSample sample;
    // The cursor shows where the displayed geometry is hit, so the hit is not carried to the input.
    source.input = source.detail;
    preview->hasHit = hitTest(source, u, v, 1., spraySize, &sample);
    _camera = savedCamera;
    _viewWidth = savedWidth;
    _viewHeight = savedHeight;
    if (preview->hasHit) {
        preview->position = sample.hitPosition;
        preview->normal = sample.hitNormal;
    }

    return true;
}

NATRON_NAMESPACE_EXIT
