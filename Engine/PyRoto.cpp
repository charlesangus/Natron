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

#include "PyRoto.h"

#include <algorithm>
#include <cassert>
#include <stdexcept>

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/EffectInstance.h"
#include "Engine/IsolatedJob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/PyNode.h"
#include "Engine/PyTracker.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoCurvePanelHook.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/RotoKeyframeReduce.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoPaint.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/VectorFollowBake.h"
#include "Engine/VectorFollowKnobs.h"
#include "Engine/VectorFollowLayer.h"
#include "Engine/VectorSampler.h"

NATRON_NAMESPACE_ENTER
NATRON_PYTHON_NAMESPACE_ENTER

namespace {
// True, with a Python RuntimeError set, if a running render or track reads the Roto node whose
// shapes context holds.
bool
refusesShapeEdit(const RotoCurveContextPtr& context)
{
    NodePtr node = context ? context->getNode() : NodePtr();

    return node && IsolatedJob::refusesPythonEdit(node->getEffectInstance().get(), "the shapes");
}
} // anonymous namespace

ItemBase::ItemBase(const RotoItemPtr& item)
    : _item(item)
{
}

ItemBase::~ItemBase()
{
}

void
ItemBase::setLabel(const QString & name)
{
    _item->setLabel( name.toStdString() );
}

QString
ItemBase::getLabel() const
{
    return QString::fromUtf8( _item->getLabel().c_str() );
}

bool
ItemBase::setScriptName(const QString& name)
{
    return _item->setScriptName( name.toStdString() );
}

QString
ItemBase::getScriptName() const
{
    return QString::fromUtf8( _item->getScriptName().c_str() );
}

void
ItemBase::setLocked(bool locked)
{
    _item->setLocked(locked, true, RotoItem::eSelectionReasonOther);
}

bool
ItemBase::getLocked() const
{
    return _item->getLocked();
}

bool
ItemBase::getLockedRecursive() const
{
    return _item->isLockedRecursive();
}

void
ItemBase::setVisible(bool activated)
{
    if (refusesShapeEdit(_item->getContext())) {
        return;
    }
    _item->setGloballyActivated(activated, true);
}

bool
ItemBase::getVisible() const
{
    return _item->isGloballyActivated();
}

Layer*
ItemBase::getParentLayer() const
{
    RotoLayerPtr layer =  _item->getParentLayer();

    if (layer) {
        return new Layer(layer);
    } else {
        return 0;
    }
}

Param*
ItemBase::getParam(const QString& name) const
{
    KnobIPtr knob = _item->getKnobByName(name.toStdString());
    if (!knob) {
        return 0;
    }
    return asItemParam(Effect::createParamWrapperForKnob(knob), _item);
}

Param*
ItemBase::asItemParam(Param* param,
                      const RotoItemPtr& item)
{
    RotoCurveContextPtr context = item ? item->getContext() : RotoCurveContextPtr();

    if (param && context) {
        param->_itemNode = context->getNode();
    }

    return param;
}

Layer::Layer(const RotoItemPtr& item)
    : ItemBase(item)
    , _layer( std::dynamic_pointer_cast<RotoLayer>(item) )
{
}

Layer::~Layer()
{
}

void
Layer::addItem(ItemBase* item)
{
    if (refusesShapeEdit(_layer->getContext())) {
        return;
    }
    _layer->addItem( item->getInternalItem() );
}

void
Layer::insertItem(int pos,
                  ItemBase* item)
{
    if (refusesShapeEdit(_layer->getContext())) {
        return;
    }
    _layer->insertItem(item->getInternalItem(), pos);
}

void
Layer::removeItem(ItemBase* item)
{
    RotoCurveContextPtr context = _layer->getContext();
    if (refusesShapeEdit(context)) {
        return;
    }
    RotoItemPtr internalItem = item ? item->getInternalItem() : RotoItemPtr();
    if (!context || !internalItem || (internalItem->getParentLayer() != _layer)) {
        return;
    }
    // Nothing undoes this removal, so the layers removed with the item are destroyed with the command.
    const UndoCommandPtr followLayers = VectorFollowLayer::removeLayersOf(std::list<RotoItemPtr>(1, internalItem));
    // Through the context, so the item leaves the selection and the panel, and its host data goes with it.
    context->removeItem(internalItem);
}

