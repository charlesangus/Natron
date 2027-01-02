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

#include "RotoContext.h"

#include <cassert>
#include <list>
#include <memory>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QMutex>
#include <QThread>

#include "Serialization/RotoSerialization.h"

#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/BezierCPPrivate.h"
#include "Engine/Curve.h"
#include "Engine/FeatherPoint.h"
#include "Engine/Knob.h"
#include "Engine/RotoContextPrivate.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/RotoItem.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoStrokeItem.h"

NATRON_NAMESPACE_ENTER

void
BezierCP::toSerialization(Serialization::BezierCPSerialization* serialization) const
{
    // The GUI copy is never behind the internal one, and alone holds edits made during a render
    // until they are written back. Writing them back here would change the curves under the render.
    _imp->guiCurveX->toSerialization(&serialization->xCurve);
    _imp->guiCurveY->toSerialization(&serialization->yCurve);
    _imp->guiCurveLeftBezierX->toSerialization(&serialization->leftXCurve);
    _imp->guiCurveLeftBezierY->toSerialization(&serialization->leftYCurve);
    _imp->guiCurveRightBezierX->toSerialization(&serialization->rightXCurve);
    _imp->guiCurveRightBezierY->toSerialization(&serialization->rightYCurve);

    const std::string trackerName = getTrackLinkTrackerName();
    const std::string trackName = getTrackLinkTrackName();

    QMutexLocker k(&_imp->staticPositionMutex);
    serialization->hasTrackLink = bool(_imp->guiTrackLink);
    if (_imp->guiTrackLink) {
        serialization->trackLinkTracker = trackerName;
        serialization->trackLinkTrack = trackName;
        serialization->trackOffsetX = _imp->guiTrackOffsets.x;
        serialization->trackOffsetY = _imp->guiTrackOffsets.y;
        serialization->trackOffsetLeftX = _imp->guiTrackOffsets.leftX;
        serialization->trackOffsetLeftY = _imp->guiTrackOffsets.leftY;
        serialization->trackOffsetRightX = _imp->guiTrackOffsets.rightX;
        serialization->trackOffsetRightY = _imp->guiTrackOffsets.rightY;
        serialization->trackFrozenX = _imp->guiTrackLink->frozenX;
        serialization->trackFrozenY = _imp->guiTrackLink->frozenY;
    }
    serialization->x = _imp->guiX;
    serialization->y = _imp->guiY;
    serialization->leftX = _imp->guiLeftX;
    serialization->leftY = _imp->guiLeftY;
    serialization->rightX = _imp->guiRightX;
    serialization->rightY = _imp->guiRightY;
    serialization->broken = _imp->guiBroken;
}

void
BezierCP::fromSerialization(const Serialization::BezierCPSerialization& serialization)
{
    Curve xCurve, yCurve, leftXCurve, leftYCurve, rightXCurve, rightYCurve;

    xCurve.fromSerialization(serialization.xCurve);
    yCurve.fromSerialization(serialization.yCurve);
    leftXCurve.fromSerialization(serialization.leftXCurve);
    leftYCurve.fromSerialization(serialization.leftYCurve);
    rightXCurve.fromSerialization(serialization.rightXCurve);
    rightYCurve.fromSerialization(serialization.rightYCurve);

    _imp->curveX->clone(xCurve);
    _imp->curveY->clone(yCurve);
    _imp->curveLeftBezierX->clone(leftXCurve);
    _imp->curveLeftBezierY->clone(leftYCurve);
    _imp->curveRightBezierX->clone(rightXCurve);
    _imp->curveRightBezierY->clone(rightYCurve);

    _imp->guiCurveX->clone(xCurve);
    _imp->guiCurveY->clone(yCurve);
    _imp->guiCurveLeftBezierX->clone(leftXCurve);
    _imp->guiCurveLeftBezierY->clone(leftYCurve);
    _imp->guiCurveRightBezierX->clone(rightXCurve);
    _imp->guiCurveRightBezierY->clone(rightYCurve);

    QMutexLocker k(&_imp->staticPositionMutex);
    _imp->x = serialization.x;
    _imp->y = serialization.y;
    _imp->leftX = serialization.leftX;
    _imp->leftY = serialization.leftY;
    _imp->rightX = serialization.rightX;
    _imp->rightY = serialization.rightY;

    _imp->guiX = serialization.x;
    _imp->guiY = serialization.y;
    _imp->guiLeftX = serialization.leftX;
    _imp->guiLeftY = serialization.leftY;
    _imp->guiRightX = serialization.rightX;
    _imp->guiRightY = serialization.rightY;

    _imp->broken = serialization.broken;
    _imp->guiBroken = serialization.broken;

    // The track is resolved by name once every node exists (see
    // RotoCurveContext::resolveTrackLinks()).
    if (serialization.hasTrackLink) {
        std::shared_ptr<BezierCPTrackLink> link = std::make_shared<BezierCPTrackLink>();
        link->trackerName = serialization.trackLinkTracker;
        link->trackName = serialization.trackLinkTrack;
        link->frozenX = serialization.trackFrozenX;
        link->frozenY = serialization.trackFrozenY;
        _imp->setTrackLink(&_imp->trackLink, link);
        _imp->setTrackLink(&_imp->guiTrackLink, link);
        _imp->trackOffsets.x = serialization.trackOffsetX;
        _imp->trackOffsets.y = serialization.trackOffsetY;
        _imp->trackOffsets.leftX = serialization.trackOffsetLeftX;
        _imp->trackOffsets.leftY = serialization.trackOffsetLeftY;
        _imp->trackOffsets.rightX = serialization.trackOffsetRightX;
        _imp->trackOffsets.rightY = serialization.trackOffsetRightY;
        _imp->guiTrackOffsets = _imp->trackOffsets;
    } else {
        _imp->setTrackLink(&_imp->trackLink, BezierCPTrackLinkConstPtr());
        _imp->setTrackLink(&_imp->guiTrackLink, BezierCPTrackLinkConstPtr());
    }
}

void
RotoItem::toSerialization(Serialization::RotoItemSerialization* serialization) const
{
    RotoLayerPtr parent;
    {
        QMutexLocker l(&itemMutex);
        serialization->activated = _imp->globallyActivated;
        serialization->name = _imp->scriptName;
        serialization->label = _imp->label;
        serialization->locked = _imp->locked;
        parent = _imp->parentLayer.lock();
    }

    if (parent) {
        serialization->parentLayerName = parent->getScriptName();
    } else {
        serialization->parentLayerName.clear();
    }
}

void
RotoItem::fromSerialization(const Serialization::RotoItemSerialization& serialization)
{
    restoreSavedState(serialization.name, serialization.label, serialization.activated, serialization.parentLayerName, serialization.locked);
}

void
RotoDrawableItem::toSerialization(Serialization::RotoDrawableItemSerialization* serialization) const
{
    serialization->knobs.clear();
    serializeKnobs(&serialization->knobs);
    {
        QMutexLocker l(&itemMutex);
        for (int i = 0; i < 4; ++i) {
            serialization->overlayColor[i] = _imp->overlayColor[i];
        }
    }
    RotoItem::toSerialization(serialization);
}

void
RotoDrawableItem::fromSerialization(const Serialization::RotoDrawableItemSerialization& serialization)
{
    RotoItem::fromSerialization(serialization);
    restoreSavedKnobs(serialization.knobs, serialization.overlayColor);
}

void
Bezier::toSerialization(Serialization::BezierSerialization* serialization) const
{
    {
        QMutexLocker l(&itemMutex);

        serialization->closed = _imp->guiFinished;
        serialization->isOpenBezier = _imp->guiIsOpenBezier;
        serialization->controlPoints.clear();
        serialization->featherPoints.clear();
        assert(_imp->guiFeatherPoints.size() == _imp->guiPoints.size() || !useFeatherPoints());

        bool useFeather = useFeatherPoints();
        BezierCPs::const_iterator featherIt = _imp->guiFeatherPoints.begin();
        for (BezierCPs::const_iterator it = _imp->guiPoints.begin(); it != _imp->guiPoints.end(); ++it) {
            serialization->controlPoints.push_back(Serialization::BezierCPSerialization());
            (*it)->toSerialization(&serialization->controlPoints.back());
            if (useFeather && (featherIt != _imp->guiFeatherPoints.end())) {
                serialization->featherPoints.push_back(Serialization::BezierCPSerialization());
                (*featherIt)->toSerialization(&serialization->featherPoints.back());
                ++featherIt;
            }
        }
    }

    RotoDrawableItem::toSerialization(serialization);
}