namespace {
// A wrapper of item's own type, so that Python sees its type's methods; strokes have no type of
// their own.
ItemBase*
wrapItem(const RotoItemPtr& item)
{
    if (!item) {
        return 0;
    }
    if (std::dynamic_pointer_cast<RotoLayer>(item)) {
        return new Layer(item);
    }
    if (std::dynamic_pointer_cast<Bezier>(item)) {
        return new BezierCurve(item);
    }

    return new ItemBase(item);
}
} // anonymous namespace

std::list<ItemBase*>
Layer::getChildren() const
{
    std::list<ItemBase*> ret;
    std::list<RotoItemPtr> items = _layer->getItems_mt_safe();

    for (std::list<RotoItemPtr>::iterator it = items.begin(); it != items.end(); ++it) {
        ret.push_back(wrapItem(*it));
    }

    return ret;
}

BezierCurve::BezierCurve(const RotoItemPtr& item)
    : ItemBase(item)
    , _bezier( std::dynamic_pointer_cast<Bezier>(item) )
{
}

BezierCurve::~BezierCurve()
{
}

void
BezierCurve::setCurveFinished(bool finished)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    _bezier->setCurveFinished(finished);
    _bezier->getContext()->emitRefreshViewerOverlays();
    _bezier->getContext()->evaluateChange();
}

bool
BezierCurve::isCurveFinished() const
{
    return _bezier->isCurveFinished();
}

void
BezierCurve::addControlPoint(double x,
                             double y)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    const std::list<BezierCPPtr>& cps = _bezier->getControlPoints();
    double keyframeTime;

    if ( !cps.empty() ) {
        keyframeTime = cps.front()->getKeyframeTime(false, 0);
    } else {
        keyframeTime = _bezier->getContext()->getTimelineCurrentTime();
    }
    _bezier->addControlPoint(x, y, keyframeTime);
}

void
BezierCurve::addControlPointOnSegment(int index,
                                      double t)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    _bezier->addControlPointAfterIndex(index, t);
}

void
BezierCurve::removeControlPointByIndex(int index)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    _bezier->removeControlPointByIndex(index);
}

void
BezierCurve::movePointByIndex(int index,
                              double time,
                              double dx,
                              double dy)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    _bezier->movePointByIndex(index, time, dx, dy);
}

void
BezierCurve::moveFeatherByIndex(int index,
                                double time,
                                double dx,
                                double dy)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    _bezier->moveFeatherByIndex(index, time, dx, dy);
}

void
BezierCurve::moveLeftBezierPoint(int index,
                                 double time,
                                 double dx,
                                 double dy)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    _bezier->moveLeftBezierPoint(index, time, dx, dy);
}

void
BezierCurve::moveRightBezierPoint(int index,
                                  double time,
                                  double dx,
                                  double dy)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    _bezier->moveRightBezierPoint(index, time, dx, dy);
}

void
BezierCurve::setPointAtIndex(int index,
                             double time,
                             double x,
                             double y,
                             double lx,
                             double ly,
                             double rx,
                             double ry)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    _bezier->setPointAtIndex(false, index, time, x, y, lx, ly, rx, ry);
}

void
BezierCurve::setFeatherPointAtIndex(int index,
                                    double time,
                                    double x,
                                    double y,
                                    double lx,
                                    double ly,
                                    double rx,
                                    double ry)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    _bezier->setPointAtIndex(true, index, time, x, y, lx, ly, rx, ry);
}

int
BezierCurve::getNumControlPoints() const
{
    return _bezier->getControlPointsCount();
}

void
BezierCurve::linkPointToTrack(int index,
                              Track* track)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    TrackMarkerPtr marker = track ? track->getInternalMarker() : TrackMarkerPtr();
    try {
        _bezier->linkPointToTrack(index, marker, _bezier->getContext()->getTimelineCurrentTime());
    } catch (const std::invalid_argument& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
    }
}

void
BezierCurve::unlinkPoint(int index,
                         bool bake)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    try {
        _bezier->unlinkPoint(index, bake);
    } catch (const std::invalid_argument& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
    }
}

void
BezierCurve::getKeyframes(std::list<double>* keys) const
{
    std::set<double> keyframes;

    _bezier->getKeyframeTimes(&keyframes);
    for (std::set<double>::iterator it = keyframes.begin(); it != keyframes.end(); ++it) {
        keys->push_back(*it);
    }
}