void
Bezier::fromSerialization(const Serialization::BezierSerialization& serialization)
{
    BezierPtr thisShared = std::dynamic_pointer_cast<Bezier>(shared_from_this());

    assert(thisShared);
    {
        QMutexLocker l(&itemMutex);
        _imp->guiIsOpenBezier = serialization.isOpenBezier;
        _imp->guiFinished = serialization.closed && !_imp->guiIsOpenBezier;

        bool useFeather = useFeatherPoints();
        std::list<Serialization::BezierCPSerialization>::const_iterator featherIt = serialization.featherPoints.begin();
        for (std::list<Serialization::BezierCPSerialization>::const_iterator it = serialization.controlPoints.begin(); it != serialization.controlPoints.end(); ++it) {
            BezierCPPtr controlPoint = std::make_shared<BezierCP>(thisShared);
            controlPoint->fromSerialization(*it);
            _imp->guiPoints.push_back(controlPoint);

            if (useFeather && (featherIt != serialization.featherPoints.end())) {
                BezierCPPtr featherPoint = std::make_shared<FeatherPoint>(thisShared);
                featherPoint->fromSerialization(*featherIt);
                _imp->guiFeatherPoints.push_back(featherPoint);
                ++featherIt;
            }
        }
        _imp->copyGuiListsToRenderLists();
        copyInternalPointsToGuiPoints();
    }
    invalidateContentHash();
    invalidatePolygonOrientation();
    RotoDrawableItem::fromSerialization(serialization);
}

void
RotoStrokeItem::toSerialization(Serialization::RotoStrokeItemSerialization* serialization) const
{
    RotoDrawableItem::toSerialization(serialization);

    QMutexLocker k(&itemMutex);
    serialization->brushType = (int)_imp->type;
    serialization->strokes.clear();
    for (std::vector<RotoStrokeItemPrivate::StrokeCurves>::const_iterator it = _imp->strokes.begin(); it != _imp->strokes.end(); ++it) {
        serialization->strokes.push_back(Serialization::RotoStrokeCurvesSerialization());
        Serialization::RotoStrokeCurvesSerialization& curves = serialization->strokes.back();
        it->xCurve->toSerialization(&curves.xCurve);
        it->yCurve->toSerialization(&curves.yCurve);
        it->pressureCurve->toSerialization(&curves.pressureCurve);
    }
}

void
RotoStrokeItem::fromSerialization(const Serialization::RotoStrokeItemSerialization& serialization)
{
    {
        QMutexLocker k(&itemMutex);
        _imp->type = (RotoStrokeType)serialization.brushType;

        for (std::list<Serialization::RotoStrokeCurvesSerialization>::const_iterator it = serialization.strokes.begin(); it != serialization.strokes.end(); ++it) {
            Curve xCurve, yCurve, pressureCurve;
            xCurve.fromSerialization(it->xCurve);
            yCurve.fromSerialization(it->yCurve);
            pressureCurve.fromSerialization(it->pressureCurve);

            RotoStrokeItemPrivate::StrokeCurves strokeCurves;
            strokeCurves.xCurve = std::make_shared<Curve>();
            strokeCurves.yCurve = std::make_shared<Curve>();
            strokeCurves.pressureCurve = std::make_shared<Curve>();
            strokeCurves.xCurve->clone(xCurve);
            strokeCurves.yCurve->clone(yCurve);
            strokeCurves.pressureCurve->clone(pressureCurve);
            _imp->strokes.push_back(strokeCurves);
        }
    }

    // Finishing a stroke centres its transform on the points at the current frame. The knobs are
    // restored after it, so a loaded stroke keeps the centre it was saved with. A centre left out
    // of the file was at its default.
    setStrokeFinished();
    if (KnobDoublePtr center = getCenterKnob()) {
        KnobI* knob = center.get();
        KnobSignalSlotHandlerPtr handler = knob->getSignalSlotHandler();
        if (handler) {
            handler->blockSignals(true);
        }
        for (int i = 0; i < knob->getDimension(); ++i) {
            knob->resetToDefaultValue(i);
        }
        if (handler) {
            handler->blockSignals(false);
        }
    }
    RotoDrawableItem::fromSerialization(serialization);
}