void
BezierCurve::getControlPointPosition(int index,
                                     double time,
                                     double* x,
                                     double *y,
                                     double *lx,
                                     double *ly,
                                     double *rx,
                                     double *ry) const
{
    BezierCPPtr cp = _bezier->getControlPointAtIndex(index);

    cp->getPositionAtTime(true, time, ViewIdx(0), x, y);
    cp->getLeftBezierPointAtTime(true, time, ViewIdx(0), lx, ly);
    cp->getRightBezierPointAtTime(true, time, ViewIdx(0), rx, ry);
}

void
BezierCurve::getFeatherPointPosition(int index,
                                     double time,
                                     double* x,
                                     double *y,
                                     double *lx,
                                     double *ly,
                                     double *rx,
                                     double *ry) const
{
    BezierCPPtr cp = _bezier->getFeatherPointAtIndex(index);

    cp->getPositionAtTime(true, time, ViewIdx(0), x, y);
    cp->getLeftBezierPointAtTime(true, time, ViewIdx(0), lx, ly);
    cp->getRightBezierPointAtTime(true, time, ViewIdx(0), rx, ry);
}

void
BezierCurve::setActivated(double time,
                          bool activated)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    _bezier->setActivated(activated, time);
}

bool
BezierCurve::getIsActivated(double time)
{
    return _bezier->isActivated(time);
}

void
BezierCurve::setOpacity(double opacity,
                        double time)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    _bezier->setOpacity(opacity, time);
}

double
BezierCurve::getOpacity(double time) const
{
    return _bezier->getOpacity(time);
}

ColorTuple
BezierCurve::getOverlayColor() const
{
    ColorTuple c;
    double color[4];

    _bezier->getOverlayColor(color);
    c.r = color[0];
    c.g = color[1];
    c.b = color[2];
    c.a = 1.;

    return c;
}

void
BezierCurve::setOverlayColor(double r,
                             double g,
                             double b)
{
    double color[4];

    color[0] = r;
    color[1] = g;
    color[2] = b;
    color[3] = 1.;
    _bezier->setOverlayColor(color);
}

double
BezierCurve::getFeatherDistance(double time) const
{
    return _bezier->getFeatherDistance(time);
}

void
BezierCurve::setFeatherDistance(double dist,
                                double time)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    _bezier->setFeatherDistance(dist, time);
}

double
BezierCurve::getFeatherFallOff(double time) const
{
    return _bezier->getFeatherFallOff(time);
}

void
BezierCurve::setFeatherFallOff(double falloff,
                               double time)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    _bezier->setFeatherFallOff(falloff, time);
}

ColorTuple
BezierCurve::getColor(double time)
{
    ColorTuple c;
    double color[3];

    _bezier->getColor(time, color);
    c.r = color[0];
    c.g = color[1];
    c.b = color[2];
    c.a = 1.;

    return c;
}

void
BezierCurve::setColor(double time,
                      double r,
                      double g,
                      double b)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    _bezier->setColor(time, r, g, b);
}

void
BezierCurve::setCompositingOperator(MergingFunctionEnum op)
{
    if (refusesShapeEdit(_bezier->getContext())) {
        return;
    }
    _bezier->setCompositingOperator( (int)op );
}

MergingFunctionEnum
BezierCurve::getCompositingOperator() const
{
    return (MergingFunctionEnum)_bezier->getCompositingOperator();
}

BooleanParam*
BezierCurve::getActivatedParam() const
{
    KnobBoolPtr ret = _bezier->getActivatedKnob();

    if (ret) {
        return static_cast<BooleanParam*>(asItemParam(new BooleanParam(ret), _bezier));
    }

    return 0;
}

DoubleParam*
BezierCurve::getOpacityParam() const
{
    KnobDoublePtr ret = _bezier->getOpacityKnob();

    if (ret) {
        return static_cast<DoubleParam*>(asItemParam(new DoubleParam(ret), _bezier));
    }

    return 0;
}

DoubleParam*
BezierCurve::getFeatherDistanceParam() const
{
    KnobDoublePtr ret = _bezier->getFeatherKnob();

    if (ret) {
        return static_cast<DoubleParam*>(asItemParam(new DoubleParam(ret), _bezier));
    }

    return 0;
}

DoubleParam*
BezierCurve::getFeatherFallOffParam() const
{
    KnobDoublePtr ret = _bezier->getFeatherFallOffKnob();

    if (ret) {
        return static_cast<DoubleParam*>(asItemParam(new DoubleParam(ret), _bezier));
    }

    return 0;
}

ColorParam*
BezierCurve::getColorParam() const
{
    KnobColorPtr ret = _bezier->getColorKnob();

    if (ret) {
        return static_cast<ColorParam*>(asItemParam(new ColorParam(ret), _bezier));
    }

    return 0;
}

ChoiceParam*
BezierCurve::getCompositingOperatorParam() const
{
    KnobChoicePtr ret = _bezier->getOperatorKnob();

    if (ret) {
        return static_cast<ChoiceParam*>(asItemParam(new ChoiceParam(ret), _bezier));
    }

    return 0;
}

Roto::Roto(const RotoCurveContextPtr& ctx)
    : _ctx(ctx)
{
}

Roto::~Roto()
{
}

Layer*
Roto::getBaseLayer() const
{
    const std::list<RotoLayerPtr>& layers = _ctx->getLayers();

    if ( !layers.empty() ) {
        return new Layer( layers.front() );
    }

    return 0;
}

ItemBase*
Roto::getItemByName(const QString& name) const
{
    return wrapItem(_ctx->getItemByName(name.toStdString()));
}

Layer*
Roto::createLayer()
{
    if (refusesShapeEdit(_ctx)) {
        return 0;
    }
    RotoLayerPtr  layer = _ctx->addLayer();

    if (layer) {
        return new Layer(layer);
    }

    return 0;
}

BezierCurve*
Roto::createBezier(double x,
                   double y,
                   double time)
{
    if (refusesShapeEdit(_ctx)) {
        return 0;
    }
    BezierPtr  ret = _ctx->makeBezier(x, y, kRotoBezierBaseName, time, false);

    if (ret) {
        return new BezierCurve(ret);
    }

    return 0;
}

BezierCurve*
Roto::createEllipse(double x,
                    double y,
                    double diameter,
                    bool fromCenter,
                    double time)
{
    if (refusesShapeEdit(_ctx)) {
        return 0;
    }
    BezierPtr  ret = _ctx->makeEllipse(x, y, diameter, fromCenter, time);

    if (ret) {
        // A finished shape, so render and redraw it as setCurveFinished(true) does.
        _ctx->emitRefreshViewerOverlays();
        _ctx->evaluateChange();

        return new BezierCurve(ret);
    }

    return 0;
}

BezierCurve*
Roto::createRectangle(double x,
                      double y,
                      double size,
                      double time)
{
    if (refusesShapeEdit(_ctx)) {
        return 0;
    }
    BezierPtr  ret = _ctx->makeSquare(x, y, size, time);

    if (ret) {
        // A finished shape, so render and redraw it as setCurveFinished(true) does.
        _ctx->emitRefreshViewerOverlays();
        _ctx->evaluateChange();

        return new BezierCurve(ret);
    }

    return 0;
}