void
RotoLayer::toSerialization(Serialization::RotoLayerSerialization* serialization) const
{
    RotoItems items;
    {
        QMutexLocker l(&itemMutex);
        items = _imp->items;
    }

    serialization->knobs.clear();
    // Most layers keep the identity, which a default knob restores without being written.
    for (const KnobIPtr& knob : _imp->knobs) {
        if (!knob->hasModifications()) {
            continue;
        }
        serialization->knobs.push_back(Serialization::KnobSerialization());
        knob->toSerialization(&serialization->knobs.back());
    }
    for (const KnobIPtr& knob : _imp->hostKnobs) {
        serialization->knobs.push_back(Serialization::KnobSerialization());
        knob->toSerialization(&serialization->knobs.back());
    }

    serialization->children.clear();
    for (RotoItems::const_iterator it = items.begin(); it != items.end(); ++it) {
        BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(*it);
        RotoStrokeItemPtr isStroke = std::dynamic_pointer_cast<RotoStrokeItem>(*it);
        RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(*it);
        if (isBezier && !isStroke) {
            serialization->children.push_back(Serialization::RotoLayerChildSerialization());
            serialization->children.back().type = Serialization::eRotoLayerChildTypeBezier;
            isBezier->toSerialization(&serialization->children.back().bezier);
        } else if (isStroke) {
            serialization->children.push_back(Serialization::RotoLayerChildSerialization());
            serialization->children.back().type = Serialization::eRotoLayerChildTypeStroke;
            isStroke->toSerialization(&serialization->children.back().stroke);
        } else if (isLayer) {
            serialization->children.push_back(Serialization::RotoLayerChildSerialization());
            serialization->children.back().type = Serialization::eRotoLayerChildTypeLayer;
            isLayer->toSerialization(&serialization->children.back().layer);
        }
    }

    RotoItem::toSerialization(serialization);
}

void
RotoLayer::fromSerialization(const Serialization::RotoLayerSerialization& serialization)
{
    RotoLayerPtr thisLayer = std::dynamic_pointer_cast<RotoLayer>(shared_from_this());

    assert(thisLayer);
    RotoItem::fromSerialization(serialization);
    for (const Serialization::KnobSerialization& saved : serialization.knobs) {
        KnobIPtr knob;
        for (const KnobIPtr& transformKnob : _imp->knobs) {
            if (transformKnob->getName() == saved.name) {
                knob = transformKnob;
                break;
            }
        }
        if (!knob) {
            knob = getHostKnobByName(NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(saved.name));
        }
        if (!knob) {
            continue;
        }
        KnobIPtr savedKnob = createDetachedKnobFromSerialization(completeKnobSerializationForKnob(*knob, saved));
        if (!savedKnob) {
            continue;
        }
        KnobSignalSlotHandlerPtr handler = knob->getSignalSlotHandler();
        if (handler) {
            handler->blockSignals(true);
        }
        knob->clone(savedKnob.get());
        if (handler) {
            handler->blockSignals(false);
        }
    }
    for (std::list<Serialization::RotoLayerChildSerialization>::const_iterator it = serialization.children.begin(); it != serialization.children.end(); ++it) {
        switch (it->type) {
        case Serialization::eRotoLayerChildTypeBezier: {
            BezierPtr bezier(new Bezier(getContext(), kRotoBezierBaseName, RotoLayerPtr(), false));
            getContext()->onItemCreated(bezier, false);
            bezier->fromSerialization(it->bezier);
            if (!bezier->getParentLayer()) {
                bezier->setParentLayer(thisLayer);
            }
            {
                QMutexLocker l(&itemMutex);
                _imp->appendItem(bezier);
            }
            getContext()->onLayerItemAdded(this, bezier);
            break;
        }
        case Serialization::eRotoLayerChildTypeStroke: {
            RotoStrokeItemPtr stroke(new RotoStrokeItem((RotoStrokeType)it->stroke.brushType, getContext(), kRotoPaintBrushBaseName, RotoLayerPtr()));
            getContext()->onItemCreated(stroke, false);
            stroke->fromSerialization(it->stroke);
            if (!stroke->getParentLayer()) {
                stroke->setParentLayer(thisLayer);
            }
            {
                QMutexLocker l(&itemMutex);
                _imp->appendItem(stroke);
            }
            getContext()->onLayerItemAdded(this, stroke);
            break;
        }
        case Serialization::eRotoLayerChildTypeLayer: {
            RotoLayerPtr layer(new RotoLayer(getContext(), kRotoLayerBaseName, thisLayer));
            getContext()->onLayerCreated(layer);
            {
                QMutexLocker l(&itemMutex);
                _imp->appendItem(layer);
            }
            getContext()->onLayerItemAdded(this, layer);
            getContext()->addLayer(layer);
            layer->fromSerialization(it->layer);
            if (!layer->getParentLayer()) {
                layer->setParentLayer(thisLayer);
            }
            break;
        }
        }
        // The RotoPaint tree nodes take their script names from the context age, so each
        // item needs its own.
        getContext()->incrementAge();
    }
}