namespace {

PyObject*
raiseValueError(const std::string& message)
{
    PyErr_SetString(PyExc_ValueError, message.c_str());

    return nullptr;
}

PyObject*
frameRangesToPython(const std::vector<VectorFollowFrameRange>& ranges)
{
    PyObject* list = PyList_New((Py_ssize_t)ranges.size());
    Py_ssize_t index = 0;
    for (const VectorFollowFrameRange& range : ranges) {
        PyList_SetItem(list, index++, Py_BuildValue("(ii)", range.first, range.last));
    }

    return list;
}

const char*
passEndName(VectorFollowPassEnd reason)
{
    switch (reason) {
    case VectorFollowPassEnd::eLowConfidence:
        return "lowConfidence";
    case VectorFollowPassEnd::eUnreadable:
        return "unreadable";
    case VectorFollowPassEnd::eNoLayer:
        return "noLayer";
    }

    return "";
}

PyObject*
passStopsToPython(const std::vector<VectorFollowPassStop>& stops)
{
    PyObject* list = PyList_New((Py_ssize_t)stops.size());
    Py_ssize_t index = 0;
    for (const VectorFollowPassStop& stop : stops) {
        PyObject* otherOnly;
        if (stop.otherOnly.empty()) {
            otherOnly = Py_None;
            Py_INCREF(otherOnly);
        } else {
            otherOnly = Py_BuildValue("(ii)", stop.otherOnly.first, stop.otherOnly.last);
        }
        // N hands the reference to otherOnly over to the dict.
        PyList_SetItem(list, index++, Py_BuildValue("{s:s,s:s,s:i,s:N}", "direction", stop.direction == VectorFollowDirection::eForward ? "forward" : "backward", "reason", passEndName(stop.reason), "frame", stop.frame, "otherOnly", otherOnly));
    }

    return list;
}

PyObject*
followReportToPython(const VectorFollowReport& report)
{
    PyObject* result = PyDict_New();
    for (const VectorFollowShapeReport& shape : report.shapes) {
        PyObject* inferred = frameRangesToPython(shape.inferred);
        PyObject* passStops = passStopsToPython(shape.passStops);
        PyObject* unfollowed = frameRangesToPython(shape.unfollowed);
        PyObject* stopFrame;
        if (shape.stopped) {
            stopFrame = PyLong_FromLong(shape.stopFrame);
        } else {
            stopFrame = Py_None;
            Py_INCREF(stopFrame);
        }
        PyObject* entry = PyDict_New();
        PyDict_SetItemString(entry, "inferred", inferred);
        PyDict_SetItemString(entry, "stopFrame", stopFrame);
        PyDict_SetItemString(entry, "passStops", passStops);
        PyDict_SetItemString(entry, "unfollowed", unfollowed);
        PyDict_SetItemString(result, shape.name.c_str(), entry);
        Py_DECREF(inferred);
        Py_DECREF(passStops);
        Py_DECREF(unfollowed);
        Py_DECREF(stopFrame);
        Py_DECREF(entry);
    }

    return result;
}

const VectorFollowControls*
followHost(const RotoCurveContextPtr& context)
{
    const NodePtr host = context ? context->getNode() : NodePtr();
    const EffectInstancePtr effect = host ? host->getEffectInstance() : EffectInstancePtr();
    const RotoCurvePanelHook* hook = effect ? effect->getCurvePanelHook() : nullptr;

    return hook ? hook->getVectorFollowControls() : nullptr;
}

} // anonymous namespace

PyObject*
Roto::runFollow(const char* function,
                const std::list<ItemBase*>& items,
                int first,
                int last,
                int mode,
                const QString& direction,
                const QString& model,
                double confidenceThreshold)
{
    if (refusesShapeEdit(_ctx)) {
        return nullptr;
    }
    const NodePtr host = _ctx->getNode();
    const VectorFollowControls* running = followHost(_ctx);
    if (running && running->isFollowing()) {
        PyErr_SetString(PyExc_RuntimeError, "A follow is already running on this node.");

        return nullptr;
    }

    VectorFollowParams params;
    params.mode = (VectorFollowMode)mode;
    for (ItemBase* item : items) {
        RotoDrawableItemPtr drawable = item ? std::dynamic_pointer_cast<RotoDrawableItem>(item->getInternalItem()) : RotoDrawableItemPtr();
        if (drawable) {
            params.items.push_back(drawable);
        }
    }
    if (params.items.empty()) {
        return raiseValueError(std::string(function) + " needs at least one shape or stroke.");
    }

    if (direction == QString::fromUtf8("forward")) {
        params.direction = VectorFollowDirection::eForward;
    } else if (direction == QString::fromUtf8("backward")) {
        params.direction = VectorFollowDirection::eBackward;
    } else {
        return raiseValueError("direction must be \"forward\" or \"backward\", not \"" + direction.toStdString() + "\".");
    }

    if (model == QString::fromUtf8("perPoint")) {
        params.model = VectorFollowModel::ePerPoint;
    } else if (model == QString::fromUtf8("translate")) {
        params.model = VectorFollowModel::eTranslate;
    } else if (model == QString::fromUtf8("affine")) {
        params.model = VectorFollowModel::eAffine;
    } else if (model == QString::fromUtf8("perspective")) {
        params.model = VectorFollowModel::ePerspective;
    } else {
        return raiseValueError("model must be \"perPoint\", \"translate\", \"affine\" or \"perspective\", not \"" + model.toStdString() + "\".");
    }

    params.source = running ? running->getVectorsSource() : NodePtr();
    if (!params.source) {
        return raiseValueError("Connect the " kVectorFollowInputLabel " input first.");
    }
    params.layers = running->getLayers();
    std::string error;
    if (!VectorSampler::checkSource(params.source, host, first, params.direction, params.layers, &error)) {
        return raiseValueError(params.source->getFullyQualifiedName() + ": " + error);
    }
    params.first = first;
    params.last = last;
    params.confidenceThreshold = confidenceThreshold;

    const VectorFollowReport report = _ctx->followVectors(params);
    if (report.shapes.empty() && !report.error.empty()) {
        return raiseValueError(report.error);
    }
    if (!report.error.empty()) {
        PyErr_SetString(PyExc_RuntimeError, report.error.c_str());

        return nullptr;
    }

    return followReportToPython(report);
}