void
RotoCurveContext::toSerialization(Serialization::RotoContextSerialization* serialization) const
{
    QMutexLocker l(&_imp->rotoContextMutex);

    serialization->autoKeying = _imp->autoKeying;
    serialization->featherLink = _imp->featherLink;
    serialization->rippleEdit = _imp->rippleEdit;
    serialization->rippleEditMode = (int)_imp->rippleEditMode.load();
    {
        std::lock_guard<std::mutex> range(_imp->rippleRangeMutex);
        serialization->rippleEditRangeFirst = _imp->rippleEditRangeFirst;
        serialization->rippleEditRangeLast = _imp->rippleEditRangeLast;
    }

    assert(!_imp->layers.empty());
    if (!_imp->layers.empty()) {
        _imp->layers.front()->toSerialization(&serialization->baseLayer);
    }

    serialization->selectedItems.clear();
    for (std::list<RotoItemPtr>::const_iterator it = _imp->selectedItems.begin(); it != _imp->selectedItems.end(); ++it) {
        serialization->selectedItems.push_back((*it)->getScriptName());
    }
}

void
RotoCurveContext::fromSerialization(const Serialization::RotoContextSerialization& serialization)
{
    assert(QThread::currentThread() == qApp->thread());

    _imp->isCurrentlyLoading = true;
    _imp->autoKeying = serialization.autoKeying;
    _imp->featherLink = serialization.featherLink;
    _imp->rippleEdit = serialization.rippleEdit;
    _imp->rippleEditMode = (serialization.rippleEditMode >= eRippleEditModeAll && serialization.rippleEditMode <= eRippleEditModeRange)
        ? (RippleEditModeEnum)serialization.rippleEditMode
        : eRippleEditModeAll;
    {
        std::lock_guard<std::mutex> range(_imp->rippleRangeMutex);
        _imp->rippleEditRangeFirst = serialization.rippleEditRangeFirst;
        _imp->rippleEditRangeLast = serialization.rippleEditRangeLast;
    }

    // Which of these knobs are on follows from the selection restored below, not from what the
    // node's knobs loaded.
    for (std::list<KnobIWPtr>::iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        it->lock()->setAllDimensionsEnabled(false);
    }

    assert(_imp->layers.size() == 1);

    RotoLayerPtr baseLayer = _imp->layers.front();

    baseLayer->fromSerialization(serialization.baseLayer);

    restoreSavedSelection(serialization.selectedItems);
    _imp->isCurrentlyLoading = false;
    onStructureChanged();
}

NATRON_NAMESPACE_EXIT