PyObject*
Roto::followVectors(const std::list<ItemBase*>& items,
                    int first,
                    int last,
                    const QString& direction,
                    const QString& model,
                    double confidenceThreshold)
{
    return runFollow("followVectors", items, first, last, (int)VectorFollowMode::eFollow, direction, model, confidenceThreshold);
}

PyObject*
Roto::blendBetweenKeys(const std::list<ItemBase*>& items,
                       int first,
                       int last,
                       const QString& model,
                       double confidenceThreshold)
{
    return runFollow("blendBetweenKeys", items, first, last, (int)VectorFollowMode::eBlendBetweenKeys, QString::fromUtf8("forward"), model, confidenceThreshold);
}

PyObject*
Roto::reduceKeyframes(const std::list<ItemBase*>& items,
                      int first,
                      int last,
                      double tolerance,
                      const QString& target)
{
    if (refusesShapeEdit(_ctx)) {
        return nullptr;
    }
    const VectorFollowControls* running = followHost(_ctx);
    if (running && running->isFollowing()) {
        PyErr_SetString(PyExc_RuntimeError, "A follow is running on this node.");

        return nullptr;
    }
    std::list<RotoDrawableItemPtr> drawables;
    for (ItemBase* item : items) {
        RotoDrawableItemPtr drawable = item ? std::dynamic_pointer_cast<RotoDrawableItem>(item->getInternalItem()) : RotoDrawableItemPtr();
        if (drawable) {
            drawables.push_back(drawable);
        }
    }
    if (drawables.empty()) {
        return raiseValueError("reduceKeyframes needs at least one shape or stroke.");
    }
    if (first > last) {
        return raiseValueError("first must not be after last.");
    }
    if (!(tolerance >= 0.)) {
        return raiseValueError("tolerance must not be negative.");
    }
    RotoReduceTarget reduceTarget;
    if (target.isEmpty() || (target == QString::fromUtf8("layer"))) {
        reduceTarget = RotoReduceTarget::eFollowLayer;
    } else if (target == QString::fromUtf8("shape")) {
        reduceTarget = RotoReduceTarget::eShapeKeys;
    } else {
        return raiseValueError("target must be \"layer\" or \"shape\", not \"" + target.toStdString() + "\".");
    }

    const std::vector<RotoReducedItem> reduced = reduceRotoKeyframes(_ctx, drawables, first, last, tolerance, reduceTarget);
    PyObject* result = PyDict_New();
    for (const RotoReducedItem& item : reduced) {
        PyObject* frames = PyList_New((Py_ssize_t)item.removed.size());
        Py_ssize_t index = 0;
        for (int frame : item.removed) {
            PyList_SetItem(frames, index++, PyLong_FromLong(frame));
        }
        PyDict_SetItemString(result, item.item->getScriptName().c_str(), frames);
        Py_DECREF(frames);
    }

    return result;
}

namespace {

PyObject*
namesToPython(const std::list<RotoDrawableItemPtr>& items)
{
    std::vector<std::string> names;
    for (const RotoDrawableItemPtr& item : items) {
        names.push_back(item->getScriptName());
    }
    std::sort(names.begin(), names.end());
    PyObject* list = PyList_New((Py_ssize_t)names.size());
    Py_ssize_t index = 0;
    for (const std::string& name : names) {
        PyList_SetItem(list, index++, PyUnicode_FromString(name.c_str()));
    }

    return list;
}

} // anonymous namespace

RotoDrawableItemPtr
Roto::ownDrawable(ItemBase* item,
                  const char* function) const
{
    const RotoDrawableItemPtr drawable = item ? std::dynamic_pointer_cast<RotoDrawableItem>(item->getInternalItem()) : RotoDrawableItemPtr();
    if (!drawable || (drawable->getContext() != _ctx)) {
        (void)raiseValueError(std::string(function) + " needs a shape or stroke of this node.");

        return RotoDrawableItemPtr();
    }

    return drawable;
}

bool
Roto::layerItems(const std::list<ItemBase*>& items,
                 const char* function,
                 std::list<RotoDrawableItemPtr>* drawables) const
{
    if (refusesShapeEdit(_ctx)) {
        return false;
    }
    const VectorFollowControls* running = followHost(_ctx);
    if (running && running->isFollowing()) {
        PyErr_SetString(PyExc_RuntimeError, "A follow is running on this node.");

        return false;
    }
    for (ItemBase* item : items) {
        const RotoDrawableItemPtr drawable = ownDrawable(item, function);
        if (!drawable) {
            return false;
        }
        drawables->push_back(drawable);
    }
    if (drawables->empty()) {
        (void)raiseValueError(std::string(function) + " needs at least one shape or stroke.");

        return false;
    }

    return true;
}

Effect*
Roto::getFollowLayer(ItemBase* item) const
{
    const RotoDrawableItemPtr drawable = ownDrawable(item, "getFollowLayer");
    if (!drawable) {
        return nullptr;
    }
    const NodePtr layer = VectorFollowLayer::hasCurves(drawable) ? VectorFollowLayer::layerOf(drawable) : NodePtr();

    return layer ? new Effect(layer) : nullptr;
}

PyObject*
Roto::clearFollowLayer(const std::list<ItemBase*>& items)
{
    std::list<RotoDrawableItemPtr> drawables;
    if (!layerItems(items, "clearFollowLayer", &drawables)) {
        return nullptr;
    }

    return namesToPython(VectorFollowLayer::clearLayers(_ctx, drawables));
}

PyObject*
Roto::bakeFollowLayer(const std::list<ItemBase*>& items)
{
    std::list<RotoDrawableItemPtr> drawables;
    if (!layerItems(items, "bakeFollowLayer", &drawables)) {
        return nullptr;
    }

    return namesToPython(VectorFollowLayer::bakeLayers(_ctx, drawables));
}

PyObject*
Roto::setFollowLayerEnabled(const std::list<ItemBase*>& items,
                            bool enabled)
{
    std::list<RotoDrawableItemPtr> drawables;
    if (!layerItems(items, "setFollowLayerEnabled", &drawables)) {
        return nullptr;
    }

    return namesToPython(VectorFollowLayer::setLayersEnabled(_ctx, drawables, enabled));
}

bool
Roto::isFollowLayerEnabled(ItemBase* item) const
{
    const RotoDrawableItemPtr drawable = ownDrawable(item, "isFollowLayerEnabled");

    return drawable && VectorFollowLayer::isEnabled(drawable);
}

namespace {

const char*
followStatusName(const VectorFollowReport& report)
{
    if (report.sourceLost) {
        return "sourceLost";
    }
    if (!report.error.empty()) {
        return "error";
    }

    return report.aborted ? "aborted" : "done";
}

} // anonymous namespace

bool
Roto::isFollowingVectors() const
{
    const VectorFollowControls* follow = followHost(_ctx);

    return follow && follow->isFollowing();
}

PyObject*
Roto::getLastFollowReport() const
{
    const VectorFollowControls* follow = followHost(_ctx);
    VectorFollowReport report;
    if (!follow || !follow->getLastReport(&report)) {
        Py_RETURN_NONE;
    }
    PyObject* shapes = followReportToPython(report);
    const std::string message = formatVectorFollowReport(report);

    // N hands the reference to shapes over to the dict.
    return Py_BuildValue("{s:s,s:s,s:s,s:N}", "status", followStatusName(report), "error", report.error.c_str(), "message", message.c_str(), "shapes", shapes);
}

NATRON_PYTHON_NAMESPACE_EXIT
NATRON_NAMESPACE_EXIT
