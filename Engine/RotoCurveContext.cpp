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

#include "RotoCurveContext.h"

#include <algorithm> // min, max
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <sstream> // stringstream
#include <stdexcept>

#include <QCoreApplication>
#include <QDebug>
#include <QThread>

#include "Engine/RotoContextPrivate.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/GraphEditRecorder.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/OverlayDrawProbe.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/RotoWorkCounters.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/Transform.h"
#include "Engine/UndoRecorder.h"
#include "Engine/VectorFollowBake.h"
#include "Engine/VectorSampler.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

#include "Serialization/RotoSerialization.h"
#include "Serialization/Yaml/RotoYaml.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

bool
itemHasTrackLinks(const RotoItemPtr& item)
{
    BezierPtr curve = std::dynamic_pointer_cast<Bezier>(item);
    if (curve) {
        return curve->hasTrackLinks();
    }
    RotoLayerPtr layer = std::dynamic_pointer_cast<RotoLayer>(item);
    if (layer) {
        const RotoItems& items = layer->getItems();
        for (RotoItems::const_iterator it = items.begin(); it != items.end(); ++it) {
            if (itemHasTrackLinks(*it)) {
                return true;
            }
        }
    }

    return false;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

RotoCurveContext::RotoCurveContext(const NodePtr& node,
                                   bool isPaintNode)
    : _imp(new RotoContextPrivate(node, isPaintNode))
{
    QObject::connect(_imp->lifeTime.lock()->getSignalSlotHandler().get(), SIGNAL(valueChanged(ViewSpec, int, int)), this, SLOT(onLifeTimeKnobValueChanged(ViewSpec, int, int)));
}

// make_shared enabler (because make_shared needs access to the protected constructor)
// see https://stackoverflow.com/a/20961251/2607517
struct RotoCurveContext::MakeSharedEnabler : public RotoCurveContext {
    MakeSharedEnabler(const NodePtr& node)
        : RotoCurveContext(node, false)
    {
    }
};

RotoCurveContextPtr
RotoCurveContext::create(const NodePtr& node)
{
    return std::make_shared<RotoCurveContext::MakeSharedEnabler>(node);
}

RotoCurveContext::~RotoCurveContext()
{
}

void
RotoCurveContext::onItemCreated(const RotoDrawableItemPtr& item,
                                bool /*connectNodes*/)
{
    NodePtr node = getNode();
    EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();

    if (effect) {
        effect->onCurveItemCreated(item);
    }
    item->observeKnobChanges();
}

void
RotoCurveContext::onLayerCreated(const RotoLayerPtr& layer)
{
    NodePtr node = getNode();
    EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();

    if (effect) {
        effect->onCurveLayerCreated(layer);
    }
}

void
RotoCurveContext::notifyItemsAboutToChange(const std::list<RotoItemPtr>& items)
{
    NodePtr node = getNode();
    EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();

    if (effect) {
        effect->onCurveItemsAboutToChange(items);
    }
}

void
RotoCurveContext::addHostItemKnob(const KnobIPtr& knob)
{
    if (knob) {
        _imp->knobs.push_back(knob);
    }
}

RotoLayerPtr
RotoCurveContext::makeLayerCopy(const RotoLayerPtr& source)
{
    // clone() needs the layer owned by a shared_ptr, so it runs after construction.
    RotoLayerPtr copy(new RotoLayer(shared_from_this(), source->getScriptName(), RotoLayerPtr()));
    onLayerCreated(copy);
    copy->clone(source.get());

    return copy;
}

RotoDrawableItemPtr
RotoCurveContext::makeDrawableCopy(const RotoDrawableItemPtr& source,
                                   const std::string& name)
{
    RotoCurveContextPtr this_shared = shared_from_this();
    RotoDrawableItemPtr copy;
    BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(source);
    RotoStrokeItemPtr isStroke = std::dynamic_pointer_cast<RotoStrokeItem>(source);

    if (isBezier) {
        // Built with no parent layer: the copy is not in the source's layer, and wiring its
        // render nodes looks it up among that layer's items.
        copy.reset(new Bezier(this_shared, name, RotoLayerPtr(), false));
        onItemCreated(copy, true);
    } else if (isStroke) {
        copy.reset(new RotoStrokeItem(isStroke->getBrushType(), this_shared, name, RotoLayerPtr()));
        onItemCreated(copy, true);
        if (isStroke->getParentLayer()) {
            isStroke->getParentLayer()->insertItem(copy, 0);
        }
    } else {
        return copy;
    }
    copy->clone(source.get());
    if (isBezier) {
        // clone() takes the source's parent layer, which does not hold the copy.
        copy->setParentLayer(RotoLayerPtr());
    }
    // clone() overwrites the script name.
    copy->setScriptName(name);
    copy->setLabel(name);

    return copy;
}

void
RotoCurveContext::onStructureChanged()
{
}

void
RotoCurveContext::onStructureChangedLocally(const std::list<RotoDrawableItemPtr>& /*relinked*/)
{
    onStructureChanged();
}

void
RotoCurveContext::beginTreeRefreshScope()
{
    assert(QThread::currentThread() == qApp->thread());
    ++_imp->treeRefreshScopeDepth;
}

void
RotoCurveContext::endTreeRefreshScope()
{
    assert(QThread::currentThread() == qApp->thread());
    assert(_imp->treeRefreshScopeDepth > 0);
    if (--_imp->treeRefreshScopeDepth > 0) {
        return;
    }
    const bool itemsChanged = _imp->itemsChangedPending;
    _imp->itemsChangedPending = false;
    if (_imp->treeRefreshPending) {
        const bool full = _imp->treeRefreshPendingFull;
        std::list<RotoDrawableItemPtr> relinked;
        relinked.swap(_imp->treeRefreshRelinked);
        _imp->treeRefreshPending = false;
        _imp->treeRefreshPendingFull = false;
        if (full) {
            onStructureChanged();
        } else {
            onStructureChangedLocally(relinked);
        }
    }
    if (itemsChanged) {
        onItemsChanged();
    }
}

bool
RotoCurveContext::deferTreeRefresh(const std::list<RotoDrawableItemPtr>* relinked)
{
    // The scope belongs to the main thread; a refresh from another thread is not part of it.
    if ((_imp->treeRefreshScopeDepth == 0) || (QThread::currentThread() != qApp->thread())) {
        return false;
    }
    _imp->treeRefreshPending = true;
    if (!relinked) {
        _imp->treeRefreshPendingFull = true;
        _imp->treeRefreshRelinked.clear();
    } else if (!_imp->treeRefreshPendingFull) {
        // Every drawable whose neighbour changed was listed by the change that moved it.
        _imp->treeRefreshRelinked.insert(_imp->treeRefreshRelinked.end(), relinked->begin(), relinked->end());
    }

    return true;
}

RotoTreeRefreshScope::RotoTreeRefreshScope(const RotoCurveContextPtr& context)
    : _context(context)
{
    if (_context) {
        _context->beginTreeRefreshScope();
    }
}

RotoTreeRefreshScope::~RotoTreeRefreshScope()
{
    if (!_context) {
        return;
    }
    try {
        _context->endTreeRefreshScope();
    } catch (const std::exception& e) {
        qDebug() << "Roto render tree refresh failed:" << e.what();
    } catch (...) {
        qDebug() << "Roto render tree refresh failed";
    }
}

bool
RotoCurveContext::isRotoPaint() const
{
    return _imp->isPaintNode;
}

/// Must be done here because at the time of the constructor, the shared_ptr doesn't exist yet but
/// addLayer() needs it to get a shared ptr to this
void
RotoCurveContext::createBaseLayer()
{
    // Selecting the base layer, even briefly, would show its transform on the node's knobs
    // before they load, and a knob left at its default is not saved.
    addLayerInternal(false, false);
    refreshProxyKnobStates();
}

RotoLayerPtr
RotoCurveContext::getOrCreateBaseLayer()
{
    QMutexLocker k(&_imp->rotoContextMutex);

    if (_imp->layers.empty()) {
        k.unlock();
        addLayer();
        k.relock();
    }
    assert(!_imp->layers.empty());

    return _imp->layers.front();
}

RotoLayerPtr
RotoCurveContext::addLayerInternal(bool declarePython,
                                   bool selectLayer)
{
    RotoCurveContextPtr this_shared = shared_from_this();

    assert(this_shared);

    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());
    RotoLayerPtr item;
    std::string name = generateUniqueName(kRotoLayerBaseName);
    int indexInLayer = -1;
    {
        RotoLayerPtr deepestLayer;
        RotoLayerPtr parentLayer;
        {
            QMutexLocker l(&_imp->rotoContextMutex);
            deepestLayer = _imp->findDeepestSelectedLayer();

            if (!deepestLayer) {
                /// find out if there's a base layer, if so add to the base layer,
                /// otherwise create the base layer
                for (std::list<RotoLayerPtr>::iterator it = _imp->layers.begin(); it != _imp->layers.end(); ++it) {
                    int hierarchy = (*it)->getHierarchyLevel();
                    if (hierarchy == 0) {
                        parentLayer = *it;
                        break;
                    }
                }
            } else {
                parentLayer = deepestLayer;
            }
        }

        item.reset(new RotoLayer(this_shared, name, RotoLayerPtr()));
        if (parentLayer) {
            onLayerCreated(item);
            parentLayer->addItem(item, declarePython);
            indexInLayer = parentLayer->getItems().size() - 1;
        }

        QMutexLocker l(&_imp->rotoContextMutex);

        addToLayersLocked(item);

        _imp->lastInsertedItem = item;
    }
    Q_EMIT itemInserted(indexInLayer, RotoItem::eSelectionReasonOther);

    if (selectLayer) {
        clearSelection(RotoItem::eSelectionReasonOther);
        select(item, RotoItem::eSelectionReasonOther);
    }

    return item;
} // RotoCurveContext::addLayerInternal

RotoLayerPtr
RotoCurveContext::addLayer()
{
    return addLayerInternal(true, true);
} // addLayer

void
RotoCurveContext::addLayer(const RotoLayerPtr& layer)
{
    // getBaseLayer() reads the list from render and bake threads.
    QMutexLocker l(&_imp->rotoContextMutex);

    addToLayersLocked(layer);
}

void
RotoCurveContext::addToLayersLocked(const RotoLayerPtr& layer)
{
    if (!_imp->layerSet.insert(layer.get()).second) {
        return;
    }
    _imp->layers.push_back(layer);
    if (_imp->layers.size() == 1) {
        std::lock_guard<std::mutex> order(_imp->renderOrderMutex);
        _imp->renderOrderBase = layer;
    }
    RotoItem::advanceStructureGeneration();
    indexItemNamesLocked(layer.get());
}

RotoItemPtr
RotoCurveContext::getLastInsertedItem() const
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    return _imp->lastInsertedItem;
}

#ifdef NATRON_ROTO_INVERTIBLE
KnobBoolPtr
RotoCurveContext::getInvertedKnob() const
{
    return _imp->inverted.lock();
}

#endif

KnobColorPtr
RotoCurveContext::getColorKnob() const
{
    return _imp->colorKnob.lock();
}

void
RotoCurveContext::setAutoKeyingEnabled(bool enabled)
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    QMutexLocker l(&_imp->rotoContextMutex);
    _imp->autoKeying = enabled;
}

bool
RotoCurveContext::isAutoKeyingEnabled() const
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    QMutexLocker l(&_imp->rotoContextMutex);

    return _imp->autoKeying;
}

void
RotoCurveContext::setFeatherLinkEnabled(bool enabled)
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    QMutexLocker l(&_imp->rotoContextMutex);
    _imp->featherLink = enabled;
}

bool
RotoCurveContext::isFeatherLinkEnabled() const
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    QMutexLocker l(&_imp->rotoContextMutex);

    return _imp->featherLink;
}

void
RotoCurveContext::setRippleEditEnabled(bool enabled)
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    {
        QMutexLocker l(&_imp->rotoContextMutex);
        _imp->rippleEdit = enabled;
    }
    if (_imp->trackLinkWarningPosted) {
        updateTrackLinks(false);
    }
}

bool
RotoCurveContext::isRippleEditEnabled() const
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    QMutexLocker l(&_imp->rotoContextMutex);

    return _imp->rippleEdit;
}

void
RotoCurveContext::setRippleEditMode(RippleEditModeEnum mode)
{
    {
        QMutexLocker l(&_imp->rotoContextMutex);
        _imp->rippleEditMode = mode;
    }
    if (_imp->trackLinkWarningPosted) {
        updateTrackLinks(false);
    }
}

RippleEditModeEnum
RotoCurveContext::getRippleEditMode() const
{
    QMutexLocker l(&_imp->rotoContextMutex);

    return _imp->rippleEditMode;
}

void
RotoCurveContext::setRippleEditRange(double first,
                                     double last)
{
    QMutexLocker l(&_imp->rotoContextMutex);
    _imp->rippleEditRangeFirst = first;
    _imp->rippleEditRangeLast = last;
}

RippleEditKeys
RotoCurveContext::getRippleEditKeys() const
{
    QMutexLocker l(&_imp->rotoContextMutex);
    RippleEditKeys keys;
    keys.enabled = _imp->rippleEdit;
    keys.mode = _imp->rippleEditMode;
    keys.rangeFirst = _imp->rippleEditRangeFirst;
    keys.rangeLast = _imp->rippleEditRangeLast;

    return keys;
}

NodePtr
RotoCurveContext::getNode() const
{
    return _imp->node.lock();
}

int
RotoCurveContext::getTimelineCurrentTime() const
{
    const NodePtr node = getNode();
    // The viewer draws and edits an overlay held downstream at the held frame, which it sets as
    // the node's action time around those calls; the timeline's frame is another one.
    const EffectInstancePtr effect = node->getEffectInstance();
    double actionTime = 0.;
    if (effect && effect->getActionScopeTime(&actionTime)) {
        return (int)std::floor(actionTime + 0.5);
    }

    return node->getApp()->getTimeLine()->currentFrame();
}

std::string
RotoCurveContext::generateUniqueName(const std::string& baseName)
{
    int no = 1;
    {
        QMutexLocker l(&_imp->rotoContextMutex);
        std::unordered_map<std::string, int>::const_iterator hint = _imp->uniqueNameHints.find(baseName);
        if (hint != _imp->uniqueNameHints.end()) {
            no = hint->second;
        }
    }
    std::string name;

    for (;;) {
        std::stringstream ss;
        ss << baseName;
        ss << no;
        name = ss.str();
        if (!getItemByName(name)) {
            break;
        }
        ++no;
    }

    // The name is not taken until an item gets it, so the hint stays on it.
    QMutexLocker l(&_imp->rotoContextMutex);
    _imp->uniqueNameHints[baseName] = no;

    return name;
}

BezierPtr
RotoCurveContext::makeBezier(double x,
                             double y,
                             const std::string& baseName,
                             double time,
                             bool isOpenBezier)
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());
    RotoLayerPtr parentLayer;
    RotoCurveContextPtr this_shared = shared_from_this();
    assert(this_shared);
    std::string name = generateUniqueName(baseName);

    {
        QMutexLocker l(&_imp->rotoContextMutex);
        RotoLayerPtr deepestLayer = _imp->findDeepestSelectedLayer();

        if (!deepestLayer) {
            /// if there is no base layer, create one
            if (_imp->layers.empty()) {
                l.unlock();
                addLayer();
                l.relock();
            }
            parentLayer = _imp->layers.front();
        } else {
            parentLayer = deepestLayer;
        }
    }
    assert(parentLayer);
    BezierPtr curve(new Bezier(this_shared, name, RotoLayerPtr(), isOpenBezier));
    onItemCreated(curve, true);

    int indexInLayer = -1;
    if (parentLayer) {
        indexInLayer = 0;
        parentLayer->insertItem(curve, 0);
    }
    _imp->lastInsertedItem = curve;

    Q_EMIT itemInserted(indexInLayer, RotoItem::eSelectionReasonOther);

    clearSelection(RotoItem::eSelectionReasonOther);
    select(curve, RotoItem::eSelectionReasonOther);

    if (isAutoKeyingEnabled()) {
        curve->setKeyframe(getTimelineCurrentTime());
    }
    curve->addControlPoint(x, y, time);

    return curve;
} // makeBezier

BezierPtr
RotoCurveContext::makeEllipse(double x,
                              double y,
                              double diameter,
                              bool fromCenter,
                              double time)
{
    double half = diameter / 2.;
    // The positions are not read back from the points: during a render the points are written to
    // the GUI curves only, and the internal ones still read 0.
    const double topX = x;
    const double topY = fromCenter ? y - half : y;
    const double rightX = fromCenter ? x + half : x + diameter;
    const double rightY = fromCenter ? y : y - diameter;
    const double btmX = x;
    const double btmY = fromCenter ? y + half : y - diameter;
    const double leftX = fromCenter ? x - half : x - diameter;
    const double leftY = fromCenter ? y : y - diameter;
    BezierPtr curve = makeBezier(topX, topY, kRotoEllipseBaseName, time, false);

    curve->addControlPoint(rightX, rightY, time);
    curve->addControlPoint(btmX, btmY, time);
    curve->addControlPoint(leftX, leftY, time);

    curve->setLeftBezierPoint(0, time, (leftX + topX) / 2., topY);
    curve->setRightBezierPoint(0, time, (rightX + topX) / 2., topY);

    curve->setLeftBezierPoint(1, time, rightX, (rightY + topY) / 2.);
    curve->setRightBezierPoint(1, time, rightX, (rightY + btmY) / 2.);

    curve->setLeftBezierPoint(2, time, (rightX + btmX) / 2., btmY);
    curve->setRightBezierPoint(2, time, (leftX + btmX) / 2., btmY);

    curve->setLeftBezierPoint(3, time, leftX, (btmY + leftY) / 2.);
    curve->setRightBezierPoint(3, time, leftX, (topY + leftY) / 2.);
    curve->setCurveFinished(true);

    return curve;
}

BezierPtr
RotoCurveContext::makeSquare(double x,
                             double y,
                             double initialSize,
                             double time)
{
    BezierPtr curve = makeBezier(x, y, kRotoRectangleBaseName, time, false);

    curve->addControlPoint(x + initialSize, y, time);
    curve->addControlPoint(x + initialSize, y - initialSize, time);
    curve->addControlPoint(x, y - initialSize, time);
    curve->setCurveFinished(true);

    return curve;
}

void
RotoCurveContext::removeItemRecursively(const RotoItemPtr& item,
                                        RotoItem::SelectionReasonEnum reason)
{
    RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(item);
    RotoItemPtr foundSelected;

    {
        QMutexLocker l(&_imp->rotoContextMutex);
        if (_imp->selectedPositions.find(item.get()) != _imp->selectedPositions.end()) {
            foundSelected = item;
        }
    }

    if (foundSelected) {
        deselectInternal(foundSelected);
        refreshSelectionKnobs();
    }

    if (isLayer) {
        const RotoItems& items = isLayer->getItems();
        for (RotoItems::const_iterator it = items.begin(); it != items.end(); ++it) {
            removeItemRecursively(*it, reason);
        }
        QMutexLocker l(&_imp->rotoContextMutex);

        for (std::list<RotoLayerPtr>::iterator it = _imp->layers.begin(); it != _imp->layers.end(); ++it) {
            if (*it == isLayer) {
                _imp->layers.erase(it);
                _imp->layerSet.erase(isLayer.get());
                {
                    std::lock_guard<std::mutex> order(_imp->renderOrderMutex);
                    _imp->renderOrderBase = _imp->layers.empty() ? RotoLayerPtr() : _imp->layers.front();
                }
                RotoItem::advanceStructureGeneration();
                RotoLayerPtr holder = isLayer->getParentLayer();
                if (!holder || (_imp->indexedItemNames.find(holder.get()) == _imp->indexedItemNames.end())) {
                    unindexItemNamesLocked(isLayer.get());
                }
                break;
            }
        }
    }
    onItemRemoved(item);
    Q_EMIT itemRemoved(item, (int)reason);
}

bool
RotoCurveContext::deselectRecursively(const RotoItemPtr& item)
{
    bool changed = deselectInternal(item);
    RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(item);

    if (isLayer) {
        const RotoItems& children = isLayer->getItems();
        for (RotoItems::const_iterator it = children.begin(); it != children.end(); ++it) {
            changed |= deselectRecursively(*it);
        }
    }

    return changed;
}

void
RotoCurveContext::removeItem(const RotoItemPtr& item,
                             RotoItem::SelectionReasonEnum reason)
{
    removeItems(std::list<RotoItemPtr>(1, item), reason);
}

void
RotoCurveContext::removeItems(const std::list<RotoItemPtr>& items,
                              RotoItem::SelectionReasonEnum reason)
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    if (items.empty()) {
        return;
    }
    {
        RotoTreeRefreshScope scope(shared_from_this());
        for (std::list<RotoItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
            RotoLayerPtr layer = (*it)->getParentLayer();
            if (layer) {
                layer->removeItem(*it);
            }
        }
    }

    // The selection knobs are refreshed before itemRemoved() is emitted, as for one item.
    bool deselected = false;
    for (std::list<RotoItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
        deselected |= deselectRecursively(*it);
    }
    if (deselected) {
        refreshSelectionKnobs();
    }
    for (std::list<RotoItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
        removeItemRecursively(*it, reason);
    }
    if (!_imp->trackLinkConnections.empty() || _imp->trackLinkWarningPosted) {
        refreshTrackLinkListeners();
    }
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onRotoChanged(getNode());
    }

    Q_EMIT selectionChanged((int)reason);
}

void
RotoCurveContext::addItem(const RotoLayerPtr& layer,
                          int indexInLayer,
                          const RotoItemPtr& item,
                          RotoItem::SelectionReasonEnum reason)
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());
    {
        if (layer) {
            layer->insertItem(item, indexInLayer);
        }

        QMutexLocker l(&_imp->rotoContextMutex);
        RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(item);
        if (isLayer) {
            addToLayersLocked(isLayer);
        }
        _imp->lastInsertedItem = item;
    }
    if (itemHasTrackLinks(item)) {
        refreshTrackLinkListeners();
    }
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onRotoChanged(getNode());
    }
    Q_EMIT itemInserted(indexInLayer, reason);
}

const std::list<RotoLayerPtr>&
RotoCurveContext::getLayers() const
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    return _imp->layers;
}

RotoLayerPtr
RotoCurveContext::getBaseLayer() const
{
    QMutexLocker l(&_imp->rotoContextMutex);

    return _imp->layers.empty() ? RotoLayerPtr() : _imp->layers.front();
}

BezierPtr
RotoCurveContext::isNearbyBezier(double x,
                                 double y,
                                 double acceptance,
                                 int* index,
                                 double* t,
                                 bool* feather,
                                 const std::function<bool(const BezierPtr&)>& accept,
                                 OverlayHitLookups* lookups) const
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    QMutexLocker l(&_imp->rotoContextMutex);
    std::list<std::pair<BezierPtr, std::pair<int, double>>> nearbyBeziers;
    for (std::list<RotoLayerPtr>::const_iterator it = _imp->layers.begin(); it != _imp->layers.end(); ++it) {
        const RotoItems& items = (*it)->getItems();
        for (RotoItems::const_iterator it2 = items.begin(); it2 != items.end(); ++it2) {
            BezierPtr b = std::dynamic_pointer_cast<Bezier>(*it2);
            if (b && !b->isLockedRecursive() && (!accept || accept(b))) {
                double param;
                int i = b->isPointOnCurve(x, y, acceptance, &param, feather, lookups);
                if (i != -1) {
                    nearbyBeziers.push_back(std::make_pair(b, std::make_pair(i, param)));
                }
            }
        }
    }

    std::list<std::pair<BezierPtr, std::pair<int, double>>>::iterator firstNotSelected = nearbyBeziers.end();
    for (std::list<std::pair<BezierPtr, std::pair<int, double>>>::iterator it = nearbyBeziers.begin(); it != nearbyBeziers.end(); ++it) {
        bool foundSelected = false;
        for (std::list<RotoItemPtr>::iterator it2 = _imp->selectedItems.begin(); it2 != _imp->selectedItems.end(); ++it2) {
            if (it2->get() == it->first.get()) {
                foundSelected = true;
                break;
            }
        }
        if (foundSelected) {
            *index = it->second.first;
            *t = it->second.second;

            return it->first;
        } else if (firstNotSelected == nearbyBeziers.end()) {
            firstNotSelected = it;
        }
    }
    if (firstNotSelected != nearbyBeziers.end()) {
        *index = firstNotSelected->second.first;
        *t = firstNotSelected->second.second;

        return firstNotSelected->first;
    }

    return BezierPtr();
}

void
RotoCurveContext::onLifeTimeKnobValueChanged(ViewSpec view,
                                             int /*dim*/,
                                             int reason)
{
    if ((ValueChangedReasonEnum)reason != eValueChangedReasonUserEdited) {
        return;
    }
    int lifetime_i = _imp->lifeTime.lock()->getValue();
    _imp->activated.lock()->setSecret(lifetime_i != 4);
    KnobIntPtr frame = _imp->lifeTimeFrame.lock();
    frame->setSecret(lifetime_i == 4 || lifetime_i == 0);
    if (lifetime_i != 4) {
        frame->setValue(getTimelineCurrentTime(), view);
    }
}

void
RotoCurveContext::onAutoKeyingChanged(bool enabled)
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());
    QMutexLocker l(&_imp->rotoContextMutex);
    _imp->autoKeying = enabled;
}

void
RotoCurveContext::onFeatherLinkChanged(bool enabled)
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());
    QMutexLocker l(&_imp->rotoContextMutex);
    _imp->featherLink = enabled;
}

void
RotoCurveContext::onRippleEditChanged(bool enabled)
{
    /// MT-safe: only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());
    QMutexLocker l(&_imp->rotoContextMutex);
    _imp->rippleEdit = enabled;
}

void
RotoCurveContext::getGlobalMotionBlurSettings(const double time,
                                              double* startTime,
                                              double* endTime,
                                              double* timeStep) const
{
    *startTime = time, *timeStep = 1., *endTime = time;
#ifdef NATRON_ROTO_ENABLE_MOTION_BLUR

    double motionBlurAmnt = _imp->globalMotionBlurKnob.lock()->getValueAtTime(time);
    if (motionBlurAmnt == 0) {
        return;
    }
    int nbSamples = std::floor(motionBlurAmnt * 10 + 0.5);
    double shutterInterval = _imp->globalMotionBlurKnob.lock()->getValueAtTime(time);
    if (shutterInterval == 0) {
        return;
    }
    int shutterType_i = _imp->globalMotionBlurKnob.lock()->getValueAtTime(time);
    if (nbSamples != 0) {
        *timeStep = shutterInterval / nbSamples;
    }
    if (shutterType_i == 0) { // centered
        *startTime = time - shutterInterval / 2.;
        *endTime = time + shutterInterval / 2.;
    } else if (shutterType_i == 1) { // start
        *startTime = time;
        *endTime = time + shutterInterval;
    } else if (shutterType_i == 2) { // end
        *startTime = time - shutterInterval;
        *endTime = time;
    } else if (shutterType_i == 3) { // custom
        *startTime = time + _imp->globalCustomOffsetKnob.lock()->getValueAtTime(time);
        *endTime = *startTime + shutterInterval;
    } else {
        assert(false);
    }

#endif
}

void
RotoCurveContext::createTransformKnobs(const KnobPagePtr& page)
{
    assert(_imp->transformKnobs.empty());
    _imp->createTransformKnobs(page);
}

RotoCurveContext::TransformKnobs
RotoCurveContext::getTransformKnobs() const
{
    TransformKnobs knobs;

    knobs.translate = _imp->translateKnob.lock();
    knobs.rotate = _imp->rotateKnob.lock();
    knobs.scale = _imp->scaleKnob.lock();
    knobs.scaleUniform = _imp->scaleUniformKnob.lock();
    knobs.skewX = _imp->skewXKnob.lock();
    knobs.skewY = _imp->skewYKnob.lock();
    knobs.skewOrder = _imp->skewOrderKnob.lock();
    knobs.center = _imp->centerKnob.lock();
    knobs.extraMatrix = _imp->extraMatrixKnob.lock();
    knobs.resetCenter = _imp->resetCenterKnob.lock();
    knobs.resetTransform = _imp->resetTransformKnob.lock();

    return knobs;
}

bool
RotoCurveContext::isTransformKnob(const KnobI* knob) const
{
    for (std::list<KnobIWPtr>::const_iterator it = _imp->transformKnobs.begin(); it != _imp->transformKnobs.end(); ++it) {
        if (it->lock().get() == knob) {
            return true;
        }
    }

    return false;
}

void
RotoCurveContext::setCenterKnob(const KnobDoublePtr& center,
                                double x,
                                double y)
{
    center->beginChanges();
    dynamic_cast<KnobI*>(center.get())->removeAnimation(ViewSpec::all(), 0);
    dynamic_cast<KnobI*>(center.get())->removeAnimation(ViewSpec::all(), 1);
    center->setValues(x, y, ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
    center->endChanges();
}

void
RotoCurveContext::resetTransformCenter()
{
    KnobDoublePtr center = _imp->centerKnob.lock();

    if (!center) {
        return;
    }
    const double time = getNode()->getApp()->getTimeLine()->currentFrame();
    double x, y;
    if (!getDefaultTransformCenter(time, &x, &y)) {
        RectD bbox;
        getItemsRegionOfDefinition(getSelectedItems(), time, ViewIdx(0), true, &bbox);
        x = (bbox.x1 + bbox.x2) / 2.;
        y = (bbox.y1 + bbox.y2) / 2.;
        // The bounding box is drawn through the layers; the centre is read in their frame.
        Transform::Matrix3x3 frame;
        if (getTransformKnobsFrameAtTime(time, &frame)) {
            Transform::Point3D p(x, y, 1.);
            p = Transform::matApply(Transform::matInverse(frame), p);
            if (p.z != 0.) {
                x = p.x / p.z;
                y = p.y / p.z;
            }
        }
    }
    setCenterKnob(center, x, y);
}

void
RotoCurveContext::resetTransformInternal(const KnobDoublePtr& translate,
                                         const KnobDoublePtr& scale,
                                         const KnobDoublePtr& center,
                                         const KnobDoublePtr& rotate,
                                         const KnobDoublePtr& skewX,
                                         const KnobDoublePtr& skewY,
                                         const KnobBoolPtr& scaleUniform,
                                         const KnobChoicePtr& skewOrder,
                                         const KnobDoublePtr& extraMatrix)
{
    std::list<KnobI*> knobs;

    knobs.push_back(translate.get());
    knobs.push_back(scale.get());
    knobs.push_back(center.get());
    knobs.push_back(rotate.get());
    knobs.push_back(skewX.get());
    knobs.push_back(skewY.get());
    knobs.push_back(scaleUniform.get());
    knobs.push_back(skewOrder.get());
    if (extraMatrix) {
        knobs.push_back(extraMatrix.get());
    }
    bool wasEnabled = translate->isEnabled(0);
    for (std::list<KnobI*>::iterator it = knobs.begin(); it != knobs.end(); ++it) {
        for (int i = 0; i < (*it)->getDimension(); ++i) {
            (*it)->resetToDefaultValue(i);
        }
        (*it)->setAllDimensionsEnabled(wasEnabled);
    }
}

void
RotoCurveContext::resetTransform()
{
    if (!_imp->translateKnob.lock()) {
        return;
    }
    resetTransformInternal(_imp->translateKnob.lock(), _imp->scaleKnob.lock(), _imp->centerKnob.lock(), _imp->rotateKnob.lock(),
                           _imp->skewXKnob.lock(), _imp->skewYKnob.lock(), _imp->scaleUniformKnob.lock(), _imp->skewOrderKnob.lock(),
                           _imp->extraMatrixKnob.lock());
}

bool
RotoCurveContext::onTransformButtonPressed(const KnobI* k)
{
    KnobButtonPtr resetCenter = _imp->resetCenterKnob.lock();
    KnobButtonPtr reset = _imp->resetTransformKnob.lock();

    if (resetCenter && (k == resetCenter.get())) {
        resetTransformCenter();

        return true;
    }
    if (reset && (k == reset.get())) {
        resetTransform();

        return true;
    }

    return false;
}

void
RotoCurveContext::composeItemTransform(const RotoDrawableItem& item,
                                       double time,
                                       const Transform::Matrix3x3& local,
                                       Transform::Matrix3x3* matrix) const
{
    Transform::Matrix3x3 parents;
    getParentLayersTransformAtTime(item, time, &parents);
    *matrix = Transform::matMul(parents, local);
}

bool
RotoCurveContext::getTransformKnobsFrameAtTime(double time,
                                               Transform::Matrix3x3* matrix) const
{
    *matrix = Transform::Matrix3x3();
    RotoItemPtr shown = _imp->mirroredLayer.lock();
    if (!shown) {
        shown = _imp->transformTiedItem.lock();
    }
    if (!shown) {
        return false;
    }
    getParentLayersTransformAtTime(*shown, time, matrix);

    return !matrix->isIdentity();
}

void
RotoCurveContext::getParentLayersTransformAtTime(const RotoItem& item,
                                                 double time,
                                                 Transform::Matrix3x3* matrix) const
{
    RotoLayerPtr parent = item.getParentLayer();
    if (parent) {
        parent->getTransformAtTime(time, matrix);
    } else {
        *matrix = Transform::Matrix3x3();
    }
}

RotoCurveContext::TransformTieSuspension::TransformTieSuspension(const RotoCurveContextPtr& context)
    : _context(context)
{
    if (context) {
        ++context->_imp->transformTiesSuspended;
        context->refreshTransformKnobTies();
    }
}

RotoCurveContext::TransformTieSuspension::~TransformTieSuspension()
{
    RotoCurveContextPtr context = _context.lock();

    if (context) {
        --context->_imp->transformTiesSuspended;
        context->refreshTransformKnobTies();
    }
}

RotoDrawableItemPtr
RotoCurveContext::getTransformTiedItem() const
{
    return _imp->transformTiedItem.lock();
}

void
RotoCurveContext::getItemsRegionOfDefinition(const std::list<RotoItemPtr>& items,
                                             double time,
                                             ViewIdx /*view*/,
                                             bool useGuiCurves,
                                             RectD* rod) const
{
    double startTime = time, mbFrameStep = 1., endTime = time;

#ifdef NATRON_ROTO_ENABLE_MOTION_BLUR
    int mbType_i = getMotionBlurTypeKnob()->getValue();
    bool applyGlobalMotionBlur = mbType_i == 1;
    if (applyGlobalMotionBlur) {
        getGlobalMotionBlurSettings(time, &startTime, &endTime, &mbFrameStep);
    }
#endif

    bool rodSet = false;
    NodePtr activeRotoPaintNode;
    RotoStrokeItemPtr activeStroke;
    bool isDrawing = false;
    getNode()->getApp()->getActiveRotoDrawingStroke(&activeRotoPaintNode, &activeStroke, &isDrawing);
    if (!isDrawing) {
        activeStroke.reset();
    }

    QMutexLocker l(&_imp->rotoContextMutex);
    for (double t = startTime; t <= endTime; t += mbFrameStep) {
        bool first = true;
        RectD bbox;
        for (std::list<RotoItemPtr>::const_iterator it2 = items.begin(); it2 != items.end(); ++it2) {
            Bezier* isBezier = dynamic_cast<Bezier*>(it2->get());
            RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>(it2->get());
            if (isBezier && !isStroke) {
                if (isBezier->isActivated(time) && (isBezier->getControlPointsCount(useGuiCurves) > 1)) {
                    RectD splineRoD = isBezier->getBoundingBox(t, useGuiCurves);
                    if (splineRoD.isNull()) {
                        continue;
                    }

                    if (first) {
                        first = false;
                        bbox = splineRoD;
                    } else {
                        bbox.merge(splineRoD);
                    }
                }
            } else if (isStroke) {
                RectD strokeRod;
                if (isStroke->isActivated(time)) {
                    if (isStroke == activeStroke.get()) {
                        strokeRod = isStroke->getMergeNode()->getPaintStrokeRoD_duringPainting();
                    } else {
                        strokeRod = isStroke->getBoundingBox(t, useGuiCurves);
                    }
                    if (first) {
                        first = false;
                        bbox = strokeRod;
                    } else {
                        bbox.merge(strokeRod);
                    }
                }
            }
        }
        if (!rodSet) {
            *rod = bbox;
            rodSet = true;
        } else {
            rod->merge(bbox);
        }
    }
} // RotoCurveContext::getItemsRegionOfDefinition

void
RotoCurveContext::getMaskRegionOfDefinition(double time,
                                            ViewIdx view,
                                            RectD* rod) // rod is in canonical coordinates
    const
{
    std::list<RotoItemPtr> allItems;
    {
        QMutexLocker l(&_imp->rotoContextMutex);

        for (std::list<RotoLayerPtr>::const_iterator it = _imp->layers.begin(); it != _imp->layers.end(); ++it) {
            if (!(*it)->hasItems_mt_safe()) {
                continue;
            }
            RotoItems items = (*it)->getItems_mt_safe();
            for (RotoItems::iterator it2 = items.begin(); it2 != items.end(); ++it2) {
                allItems.push_back(*it2);
            }
        }
    }

    getItemsRegionOfDefinition(allItems, time, view, false, rod);
}

bool
RotoCurveContext::isEmpty() const
{
    QMutexLocker l(&_imp->rotoContextMutex);

    return _imp->layers.empty();
}

static void
linkItemsKnobsRecursively(RotoCurveContext* ctx,
                          const RotoLayerPtr& layer)
{
    const RotoItems& items = layer->getItems();

    for (RotoItems::const_iterator it = items.begin(); it != items.end(); ++it) {
        BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(*it);
        RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(*it);

        if (isBezier) {
            ctx->select(isBezier, RotoItem::eSelectionReasonOther);
        } else if (isLayer) {
            linkItemsKnobsRecursively(ctx, isLayer);
        }
    }
}

void
RotoCurveContext::restoreSavedSelection(const std::list<std::string>& selectedItemNames)
{
    const bool layerTransforms = layersOwnTransforms();
    std::list<RotoItemPtr> saved;
    for (std::list<std::string>::const_iterator it = selectedItemNames.begin(); it != selectedItemNames.end(); ++it) {
        RotoItemPtr item = getItemByName(*it);
        if (item) {
            saved.push_back(item);
        }
    }
    for (std::list<RotoItemPtr>::const_iterator it = saved.begin(); it != saved.end(); ++it) {
        BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(*it);
        RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(*it);
        if (layerTransforms) {
            // Selecting a layer selects its items through it, and saves them before it. Selecting
            // them directly first would hand the node's transform knobs to them, not the layer.
            bool insideSavedLayer = false;
            for (RotoLayerPtr parent = (*it)->getParentLayer(); parent && !insideSavedLayer; parent = parent->getParentLayer()) {
                insideSavedLayer = std::find(saved.begin(), saved.end(), parent) != saved.end();
            }
            if (insideSavedLayer) {
                continue;
            }
            if (isLayer) {
                select(isLayer, RotoItem::eSelectionReasonOther);
                continue;
            }
        }
        if (isBezier) {
            select(isBezier, RotoItem::eSelectionReasonOther);
        } else if (isLayer) {
            linkItemsKnobsRecursively(this, isLayer);
        }
    }
}

void
RotoCurveContext::select(const RotoItemPtr& b,
                         RotoItem::SelectionReasonEnum reason)
{
    if (selectItemsInternal(std::list<RotoItemPtr> { b }, true)) {
        refreshSelectionKnobs();
    }
    Q_EMIT selectionChanged((int)reason);
}

void
RotoCurveContext::selectFromLayer(const RotoItemPtr& b,
                                  RotoItem::SelectionReasonEnum reason)
{
    if (selectItemsInternal(std::list<RotoItemPtr> { b }, false)) {
        refreshSelectionKnobs();
    }
    Q_EMIT selectionChanged((int)reason);
}

void
RotoCurveContext::select(const std::list<RotoDrawableItemPtr>& beziers,
                         RotoItem::SelectionReasonEnum reason)
{
    const std::list<RotoItemPtr> items(beziers.begin(), beziers.end());
    if (selectItemsInternal(items, true)) {
        refreshSelectionKnobs();
    }

    Q_EMIT selectionChanged((int)reason);
}

void
RotoCurveContext::select(const std::list<RotoItemPtr>& items,
                         RotoItem::SelectionReasonEnum reason)
{
    if (selectItemsInternal(items, true)) {
        refreshSelectionKnobs();
    }

    Q_EMIT selectionChanged((int)reason);
}

void
RotoCurveContext::deselect(const RotoItemPtr& b,
                           RotoItem::SelectionReasonEnum reason)
{
    if (deselectInternal(b)) {
        refreshSelectionKnobs();
    }

    Q_EMIT selectionChanged((int)reason);
}

void
RotoCurveContext::deselect(const std::list<BezierPtr>& beziers,
                           RotoItem::SelectionReasonEnum reason)
{
    bool changed = false;
    for (std::list<BezierPtr>::const_iterator it = beziers.begin(); it != beziers.end(); ++it) {
        changed |= deselectInternal(*it);
    }
    if (changed) {
        refreshSelectionKnobs();
    }

    Q_EMIT selectionChanged((int)reason);
}

void
RotoCurveContext::deselect(const std::list<RotoItemPtr>& items,
                           RotoItem::SelectionReasonEnum reason)
{
    bool changed = false;
    for (std::list<RotoItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
        changed |= deselectInternal(*it);
    }
    if (changed) {
        refreshSelectionKnobs();
    }

    Q_EMIT selectionChanged((int)reason);
}

void
RotoCurveContext::clearAndSelectPreviousItem(const RotoItemPtr& item,
                                             RotoItem::SelectionReasonEnum reason)
{
    clearSelection(reason);
    assert(item);
    RotoItemPtr prev = item->getPreviousItemInLayer();
    if (prev) {
        select(prev, reason);
    }
}

void
RotoCurveContext::clearSelection(RotoItem::SelectionReasonEnum reason)
{
    bool empty;
    {
        QMutexLocker l(&_imp->rotoContextMutex);
        empty = _imp->selectedItems.empty();
    }

    const bool changed = !empty;
    while (!empty) {
        RotoItemPtr item;
        {
            QMutexLocker l(&_imp->rotoContextMutex);
            item = _imp->selectedItems.front();
        }
        deselectInternal(item);

        QMutexLocker l(&_imp->rotoContextMutex);
        empty = _imp->selectedItems.empty();
    }
    if (changed) {
        refreshSelectionKnobs();
    }
    Q_EMIT selectionChanged((int)reason);
}

void
RotoCurveContext::refreshSelectionKnobs()
{
    refreshProxyKnobStates();
    refreshTransformKnobTies();
}

bool
RotoCurveContext::selectInternal(const RotoItemPtr& item, bool forwardEdits)
{
    /// only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    {
        QMutexLocker l(&_imp->rotoContextMutex);
        /// the item is already selected, exit
        if (_imp->selectedPositions.find(item.get()) != _imp->selectedPositions.end()) {
            return false;
        }
    }

    RotoDrawableItemPtr isDrawable = std::dynamic_pointer_cast<RotoDrawableItem>(item);
    RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(item);

    if (isDrawable) {
        if (_imp->deferredMirrors) {
            _imp->deferredMirrors->push_back(isDrawable);
        } else {
            mirrorItem(isDrawable);
        }
    } else if (isLayer) {
        const RotoItems& children = isLayer->getItems();
        for (RotoItems::const_iterator it = children.begin(); it != children.end(); ++it) {
            selectInternal(*it, false);
        }
    }

    {
        QMutexLocker l(&_imp->rotoContextMutex);
        _imp->selectedItems.push_back(item);
        _imp->selectedPositions[item.get()] = std::prev(_imp->selectedItems.end());
        if (!forwardEdits) {
            _imp->selectedThroughLayer.push_back(item);
        }
    }

    return true;
} // selectInternal

bool
RotoCurveContext::selectItemsInternal(const std::list<RotoItemPtr>& items,
                                      bool forwardEdits)
{
    std::vector<RotoDrawableItemPtr> mirrors;
    std::vector<RotoDrawableItemPtr>* const outer = _imp->deferredMirrors;
    bool changed = false;
    {
        struct Restore {
            std::vector<RotoDrawableItemPtr>*& slot;
            std::vector<RotoDrawableItemPtr>* value;
            ~Restore() { slot = value; }
        } restore { _imp->deferredMirrors, outer };
        _imp->deferredMirrors = &mirrors;
        for (std::list<RotoItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
            changed |= selectInternal(*it, forwardEdits);
        }
    }
    if (outer) {
        outer->insert(outer->end(), mirrors.begin(), mirrors.end());
    } else {
        mirrorItems(mirrors);
    }

    return changed;
}

namespace {
class ProxySyncScope {
public:
    explicit ProxySyncScope(int& depth)
        : _depth(depth)
    {
        ++_depth;
    }

    ~ProxySyncScope()
    {
        --_depth;
    }

private:
    int& _depth;
};

bool
knobListHas(const std::list<KnobIWPtr>& knobs,
            const KnobI* knob)
{
    for (std::list<KnobIWPtr>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        if (it->lock().get() == knob) {
            return true;
        }
    }

    return false;
}

template <typename T>
T
fromKeyValue(double v)
{
    return (T)v;
}

template <>
int
fromKeyValue<int>(double v)
{
    return (int)std::floor(v + 0.5);
}

template <>
bool
fromKeyValue<bool>(double v)
{
    return v != 0.;
}

double
rawNumber(const KnobI* knob,
          int dimension)
{
    if (const Knob<double>* k = dynamic_cast<const Knob<double>*>(knob)) {
        return k->getRawValue(dimension);
    }
    if (const Knob<int>* k = dynamic_cast<const Knob<int>*>(knob)) {
        return k->getRawValue(dimension);
    }
    if (const Knob<bool>* k = dynamic_cast<const Knob<bool>*>(knob)) {
        return k->getRawValue(dimension) ? 1. : 0.;
    }

    return 0.;
}

template <typename T>
bool
shownNumberAs(KnobI* knob,
              int dimension,
              double* value)
{
    Knob<T>* k = dynamic_cast<Knob<T>*>(knob);

    if (!k) {
        return false;
    }
    if (!k->getExpression(dimension).empty() || k->hasDrivers() || k->hasValueOverrides()) {
        *value = rawNumber(knob, dimension);
    } else {
        *value = (double)k->getValue(dimension, ViewSpec::current(), false);
    }

    return true;
}

/*
 * The static value the main thread sees. While its node renders, a write to the proxy is queued:
 * the main thread reads the new value at once, but the raw value only changes once the render ends.
 * Comparing raw values would then forward nothing until the render is over.
 */
double
shownNumber(KnobI* knob,
            int dimension)
{
    double value = 0.;

    if (!shownNumberAs<double>(knob, dimension, &value) && !shownNumberAs<int>(knob, dimension, &value)) {
        ignore_result(shownNumberAs<bool>(knob, dimension, &value));
    }

    return value;
}

template <typename T>
bool
addQueuedKeysAs(KnobI* knob,
                int dimension,
                Curve* curve)
{
    Knob<T>* k = dynamic_cast<Knob<T>*>(knob);

    if (!k) {
        return false;
    }
    const std::list<KeyFrame> keys = k->getQueuedKeyFrames(dimension);
    for (std::list<KeyFrame>::const_iterator it = keys.begin(); it != keys.end(); ++it) {
        ignore_result(curve->addKeyFrame(*it));
    }

    return true;
}

/*
 * A copy of the curve the main thread sees. While its node renders, an edit of the proxy's curve
 * goes to its GUI curve and a key it sets waits in its set-value queue: the curve the render reads
 * only gets either once the render ends, after the edit's undo step and maybe a selection change.
 */
CurvePtr
shownCurve(const KnobIPtr& knob,
           int dimension)
{
    // Owned by no knob, so that writing it notifies nothing.
    CurvePtr shown = std::make_shared<Curve>();

    if (!knob->canAnimate()) {
        return shown;
    }
    CurvePtr internal = knob->getCurve(ViewSpec(0), dimension, true);
    CurvePtr gui = knob->getGuiCurve(ViewSpec(0), dimension, true);
    KnobHolder* holder = knob->getHolder();
    KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());
    const bool guiIsAhead = gui && ((holder && !holder->isSetValueCurrentlyPossible()) || (helper && helper->hasGuiCurveChanged(ViewSpec(0), dimension)));
    CurvePtr source = guiIsAhead ? gui : internal;
    if (source) {
        shown->clone(*source);
    }
    if (!addQueuedKeysAs<double>(knob.get(), dimension, shown.get()) && !addQueuedKeysAs<int>(knob.get(), dimension, shown.get())) {
        ignore_result(addQueuedKeysAs<bool>(knob.get(), dimension, shown.get()));
    }

    return shown;
}

/*
 * Shows own on proxy. Every edit of the proxy has already reached the items it was made on, so
 * what its node's render still holds of those edits must not apply to the item shown from now on.
 */
void
showOnProxy(const KnobIPtr& proxy,
            KnobI* own)
{
    RotoWorkCounters::add(RotoWorkCounters::eCounterProxyShows);
    proxy->discardQueuedValues();
    proxy->discardGuiCurveChanges();
    proxy->cloneAndUpdateGui(own);
}

bool
sameKeyValues(const Curve& a,
              const Curve& b)
{
    const KeyFrameSet aKeys = a.getKeyFrames_mt_safe();
    const KeyFrameSet bKeys = b.getKeyFrames_mt_safe();

    if (aKeys.size() != bKeys.size()) {
        return false;
    }
    for (KeyFrameSet::const_iterator i = aKeys.begin(), j = bKeys.begin(); i != aKeys.end(); ++i, ++j) {
        if ((i->getTime() != j->getTime()) || (i->getValue() != j->getValue())) {
            return false;
        }
    }

    return true;
}

std::string
rawString(const KnobI* knob,
          int dimension)
{
    if (const Knob<std::string>* k = dynamic_cast<const Knob<std::string>*>(knob)) {
        return k->getRawValue(dimension);
    }

    return std::string();
}

template <typename T>
bool
writeNumberAs(KnobI* target,
              double value,
              bool atTime,
              double time,
              int dimension,
              ValueChangedReasonEnum reason)
{
    Knob<T>* k = dynamic_cast<Knob<T>*>(target);

    if (!k) {
        return false;
    }
    // An item knob has no holder to auto-key it, and keying a knob that cannot animate trips
    // over its missing curve.
    if (atTime && target->canAnimate() && target->isAnimationEnabled()) {
        // setValueAtTime writes the new key through this pointer unchecked.
        KeyFrame newKey;
        ignore_result(k->setValueAtTime(time, fromKeyValue<T>(value), ViewSpec::all(), dimension, reason, &newKey));
    } else {
        ignore_result(k->setValue(fromKeyValue<T>(value), ViewSpec::all(), dimension, reason, NULL));
    }

    return true;
}

void
writeNumber(KnobI* target,
            double value,
            bool atTime,
            double time,
            int dimension,
            ValueChangedReasonEnum reason)
{
    if (!writeNumberAs<double>(target, value, atTime, time, dimension, reason) && !writeNumberAs<int>(target, value, atTime, time, dimension, reason)) {
        ignore_result(writeNumberAs<bool>(target, value, atTime, time, dimension, reason));
    }
}

bool
hasKeyAt(const KnobI* knob,
         int dimension,
         double time,
         KeyFrame* key = NULL)
{
    CurvePtr curve = knob->getCurve(ViewSpec(0), dimension, true);
    KeyFrame k;

    return curve && curve->getKeyFrameWithTime(time, key ? key : &k);
}

bool
isOwnAnimated(const KnobI* knob,
              int dimension)
{
    CurvePtr curve = knob->canAnimate() ? knob->getCurve(ViewSpec(0), dimension, true) : CurvePtr();

    return curve && curve->isAnimated();
}

ValueChangedReasonEnum
forwardedReason(int reason)
{
    switch ((ValueChangedReasonEnum)reason) {
    case eValueChangedReasonUserEdited:
    case eValueChangedReasonPluginEdited:
    case eValueChangedReasonNatronGuiEdited:
        return (ValueChangedReasonEnum)reason;
    default:
        return eValueChangedReasonNatronInternalEdited;
    }
}

KnobIPtr
senderKnob(QObject* sender)
{
    KnobSignalSlotHandler* handler = qobject_cast<KnobSignalSlotHandler*>(sender);

    return handler ? handler->getKnob() : KnobIPtr();
}
} // anonymous namespace

void
RotoCurveContext::refreshTransformKnobTies()
{
    RotoWorkCounters::add(RotoWorkCounters::eCounterTransformKnobTieRefreshes);
    assert(QThread::currentThread() == qApp->thread());
    if (_imp->transformKnobs.empty()) {
        return;
    }

    RotoItemPtr owner;
    int owners = 0;
    {
        QMutexLocker l(&_imp->rotoContextMutex);
        std::set<const RotoItem*> selectedLayers;
        for (std::list<RotoItemPtr>::const_iterator it = _imp->selectedItems.begin(); it != _imp->selectedItems.end(); ++it) {
            if (dynamic_cast<const RotoLayer*>(it->get())) {
                selectedLayers.insert(it->get());
            }
        }
        for (std::list<RotoItemPtr>::const_iterator it = _imp->selectedItems.begin(); it != _imp->selectedItems.end() && owners < 2; ++it) {
            bool viaLayer = false;
            for (RotoLayerPtr layer = (*it)->getParentLayer(); layer && !viaLayer; layer = layer->getParentLayer()) {
                viaLayer = selectedLayers.count(layer.get()) != 0;
            }
            if (!viaLayer) {
                owner = *it;
                ++owners;
            }
        }
    }

    const bool single = (owners == 1) && (_imp->transformTiesSuspended == 0) && pageEditsTransform(*owner);
    RotoDrawableItemPtr target;
    RotoLayerPtr targetLayer;
    if (single) {
        target = std::dynamic_pointer_cast<RotoDrawableItem>(owner);
        if (layersOwnTransforms()) {
            targetLayer = std::dynamic_pointer_cast<RotoLayer>(owner);
        }
    }

    if (target != _imp->transformTiedItem.lock()) {
        _imp->transformTiedItem = target;
        if (target) {
            ProxySyncScope sync(_imp->proxySyncDepth);
            for (std::list<KnobIWPtr>::const_iterator it = _imp->transformKnobs.begin(); it != _imp->transformKnobs.end(); ++it) {
                KnobIPtr proxy = it->lock();
                KnobIPtr own = proxy ? target->getKnobByName(proxy->getName()) : KnobIPtr();
                if (own && (own != proxy) && (own->getDimension() == proxy->getDimension())) {
                    showOnProxy(proxy, own.get());
                    snapshotProxy(proxy);
                }
            }
        }
    }

    mirrorLayer(targetLayer);

    // A layer that is neither tied nor mirrored is edited through the page by the host.
    const bool editable = single && !((std::dynamic_pointer_cast<Bezier>(owner) || targetLayer) && owner->isLockedRecursive());
    for (std::list<KnobIWPtr>::const_iterator it = _imp->transformKnobs.begin(); it != _imp->transformKnobs.end(); ++it) {
        if (KnobIPtr knob = it->lock()) {
            knob->setAllDimensionsEnabled(editable);
        }
    }
} // refreshTransformKnobTies

void
RotoCurveContext::refreshProxyKnobStates()
{
    RotoWorkCounters::add(RotoWorkCounters::eCounterProxyKnobStateRefreshes);
    int nbUnlockedBeziers = 0;
    int nbUnlockedStrokes = 0;
    int nbWithoutStrength = 0;
    int nbWithoutCloneFunctions = 0;
    int nbUnlockedLayers = 0;
    const bool layerTransforms = layersOwnTransforms();
    {
        QMutexLocker l(&_imp->rotoContextMutex);
        for (std::list<RotoItemPtr>::const_iterator it = _imp->selectedItems.begin(); it != _imp->selectedItems.end(); ++it) {
            if (layerTransforms && dynamic_cast<RotoLayer*>(it->get()) && !(*it)->isLockedRecursive() && (std::find(_imp->selectedThroughLayer.begin(), _imp->selectedThroughLayer.end(), *it) == _imp->selectedThroughLayer.end())) {
                ++nbUnlockedLayers;
            }
            Bezier* isBezier = dynamic_cast<Bezier*>(it->get());
            RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>(it->get());
            if (isStroke) {
                ++nbUnlockedStrokes;
                if ((isStroke->getBrushType() != eRotoStrokeTypeBlur) && (isStroke->getBrushType() != eRotoStrokeTypeSharpen)) {
                    ++nbWithoutStrength;
                }
                if ((isStroke->getBrushType() != eRotoStrokeTypeClone) && (isStroke->getBrushType() != eRotoStrokeTypeReveal)) {
                    ++nbWithoutCloneFunctions;
                }
            } else if (isBezier && !isBezier->isLockedRecursive()) {
                if (isBezier->isOpenBezier()) {
                    ++nbUnlockedStrokes;
                } else {
                    ++nbUnlockedBeziers;
                }
                ++nbWithoutStrength;
                ++nbWithoutCloneFunctions;
            }
        }
    }

    const bool any = (nbUnlockedBeziers > 0) || (nbUnlockedStrokes > 0);
    // Two or more items show only the last-selected one's values.
    const bool dirty = (nbUnlockedBeziers + nbUnlockedStrokes) >= 2;
    KnobIPtr strengthKnob = _imp->brushEffectKnob.lock();
    for (std::list<KnobIWPtr>::iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        KnobIPtr k = it->lock();
        if (!k) {
            continue;
        }
        bool enabled = any || ((nbUnlockedLayers > 0) && isTransformKnob(k.get()));
        if (enabled && (k == strengthKnob)) {
            enabled = nbWithoutStrength == 0;
        } else if (enabled) {
            if (nbWithoutCloneFunctions && knobListHas(_imp->cloneKnobs, k.get())) {
                enabled = false;
            } else if (nbUnlockedBeziers && knobListHas(_imp->strokeKnobs, k.get())) {
                enabled = false;
            } else if (nbUnlockedStrokes && knobListHas(_imp->shapeKnobs, k.get())) {
                enabled = false;
            }
        }
        k->setAllDimensionsEnabled(enabled);
        k->setDirty(dirty);
    }

    if (any) {
        // show activated/frame knob according to lifetime
        int lifetime_i = _imp->lifeTime.lock()->getValue();
        _imp->activated.lock()->setSecret(lifetime_i != 4);
        _imp->lifeTimeFrame.lock()->setSecret(lifetime_i == 4 || lifetime_i == 0);
    }
} // refreshProxyKnobStates

KnobIPtr
RotoCurveContext::proxyKnobNamed(const std::string& name) const
{
    for (std::list<KnobIWPtr>::const_iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        KnobIPtr k = it->lock();
        if (k && (k->getName() == name)) {
            return k;
        }
    }

    return KnobIPtr();
}

bool
RotoCurveContext::mirrorsKnob(const RotoDrawableItem& item,
                              const KnobI* proxy) const
{
    return !isTransformKnob(proxy) || (&item == _imp->transformTiedItem.lock().get());
}

bool
RotoCurveContext::forwardsKnob(const RotoDrawableItem& item,
                               const KnobI* proxy) const
{
    const RotoStrokeItem* stroke = dynamic_cast<const RotoStrokeItem*>(&item);
    const Bezier* bezier = dynamic_cast<const Bezier*>(&item);
    const bool openBezier = bezier && bezier->isOpenBezier();
    const RotoStrokeType brush = stroke ? stroke->getBrushType() : eRotoStrokeTypeSolid;
    if (knobListHas(_imp->strokeKnobs, proxy) && !stroke && !openBezier) {
        return false;
    }
    if (knobListHas(_imp->shapeKnobs, proxy) && (stroke || !bezier || openBezier)) {
        return false;
    }
    if (knobListHas(_imp->cloneKnobs, proxy) && (!stroke || ((brush != eRotoStrokeTypeClone) && (brush != eRotoStrokeTypeReveal)))) {
        return false;
    }
    if ((_imp->brushEffectKnob.lock().get() == proxy) && (!stroke || ((brush != eRotoStrokeTypeBlur) && (brush != eRotoStrokeTypeSharpen)))) {
        return false;
    }

    return true;
}

std::list<KnobIPtr>
RotoCurveContext::forwardTargets(const KnobIPtr& proxy) const
{
    std::list<RotoItemPtr> selected, throughLayer;
    {
        QMutexLocker l(&_imp->rotoContextMutex);
        selected = _imp->selectedItems;
        throughLayer = _imp->selectedThroughLayer;
    }
    std::list<KnobIPtr> targets;
    if (isTransformKnob(proxy.get())) {
        if (RotoLayerPtr layer = _imp->mirroredLayer.lock()) {
            KnobIPtr own = layer->getKnobByName(proxy->getName());
            if (own && (own != proxy) && (own->getDimension() == proxy->getDimension())) {
                targets.push_back(own);
            }
        } else if (RotoDrawableItemPtr tied = _imp->transformTiedItem.lock()) {
            KnobIPtr own = tied->getKnobByName(proxy->getName());
            if (own && (own != proxy) && (own->getDimension() == proxy->getDimension())) {
                targets.push_back(own);
            }
        }

        return targets;
    }
    for (std::list<RotoItemPtr>::const_iterator it = selected.begin(); it != selected.end(); ++it) {
        RotoDrawableItemPtr drawable = std::dynamic_pointer_cast<RotoDrawableItem>(*it);
        if (!drawable || (std::find(throughLayer.begin(), throughLayer.end(), *it) != throughLayer.end()) || !forwardsKnob(*drawable, proxy.get())) {
            continue;
        }
        KnobIPtr own = drawable->getKnobByName(proxy->getName());
        if (own && (own != proxy) && (own->getDimension() == proxy->getDimension())) {
            targets.push_back(own);
        }
    }

    return targets;
}

void
RotoCurveContext::snapshotProxy(const KnobIPtr& proxy)
{
    RotoProxyKnobBaseline& baseline = _imp->proxyBaselines[proxy.get()];
    const int dims = proxy->getDimension();

    baseline.curves.resize(dims);
    baseline.numbers.resize(dims);
    baseline.strings.resize(dims);
    for (int d = 0; d < dims; ++d) {
        baseline.curves[d] = shownCurve(proxy, d);
        baseline.numbers[d] = shownNumber(proxy.get(), d);
        baseline.strings[d] = rawString(proxy.get(), d);
    }
}

void
RotoCurveContext::connectProxyKnobs()
{
    for (std::list<KnobIWPtr>::const_iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        KnobIPtr proxy = it->lock();
        KnobSignalSlotHandler* handler = proxy ? proxy->getSignalSlotHandler().get() : NULL;
        if (!handler) {
            continue;
        }
        QObject::connect(handler, SIGNAL(valueChanged(ViewSpec, int, int)),
                         this, SLOT(onProxyKnobValueChanged(ViewSpec, int, int)), Qt::UniqueConnection);
        QObject::connect(handler, SIGNAL(keyFrameMoved(ViewSpec, int, double, double)),
                         this, SLOT(onProxyKeyFrameMoved(ViewSpec, int, double, double)), Qt::UniqueConnection);
        QObject::connect(handler, SIGNAL(keyFrameInterpolationChanged(double, ViewSpec, int)),
                         this, SLOT(onProxyKeyFrameInterpolationChanged(double, ViewSpec, int)), Qt::UniqueConnection);
        QObject::connect(handler, SIGNAL(derivativeMoved(double, ViewSpec, int)),
                         this, SLOT(onProxyDerivativeMoved(double, ViewSpec, int)), Qt::UniqueConnection);
        QObject::connect(handler, SIGNAL(expressionChanged(int)),
                         this, SLOT(onProxyExpressionChanged(int)), Qt::UniqueConnection);
        // What reports a curve edit made while the node renders; animationRemoved is not among
        // them, as cloneCurve() emits it before the curve gets its new keys.
        QObject::connect(handler, SIGNAL(keyFrameRemoved(double, ViewSpec, int, int)),
                         this, SLOT(onProxyCurveChanged()), Qt::UniqueConnection);
        QObject::connect(handler, SIGNAL(multipleKeyFramesRemoved(std::list<double>, ViewSpec, int, int)),
                         this, SLOT(onProxyCurveChanged()), Qt::UniqueConnection);
        QObject::connect(handler, SIGNAL(multipleKeyFramesSet(std::list<double>, ViewSpec, int, int)),
                         this, SLOT(onProxyCurveChanged()), Qt::UniqueConnection);
        QObject::connect(handler, SIGNAL(redrawGuiCurve(int, ViewSpec, int)),
                         this, SLOT(onProxyCurveChanged()), Qt::UniqueConnection);
        QObject::connect(handler, SIGNAL(curveEditHeldForRender(ViewSpec, int)),
                         this, SLOT(onProxyCurveChanged()), Qt::UniqueConnection);
        if (_imp->proxyBaselines.find(proxy.get()) == _imp->proxyBaselines.end()) {
            snapshotProxy(proxy);
        }
    }
}

void
RotoCurveContext::mirrorItem(const RotoDrawableItemPtr& item)
{
    RotoWorkCounters::add(RotoWorkCounters::eCounterItemMirrors);
    RotoDrawableItemPtr previous = _imp->mirroredItem.lock();

    if (previous && (previous != item)) {
        const std::list<KnobIPtr>& knobs = previous->getKnobs();
        for (std::list<KnobIPtr>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
            if (KnobSignalSlotHandler* handler = (*it)->getSignalSlotHandler().get()) {
                QObject::disconnect(handler, 0, this, SLOT(onMirroredItemKnobChanged()));
            }
        }
    }
    _imp->mirroredItem = item;
    if (!item) {
        return;
    }
    connectProxyKnobs();

    ProxySyncScope sync(_imp->proxySyncDepth);
    const std::list<KnobIPtr>& knobs = item->getKnobs();
    for (std::list<KnobIPtr>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        KnobIPtr proxy = proxyKnobNamed((*it)->getName());
        if (!proxy || (proxy == *it) || (proxy->getDimension() != (*it)->getDimension())) {
            continue;
        }
        if (KnobSignalSlotHandler* handler = (*it)->getSignalSlotHandler().get()) {
            QObject::connect(handler, SIGNAL(valueChanged(ViewSpec, int, int)),
                             this, SLOT(onMirroredItemKnobChanged()), Qt::UniqueConnection);
            QObject::connect(handler, SIGNAL(keyFrameMoved(ViewSpec, int, double, double)),
                             this, SLOT(onMirroredItemKnobChanged()), Qt::UniqueConnection);
            QObject::connect(handler, SIGNAL(keyFrameInterpolationChanged(double, ViewSpec, int)),
                             this, SLOT(onMirroredItemKnobChanged()), Qt::UniqueConnection);
            QObject::connect(handler, SIGNAL(derivativeMoved(double, ViewSpec, int)),
                             this, SLOT(onMirroredItemKnobChanged()), Qt::UniqueConnection);
            QObject::connect(handler, SIGNAL(expressionChanged(int)),
                             this, SLOT(onMirroredItemKnobChanged()), Qt::UniqueConnection);
        }
        if (mirrorsKnob(*item, proxy.get())) {
            showOnProxy(proxy, it->get());
        }
        snapshotProxy(proxy);
    }
}

void
RotoCurveContext::mirrorItems(const std::vector<RotoDrawableItemPtr>& items)
{
    if (items.empty()) {
        return;
    }
    const RotoDrawableItemPtr& last = items.back();
    if (items.size() > 1) {
        connectProxyKnobs();
        std::map<std::string, KnobIPtr> proxies;
        for (std::list<KnobIWPtr>::const_iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
            if (KnobIPtr k = it->lock()) {
                // The first of a name wins, as in proxyKnobNamed().
                proxies.insert(std::make_pair(k->getName(), k));
            }
        }
        const auto proxyOf = [&proxies](const KnobIPtr& own) {
            std::map<std::string, KnobIPtr>::const_iterator found = proxies.find(own->getName());
            if ((found == proxies.end()) || (found->second == own) || (found->second->getDimension() != own->getDimension())) {
                return KnobIPtr();
            }

            return found->second;
        };

        // A node knob ends up showing the last item to show it and holding the baseline taken
        // after that; the last item's own pass below covers the knobs it has.
        std::set<const KnobI*> shown;
        std::set<const KnobI*> snapshotted;
        const std::list<KnobIPtr>& lastKnobs = last->getKnobs();
        for (std::list<KnobIPtr>::const_iterator it = lastKnobs.begin(); it != lastKnobs.end(); ++it) {
            if (KnobIPtr proxy = proxyOf(*it)) {
                snapshotted.insert(proxy.get());
                if (mirrorsKnob(*last, proxy.get())) {
                    shown.insert(proxy.get());
                }
            }
        }
        std::vector<KnobIPtr> toSnapshot;
        ProxySyncScope sync(_imp->proxySyncDepth);
        for (std::vector<RotoDrawableItemPtr>::const_reverse_iterator item = items.rbegin() + 1; item != items.rend(); ++item) {
            const std::list<KnobIPtr>& knobs = (*item)->getKnobs();
            for (std::list<KnobIPtr>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
                KnobIPtr proxy = proxyOf(*it);
                if (!proxy) {
                    continue;
                }
                if (!shown.count(proxy.get()) && mirrorsKnob(**item, proxy.get())) {
                    showOnProxy(proxy, it->get());
                    shown.insert(proxy.get());
                }
                if (snapshotted.insert(proxy.get()).second) {
                    toSnapshot.push_back(proxy);
                }
            }
        }
        for (std::vector<KnobIPtr>::const_iterator it = toSnapshot.begin(); it != toSnapshot.end(); ++it) {
            snapshotProxy(*it);
        }
    }
    mirrorItem(last);
}

void
RotoCurveContext::mirrorLayer(const RotoLayerPtr& layer)
{
    RotoLayerPtr previous = _imp->mirroredLayer.lock();

    if (previous == layer) {
        return;
    }
    if (previous) {
        const std::list<KnobIPtr>& knobs = previous->getKnobs();
        for (std::list<KnobIPtr>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
            if (KnobSignalSlotHandler* handler = (*it)->getSignalSlotHandler().get()) {
                QObject::disconnect(handler, 0, this, SLOT(onMirroredItemKnobChanged()));
            }
        }
    }
    _imp->mirroredLayer = layer;
    if (!layer) {
        // Gives the transform knobs back to the item.
        mirrorItem(_imp->mirroredItem.lock());

        return;
    }
    connectProxyKnobs();

    ProxySyncScope sync(_imp->proxySyncDepth);
    const std::list<KnobIPtr>& knobs = layer->getKnobs();
    for (std::list<KnobIPtr>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        KnobIPtr proxy = proxyKnobNamed((*it)->getName());
        if (!proxy || (proxy == *it) || (proxy->getDimension() != (*it)->getDimension()) || !isTransformKnob(proxy.get())) {
            continue;
        }
        if (KnobSignalSlotHandler* handler = (*it)->getSignalSlotHandler().get()) {
            QObject::connect(handler, SIGNAL(valueChanged(ViewSpec, int, int)),
                             this, SLOT(onMirroredItemKnobChanged()), Qt::UniqueConnection);
            QObject::connect(handler, SIGNAL(keyFrameMoved(ViewSpec, int, double, double)),
                             this, SLOT(onMirroredItemKnobChanged()), Qt::UniqueConnection);
            QObject::connect(handler, SIGNAL(keyFrameInterpolationChanged(double, ViewSpec, int)),
                             this, SLOT(onMirroredItemKnobChanged()), Qt::UniqueConnection);
            QObject::connect(handler, SIGNAL(derivativeMoved(double, ViewSpec, int)),
                             this, SLOT(onMirroredItemKnobChanged()), Qt::UniqueConnection);
            QObject::connect(handler, SIGNAL(expressionChanged(int)),
                             this, SLOT(onMirroredItemKnobChanged()), Qt::UniqueConnection);
        }
        showOnProxy(proxy, it->get());
        snapshotProxy(proxy);
    }
}

void
RotoCurveContext::onMirroredItemKnobChanged()
{
    if (_imp->proxySyncDepth > 0) {
        return;
    }
    KnobIPtr itemKnob = senderKnob(sender());
    RotoLayerPtr layer = _imp->mirroredLayer.lock();
    if (itemKnob && layer && (layer->getKnobByName(itemKnob->getName()) == itemKnob)) {
        KnobIPtr proxy = proxyKnobNamed(itemKnob->getName());
        if (proxy && (proxy->getDimension() == itemKnob->getDimension())) {
            ProxySyncScope sync(_imp->proxySyncDepth);
            showOnProxy(proxy, itemKnob.get());
            snapshotProxy(proxy);
        }

        return;
    }
    RotoDrawableItemPtr item = _imp->mirroredItem.lock();
    if (!itemKnob || !item || (item->getKnobByName(itemKnob->getName()) != itemKnob)) {
        return;
    }
    KnobIPtr proxy = proxyKnobNamed(itemKnob->getName());
    if (!proxy || (proxy->getDimension() != itemKnob->getDimension()) || !mirrorsKnob(*item, proxy.get())) {
        return;
    }
    ProxySyncScope sync(_imp->proxySyncDepth);
    showOnProxy(proxy, itemKnob.get());
    snapshotProxy(proxy);
}

bool
RotoCurveContext::isReplayingUndo() const
{
    NodePtr node = getNode();
    AppInstancePtr app = node ? node->getApp() : AppInstancePtr();
    if (!app) {
        return false;
    }
    UndoRecorderPtr recorder = app->getUndoRecorder();

    return app->isReplayingUndo() || (recorder && recorder->isReplaying());
}

void
RotoCurveContext::recordForwardedEdit(const std::list<KnobIPtr>& targets) const
{
    NodePtr node = getNode();
    for (std::list<KnobIPtr>::const_iterator it = targets.begin(); it != targets.end(); ++it) {
        recordRotoItemKnobEdit(node, *it);
    }
}

void
RotoCurveContext::forwardDimensionEdit(const KnobIPtr& proxy,
                                       int dimension,
                                       ValueChangedReasonEnum reason,
                                       const std::list<KnobIPtr>& targets)
{
    const RotoProxyKnobBaseline& baseline = _imp->proxyBaselines[proxy.get()];

    if ((dimension >= (int)baseline.curves.size()) || !baseline.curves[dimension]) {
        return;
    }
    const Curve& before = *baseline.curves[dimension];
    CurvePtr now = shownCurve(proxy, dimension);
    const bool wasAnimated = before.isAnimated();
    const bool isAnimated = now && now->isAnimated();
    const double time = proxy->getCurrentTime();

    if (dynamic_cast<Knob<std::string>*>(proxy.get())) {
        const std::string value = rawString(proxy.get(), dimension);
        if (value == baseline.strings[dimension]) {
            return;
        }
        for (std::list<KnobIPtr>::const_iterator it = targets.begin(); it != targets.end(); ++it) {
            Knob<std::string>* target = dynamic_cast<Knob<std::string>*>(it->get());
            if (target && !isOwnAnimated(target, dimension)) {
                ignore_result(target->setValue(value, ViewSpec::all(), dimension, reason, NULL));
            }
        }

        return;
    }

    const double value = shownNumber(proxy.get(), dimension);
    if (!wasAnimated && !isAnimated) {
        if (value == baseline.numbers[dimension]) {
            return;
        }
        for (std::list<KnobIPtr>::const_iterator it = targets.begin(); it != targets.end(); ++it) {
            writeNumber(it->get(), value, isOwnAnimated(it->get(), dimension), time, dimension, reason);
        }
    } else if (wasAnimated && !isAnimated) {
        const bool valueDiffers = value != before.getValueAt(time);
        for (std::list<KnobIPtr>::const_iterator it = targets.begin(); it != targets.end(); ++it) {
            if (isOwnAnimated(it->get(), dimension)) {
                (*it)->removeAnimation(ViewSpec::all(), dimension);
            }
            if (valueDiffers) {
                writeNumber(it->get(), value, false, time, dimension, reason);
            }
        }
    } else if (!wasAnimated && isAnimated) {
        // The proxy was keyed from scratch: every item takes the same keys.
        const KeyFrameSet keys = now->getKeyFrames_mt_safe();
        for (std::list<KnobIPtr>::const_iterator it = targets.begin(); it != targets.end(); ++it) {
            for (KeyFrameSet::const_iterator k = keys.begin(); k != keys.end(); ++k) {
                writeNumber(it->get(), k->getValue(), true, k->getTime(), dimension, reason);
            }
        }
    } else {
        const KeyFrameSet beforeKeys = before.getKeyFrames_mt_safe();
        const KeyFrameSet nowKeys = now->getKeyFrames_mt_safe();
        for (KeyFrameSet::const_iterator k = beforeKeys.begin(); k != beforeKeys.end(); ++k) {
            KeyFrame still;
            if (now->getKeyFrameWithTime(k->getTime(), &still)) {
                continue;
            }
            for (std::list<KnobIPtr>::const_iterator it = targets.begin(); it != targets.end(); ++it) {
                if (hasKeyAt(it->get(), dimension, k->getTime())) {
                    (*it)->deleteValueAtTime(eCurveChangeReasonInternal, k->getTime(), ViewSpec::all(), dimension, true);
                }
            }
        }
        for (KeyFrameSet::const_iterator k = nowKeys.begin(); k != nowKeys.end(); ++k) {
            KeyFrame old;
            if (before.getKeyFrameWithTime(k->getTime(), &old) && (old.getValue() == k->getValue())) {
                continue;
            }
            for (std::list<KnobIPtr>::const_iterator it = targets.begin(); it != targets.end(); ++it) {
                if (isOwnAnimated(it->get(), dimension)) {
                    writeNumber(it->get(), k->getValue(), true, k->getTime(), dimension, reason);
                } else if (k->getTime() == time) {
                    // A key set away from the current frame leaves a static item as it is.
                    writeNumber(it->get(), k->getValue(), false, time, dimension, reason);
                }
            }
        }
    }
} // RotoCurveContext::forwardDimensionEdit

bool
RotoCurveContext::proxyDiffersFromBaseline(const KnobIPtr& proxy) const
{
    std::map<const KnobI*, RotoProxyKnobBaseline>::const_iterator found = _imp->proxyBaselines.find(proxy.get());

    if (found == _imp->proxyBaselines.end()) {
        return false;
    }
    const RotoProxyKnobBaseline& baseline = found->second;
    const bool isString = dynamic_cast<Knob<std::string>*>(proxy.get()) != NULL;
    for (int d = 0; d < proxy->getDimension() && d < (int)baseline.curves.size(); ++d) {
        if (isString) {
            if (rawString(proxy.get(), d) != baseline.strings[d]) {
                return true;
            }
            continue;
        }
        CurvePtr now = shownCurve(proxy, d);
        if (!sameKeyValues(*baseline.curves[d], *now)) {
            return true;
        }
        // An animated value also changes with the frame, which is no edit.
        if (!now->isAnimated() && !baseline.curves[d]->isAnimated() && (shownNumber(proxy.get(), d) != baseline.numbers[d])) {
            return true;
        }
    }

    return false;
}

void
RotoCurveContext::remirrorProxy(const KnobIPtr& proxy)
{
    RotoLayerPtr layer = _imp->mirroredLayer.lock();
    if (layer && isTransformKnob(proxy.get())) {
        KnobIPtr own = layer->getKnobByName(proxy->getName());
        if (own && (own->getDimension() == proxy->getDimension())) {
            ProxySyncScope sync(_imp->proxySyncDepth);
            showOnProxy(proxy, own.get());
        }
        snapshotProxy(proxy);

        return;
    }
    RotoDrawableItemPtr item = _imp->mirroredItem.lock();
    KnobIPtr own = item ? item->getKnobByName(proxy->getName()) : KnobIPtr();

    if (own && (own != proxy) && (own->getDimension() == proxy->getDimension()) && mirrorsKnob(*item, proxy.get())) {
        ProxySyncScope sync(_imp->proxySyncDepth);
        showOnProxy(proxy, own.get());
    }
    snapshotProxy(proxy);
}

void
RotoCurveContext::onProxyKnobValueChanged(ViewSpec /*view*/,
                                          int /*dimension*/,
                                          int reason)
{
    if (reason == (int)eValueChangedReasonTimeChanged) {
        return;
    }
    forwardProxyChange(senderKnob(sender()), reason);
}

void
RotoCurveContext::onProxyCurveChanged()
{
    forwardProxyChange(senderKnob(sender()), eValueChangedReasonNatronInternalEdited);
}

void
RotoCurveContext::forwardProxyChange(const KnobIPtr& proxy,
                                     int reason)
{
    if ((_imp->proxySyncDepth > 0) || !proxy || !knobListHas(_imp->knobs, proxy.get())) {
        return;
    }
    if (_imp->proxyBaselines.find(proxy.get()) == _imp->proxyBaselines.end()) {
        snapshotProxy(proxy);

        return;
    }
    if (isReplayingUndo()) {
        // The entry restores the selected items itself, and the node's knob must keep showing the
        // item it mirrors now, which need not be one the entry recorded.
        remirrorProxy(proxy);

        return;
    }
    if (proxyDiffersFromBaseline(proxy)) {
        const std::list<KnobIPtr> targets = forwardTargets(proxy);
        recordForwardedEdit(targets);
        {
            ProxySyncScope sync(_imp->proxySyncDepth);
            // Every dimension: a multi-dimension write may report only one of those it changed.
            for (int d = 0; !targets.empty() && d < proxy->getDimension(); ++d) {
                forwardDimensionEdit(proxy, d, forwardedReason(reason), targets);
            }
        }
        // A setting edited on painted strokes starts the next stroke as a new item; moving the
        // centres does not.
        RotoContext* paint = dynamic_cast<RotoContext*>(this);
        if (paint && !targets.empty() && (proxy->getName() != kRotoDrawableItemCenterParam) && (proxy->getName() != kRotoBrushCenterParam)) {
            paint->s_breakMultiStroke();
        }
    }
    snapshotProxy(proxy);
}

void
RotoCurveContext::onProxyKeyFrameMoved(ViewSpec /*view*/,
                                       int dimension,
                                       double oldTime,
                                       double newTime)
{
    if (_imp->proxySyncDepth > 0) {
        return;
    }
    KnobIPtr proxy = senderKnob(sender());
    std::map<const KnobI*, RotoProxyKnobBaseline>::const_iterator baseline = proxy ? _imp->proxyBaselines.find(proxy.get()) : _imp->proxyBaselines.end();
    if (baseline == _imp->proxyBaselines.end()) {
        return;
    }
    if (isReplayingUndo()) {
        remirrorProxy(proxy);

        return;
    }
    double dv = 0.;
    KeyFrame moved, old;
    if ((dimension < (int)baseline->second.curves.size()) && shownCurve(proxy, dimension)->getKeyFrameWithTime(newTime, &moved) && baseline->second.curves[dimension]->getKeyFrameWithTime(oldTime, &old)) {
        dv = moved.getValue() - old.getValue();
    }
    {
        const std::list<KnobIPtr> targets = forwardTargets(proxy);
        recordForwardedEdit(targets);
        ProxySyncScope sync(_imp->proxySyncDepth);
        for (std::list<KnobIPtr>::const_iterator it = targets.begin(); it != targets.end(); ++it) {
            KeyFrame targetMoved;
            if (hasKeyAt(it->get(), dimension, oldTime)) {
                ignore_result((*it)->moveValueAtTime(eCurveChangeReasonInternal, oldTime, ViewSpec::all(), dimension, newTime - oldTime, dv, &targetMoved));
            }
        }
    }
    snapshotProxy(proxy);
}

void
RotoCurveContext::onProxyKeyFrameInterpolationChanged(double time,
                                                      ViewSpec /*view*/,
                                                      int dimension)
{
    if (_imp->proxySyncDepth > 0) {
        return;
    }
    KnobIPtr proxy = senderKnob(sender());
    KeyFrame key;
    if (!proxy || !knobListHas(_imp->knobs, proxy.get())) {
        return;
    }
    if (isReplayingUndo()) {
        remirrorProxy(proxy);

        return;
    }
    if (shownCurve(proxy, dimension)->getKeyFrameWithTime(time, &key)) {
        const std::list<KnobIPtr> targets = forwardTargets(proxy);
        recordForwardedEdit(targets);
        ProxySyncScope sync(_imp->proxySyncDepth);
        for (std::list<KnobIPtr>::const_iterator it = targets.begin(); it != targets.end(); ++it) {
            KeyFrame changed;
            if (hasKeyAt(it->get(), dimension, time)) {
                ignore_result((*it)->setInterpolationAtTime(eCurveChangeReasonInternal, ViewSpec::all(), dimension, time, key.getInterpolation(), &changed));
            }
        }
    }
    snapshotProxy(proxy);
}

void
RotoCurveContext::onProxyDerivativeMoved(double time,
                                         ViewSpec /*view*/,
                                         int dimension)
{
    if (_imp->proxySyncDepth > 0) {
        return;
    }
    KnobIPtr proxy = senderKnob(sender());
    KeyFrame key;
    if (!proxy || !knobListHas(_imp->knobs, proxy.get())) {
        return;
    }
    if (isReplayingUndo()) {
        remirrorProxy(proxy);

        return;
    }
    if (shownCurve(proxy, dimension)->getKeyFrameWithTime(time, &key)) {
        KeyTangents tangents;
        tangents.left = key.getLeftDerivative();
        tangents.right = key.getRightDerivative();
        tangents.leftWeight = key.getLeftWeight();
        tangents.rightWeight = key.getRightWeight();
        const std::list<KnobIPtr> targets = forwardTargets(proxy);
        recordForwardedEdit(targets);
        ProxySyncScope sync(_imp->proxySyncDepth);
        for (std::list<KnobIPtr>::const_iterator it = targets.begin(); it != targets.end(); ++it) {
            KeyFrame changed;
            if (hasKeyAt(it->get(), dimension, time)) {
                ignore_result((*it)->setTangentsAtTime(eCurveChangeReasonInternal, ViewSpec::all(), dimension, time, tangents, &changed));
            }
        }
    }
    snapshotProxy(proxy);
}

void
RotoCurveContext::onProxyExpressionChanged(int dimension)
{
    if (_imp->proxySyncDepth > 0) {
        return;
    }
    KnobIPtr proxy = senderKnob(sender());
    if (!proxy || !knobListHas(_imp->knobs, proxy.get()) || (dimension < 0) || (dimension >= proxy->getDimension())) {
        return;
    }
    if (isReplayingUndo()) {
        remirrorProxy(proxy);

        return;
    }
    const std::string expression = proxy->getExpression(dimension);
    const bool hasRetVariable = proxy->isExpressionUsingRetVariable(dimension);
    const std::list<KnobIPtr> targets = forwardTargets(proxy);
    recordForwardedEdit(targets);
    ProxySyncScope sync(_imp->proxySyncDepth);
    for (std::list<KnobIPtr>::const_iterator it = targets.begin(); it != targets.end(); ++it) {
        try {
            if (expression.empty()) {
                (*it)->clearExpression(dimension, true);
            } else {
                (*it)->setExpression(dimension, expression, hasRetVariable, false);
            }
        } catch (const std::exception&) {
            // An expression the item cannot evaluate stays on the node's knob only.
        }
    }
}

bool
RotoCurveContext::deselectInternal(RotoItemPtr b)
{
    /// only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());
    {
        QMutexLocker l(&_imp->rotoContextMutex);
        std::unordered_map<const RotoItem*, std::list<RotoItemPtr>::iterator>::iterator foundSelected = _imp->selectedPositions.find(b.get());

        /// if the item is not selected, exit
        if (foundSelected == _imp->selectedPositions.end()) {
            return false;
        }

        _imp->selectedItems.erase(foundSelected->second);
        _imp->selectedPositions.erase(foundSelected);
        _imp->selectedThroughLayer.remove(b);
    }
    RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(b);
    if (isLayer) {
        const RotoItems& children = isLayer->getItems();
        for (RotoItems::const_iterator it = children.begin(); it != children.end(); ++it) {
            deselectInternal(*it);
        }
    }
    if (std::dynamic_pointer_cast<RotoDrawableItem>(b) || isLayer) {
        RotoDrawableItemPtr last;
        {
            QMutexLocker l(&_imp->rotoContextMutex);
            for (std::list<RotoItemPtr>::reverse_iterator it = _imp->selectedItems.rbegin(); it != _imp->selectedItems.rend() && !last; ++it) {
                last = std::dynamic_pointer_cast<RotoDrawableItem>(*it);
            }
        }
        if (last != _imp->mirroredItem.lock()) {
            mirrorItem(last);
        }
    }

    return true;
} // deselectInternal

RotoItemPtr
RotoCurveContext::getLastItemLocked() const
{
    QMutexLocker l(&_imp->rotoContextMutex);

    return _imp->lastLockedItem;
}

static void
addOrRemoveKeyRecursively(const RotoLayerPtr& isLayer,
                          double time,
                          bool add,
                          bool removeAll)
{
    const RotoItems& items = isLayer->getItems();

    for (RotoItems::const_iterator it2 = items.begin(); it2 != items.end(); ++it2) {
        RotoLayerPtr layer = std::dynamic_pointer_cast<RotoLayer>(*it2);
        BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(*it2);
        if (isBezier) {
            if (add) {
                isBezier->setKeyframe(time);
            } else {
                if (!removeAll) {
                    isBezier->removeKeyframe(time);
                } else {
                    isBezier->removeAnimation();
                }
            }
        } else if (layer) {
            addOrRemoveKeyRecursively(layer, time, add, removeAll);
        }
    }
}

void
RotoCurveContext::setKeyframeOnSelectedCurves()
{
    /// only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    double time = getTimelineCurrentTime();
    QMutexLocker l(&_imp->rotoContextMutex);
    for (std::list<RotoItemPtr>::iterator it = _imp->selectedItems.begin(); it != _imp->selectedItems.end(); ++it) {
        RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(*it);
        BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(*it);
        if (isBezier) {
            isBezier->setKeyframe(time);
        } else if (isLayer) {
            addOrRemoveKeyRecursively(isLayer, time, true, false);
        }
    }
}

void
RotoCurveContext::removeAnimationOnSelectedCurves()
{
    /// only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    double time = getTimelineCurrentTime();
    for (std::list<RotoItemPtr>::iterator it = _imp->selectedItems.begin(); it != _imp->selectedItems.end(); ++it) {
        RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(*it);
        BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(*it);
        if (isBezier) {
            isBezier->removeAnimation();
        } else if (isLayer) {
            addOrRemoveKeyRecursively(isLayer, time, false, true);
        }
    }
    if (!_imp->selectedItems.empty()) {
        evaluateChange();
    }
}

void
RotoCurveContext::removeKeyframeOnSelectedCurves()
{
    /// only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    double time = getTimelineCurrentTime();
    for (std::list<RotoItemPtr>::iterator it = _imp->selectedItems.begin(); it != _imp->selectedItems.end(); ++it) {
        RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(*it);
        BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(*it);
        if (isBezier) {
            isBezier->removeKeyframe(time);
        } else if (isLayer) {
            addOrRemoveKeyRecursively(isLayer, time, false, false);
        }
    }
}

static void
findOutNearestKeyframeRecursively(const RotoLayerPtr& layer,
                                  bool previous,
                                  double time,
                                  int* nearest)
{
    const RotoItems& items = layer->getItems();

    for (RotoItems::const_iterator it = items.begin(); it != items.end(); ++it) {
        RotoLayerPtr layer = std::dynamic_pointer_cast<RotoLayer>(*it);
        BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(*it);
        if (isBezier) {
            if (previous) {
                int t = isBezier->getPreviousKeyframeTime(time);
                if ((t != std::numeric_limits<int>::min()) && (t > *nearest)) {
                    *nearest = t;
                }
            } else if (layer) {
                int t = isBezier->getNextKeyframeTime(time);
                if ((t != std::numeric_limits<int>::max()) && (t < *nearest)) {
                    *nearest = t;
                }
            }
        } else {
            assert(layer);
            if (layer) {
                findOutNearestKeyframeRecursively(layer, previous, time, nearest);
            }
        }
    }
}

void
RotoCurveContext::goToPreviousKeyframe()
{
    /// only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    double time = getTimelineCurrentTime();
    int minimum = std::numeric_limits<int>::min();

    {
        QMutexLocker l(&_imp->rotoContextMutex);
        for (std::list<RotoItemPtr>::iterator it = _imp->selectedItems.begin(); it != _imp->selectedItems.end(); ++it) {
            RotoLayerPtr layer = std::dynamic_pointer_cast<RotoLayer>(*it);
            BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(*it);
            if (isBezier) {
                int t = isBezier->getPreviousKeyframeTime(time);
                if ((t != std::numeric_limits<int>::min()) && (t > minimum)) {
                    minimum = t;
                }
            } else {
                assert(layer);
                if (layer) {
                    findOutNearestKeyframeRecursively(layer, true, time, &minimum);
                }
            }
        }
    }

    if (minimum != std::numeric_limits<int>::min()) {
        getNode()->getApp()->setLastViewerUsingTimeline(NodePtr());
        getNode()->getApp()->getTimeLine()->seekFrame(minimum, false, NULL, eTimelineChangeReasonOtherSeek);
    }
}

void
RotoCurveContext::goToNextKeyframe()
{
    /// only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());

    double time = getTimelineCurrentTime();
    int maximum = std::numeric_limits<int>::max();

    {
        QMutexLocker l(&_imp->rotoContextMutex);
        for (std::list<RotoItemPtr>::iterator it = _imp->selectedItems.begin(); it != _imp->selectedItems.end(); ++it) {
            RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(*it);
            BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(*it);
            if (isBezier) {
                int t = isBezier->getNextKeyframeTime(time);
                if ((t != std::numeric_limits<int>::max()) && (t < maximum)) {
                    maximum = t;
                }
            } else {
                assert(isLayer);
                if (isLayer) {
                    findOutNearestKeyframeRecursively(isLayer, false, time, &maximum);
                }
            }
        }
    }
    if (maximum != std::numeric_limits<int>::max()) {
        getNode()->getApp()->setLastViewerUsingTimeline(NodePtr());
        getNode()->getApp()->getTimeLine()->seekFrame(maximum, false, NULL, eTimelineChangeReasonOtherSeek);
    }
}

static void
appendToSelectedCurvesRecursively(std::list<RotoDrawableItemPtr>* curves,
                                  const RotoLayerPtr& isLayer,
                                  double time,
                                  bool onlyActives,
                                  bool addStrokes)
{
    // Each shape's own paint node holds an empty context, walked like any other.
    if (!isLayer->hasItems_mt_safe()) {
        return;
    }
    RotoItems items = isLayer->getItems_mt_safe();

    for (RotoItems::const_iterator it = items.begin(); it != items.end(); ++it) {
        RotoLayerPtr layer = std::dynamic_pointer_cast<RotoLayer>(*it);
        RotoDrawableItemPtr isDrawable = std::dynamic_pointer_cast<RotoDrawableItem>(*it);
        RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>(isDrawable.get());
        if (isStroke && !addStrokes) {
            continue;
        }
        if (isDrawable) {
            if (!onlyActives || isDrawable->isActivated(time)) {
                curves->push_front(isDrawable);
            }
        } else if (layer && layer->isGloballyActivated()) {
            appendToSelectedCurvesRecursively(curves, layer, time, onlyActives, addStrokes);
        }
    }
}

const std::list<RotoItemPtr>&
RotoCurveContext::getSelectedItems() const
{
    /// only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());
    QMutexLocker l(&_imp->rotoContextMutex);

    return _imp->selectedItems;
}

std::list<RotoItemPtr>
RotoCurveContext::getItemsSelectedThroughLayer() const
{
    QMutexLocker l(&_imp->rotoContextMutex);

    return _imp->selectedThroughLayer;
}

std::list<RotoDrawableItemPtr>
RotoCurveContext::getSelectedCurves() const
{
    /// only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());
    std::list<RotoDrawableItemPtr> drawables;
    double time = getTimelineCurrentTime();
    {
        QMutexLocker l(&_imp->rotoContextMutex);
        for (std::list<RotoItemPtr>::iterator it = _imp->selectedItems.begin(); it != _imp->selectedItems.end(); ++it) {
            assert(*it);
            RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(*it);
            RotoDrawableItemPtr isDrawable = std::dynamic_pointer_cast<RotoDrawableItem>(*it);
            if (isDrawable) {
                drawables.push_back(isDrawable);
            } else {
                assert(isLayer);
                if (isLayer) {
                    appendToSelectedCurvesRecursively(&drawables, isLayer, time, false, true);
                }
            }
        }
    }

    return drawables;
}

VectorFollowReport
RotoCurveContext::followVectors(const VectorFollowParams& params,
                                UndoCommandPtr* undo)
{
    VectorFollowRun run(shared_from_this(), params);
    std::string error;
    if (!run.prepare(&error)) {
        VectorFollowReport report;
        report.action = (params.mode == VectorFollowMode::eBlendBetweenKeys) ? kVectorFollowBlendActionName : kVectorFollowActionName;
        report.error = error;

        return report;
    }

    VectorSampler sampler(params.source, params.layers);
    const std::function<bool()> aborted = [&params]() {
        return params.shouldAbort && params.shouldAbort();
    };
    run.compute(sampler, [&run](int shape, const VectorFollowFrame& frame) { run.applyFrame(shape, frame); }, aborted);

    return run.finish(false, run.wasAborted() ? sampler.lastError() : std::string(), undo);
}

std::list<RotoDrawableItemPtr>
RotoCurveContext::getCurvesByRenderOrder(bool onlyActivated) const
{
    std::list<RotoDrawableItemPtr> ret;
    NodePtr node = getNode();

    if (!node) {
        return ret;
    }
    /// Note this might not be the timeline's current frame if this is a render thread.
    EffectInstancePtr effect = node->getEffectInstance();
    if (!effect) {
        return ret;
    }
    double time = effect->getCurrentTime();
    const RenderOrderConstPtr order = getRenderOrder();
    for (std::vector<RotoDrawableItemWPtr>::const_iterator it = order->items.begin(); it != order->items.end(); ++it) {
        RotoDrawableItemPtr item = it->lock();
        if (item && (!onlyActivated || item->isActivated(time))) {
            ret.push_back(item);
        }
    }

    return ret;
}

RotoCurveContext::RenderOrderConstPtr
RotoCurveContext::getRenderOrder() const
{
    // Read before the walk: an edit landing during it advances the generation past this value,
    // so the next read walks again instead of keeping a list that missed it.
    const U64 generation = RotoItem::getStructureGeneration();
    RotoLayerPtr base;
    {
        std::lock_guard<std::mutex> order(_imp->renderOrderMutex);
        if (_imp->renderOrder && (_imp->renderOrder->generation == generation)) {
            return _imp->renderOrder;
        }
        base = _imp->renderOrderBase.lock();
    }
    std::list<RotoDrawableItemPtr> drawables;
    if (base) {
        appendToSelectedCurvesRecursively(&drawables, base, 0., false, true);
    }
    std::shared_ptr<RenderOrder> built = std::make_shared<RenderOrder>();
    built->generation = generation;
    built->items.reserve(drawables.size());
    for (std::list<RotoDrawableItemPtr>::const_iterator it = drawables.begin(); it != drawables.end(); ++it) {
        built->items.push_back(*it);
    }
    std::lock_guard<std::mutex> order(_imp->renderOrderMutex);
    if (!_imp->renderOrder || (_imp->renderOrder->generation < generation)) {
        _imp->renderOrder = built;
    }

    return _imp->renderOrder;
}

std::shared_ptr<void>
RotoCurveContext::holdContextMutexForTests() const
{
    RotoContextMutex* mutex = &_imp->rotoContextMutex;
    mutex->lock();

    return std::shared_ptr<void>(static_cast<void*>(mutex), [mutex](void*) { mutex->unlock(); });
}

void
RotoContextMutex::lockContended()
{
    const QCoreApplication* app = QCoreApplication::instance();
    OverlayDrawProbe* probe = (app && (QThread::currentThread() == app->thread())) ? OverlayDrawProbe::instance() : nullptr;
    if (!probe || !probe->inPaint()) {
        _mutex.lock();

        return;
    }
    const double startMs = OverlayDrawProbe::nowMs();
    _mutex.lock();
    probe->noteContextMutexWait(OverlayDrawProbe::nowMs() - startMs);
}

U64
RotoCurveContext::getLayersInheritedContentHash() const
{
    std::list<RotoLayerPtr> layers;
    {
        QMutexLocker l(&_imp->rotoContextMutex);
        layers = _imp->layers;
    }
    ContentHasher h;
    h.appendU64(layers.size());
    for (std::list<RotoLayerPtr>::const_iterator it = layers.begin(); it != layers.end(); ++it) {
        const RotoLayer* parent = nullptr;
        const bool activated = (*it)->getActivationAndParent(&parent);
        h.appendU64((U64)(std::uintptr_t)it->get());
        h.appendU64((U64)(std::uintptr_t)parent);
        h.appendBool(activated);
        (*it)->appendTransformContentHash(h);
    }

    return h.finalize();
}

int
RotoCurveContext::getNCurves() const
{
    std::list<RotoDrawableItemPtr> curves = getCurvesByRenderOrder();

    return (int)curves.size();
}

bool
RotoCurveContext::isItemProxyKnob(const KnobIPtr& knob) const
{
    return isItemProxyKnob(knob.get());
}

bool
RotoCurveContext::isItemProxyKnob(const KnobI* knob) const
{
    if (!knob) {
        return false;
    }
#ifdef NATRON_ROTO_ENABLE_MOTION_BLUR
    // These sit in the knob list but drive the whole node, not one item.
    if ((knob == _imp->motionBlurTypeKnob.lock().get()) || (knob == _imp->globalMotionBlurKnob.lock().get()) || (knob == _imp->globalShutterKnob.lock().get()) || (knob == _imp->globalShutterTypeKnob.lock().get()) || (knob == _imp->globalCustomOffsetKnob.lock().get())) {
        return false;
    }
#endif
    for (std::list<KnobIWPtr>::const_iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        if (it->lock().get() == knob) {
            return true;
        }
    }

    return false;
}

RotoLayerPtr
RotoCurveContext::getLayerByName(const std::string& n) const
{
    QMutexLocker l(&_imp->rotoContextMutex);

    for (std::list<RotoLayerPtr>::const_iterator it = _imp->layers.begin(); it != _imp->layers.end(); ++it) {
        if ((*it)->getScriptName() == n) {
            return *it;
        }
    }

    return RotoLayerPtr();
}

RotoItemPtr
RotoCurveContext::getItemByName(const std::string& n) const
{
    QMutexLocker l(&_imp->rotoContextMutex);

    RotoWorkCounters::add(RotoWorkCounters::eCounterItemByNameCalls);
    std::unordered_map<std::string, std::vector<RotoItem*>>::const_iterator found = _imp->itemsByName.find(n);
    if ((found == _imp->itemsByName.end()) || found->second.empty()) {
        return RotoItemPtr();
    }

    return found->second.back()->shared_from_this();
}

void
RotoCurveContext::indexItemNamesLocked(RotoItem* item)
{
    if (_imp->indexedItemNames.find(item) != _imp->indexedItemNames.end()) {
        return;
    }
    const std::string name = item->getScriptName();
    _imp->itemsByName[name].push_back(item);
    _imp->indexedItemNames[item] = name;

    RotoLayer* isLayer = dynamic_cast<RotoLayer*>(item);
    if (isLayer) {
        const RotoItems& children = isLayer->getItems();
        for (RotoItems::const_iterator it = children.begin(); it != children.end(); ++it) {
            indexItemNamesLocked(it->get());
        }
    }
}

void
RotoCurveContext::unindexItemNamesLocked(RotoItem* item)
{
    // A layer of _imp->layers keeps its subtree findable wherever it is.
    if (_imp->layerSet.find(item) != _imp->layerSet.end()) {
        return;
    }
    std::unordered_map<const RotoItem*, std::string>::iterator found = _imp->indexedItemNames.find(item);
    if (found == _imp->indexedItemNames.end()) {
        return;
    }
    const std::string name = found->second;
    _imp->indexedItemNames.erase(found);
    releaseIndexedNameLocked(name, item);

    RotoLayer* isLayer = dynamic_cast<RotoLayer*>(item);
    if (isLayer) {
        const RotoItems& children = isLayer->getItems();
        for (RotoItems::const_iterator it = children.begin(); it != children.end(); ++it) {
            unindexItemNamesLocked(it->get());
        }
    }
}

void
RotoCurveContext::releaseIndexedNameLocked(const std::string& name,
                                           RotoItem* item)
{
    std::unordered_map<std::string, std::vector<RotoItem*>>::iterator entry = _imp->itemsByName.find(name);
    if (entry == _imp->itemsByName.end()) {
        return;
    }
    std::vector<RotoItem*>::iterator holder = std::find(entry->second.begin(), entry->second.end(), item);
    if (holder != entry->second.end()) {
        entry->second.erase(holder);
    }
    if (!entry->second.empty()) {
        return;
    }
    _imp->itemsByName.erase(entry);

    for (std::unordered_map<std::string, int>::iterator hint = _imp->uniqueNameHints.begin(); hint != _imp->uniqueNameHints.end(); ++hint) {
        const std::string& base = hint->first;
        // Only names generateUniqueName() can give: the base, then a number without a leading zero.
        if ((name.size() <= base.size()) || (name.size() > base.size() + 9) || (name.compare(0, base.size(), base) != 0) || (name[base.size()] == '0')) {
            continue;
        }
        int number = 0;
        bool digits = true;
        for (std::size_t i = base.size(); i < name.size() && digits; ++i) {
            digits = (name[i] >= '0') && (name[i] <= '9');
            number = number * 10 + (name[i] - '0');
        }
        if (digits && (number < hint->second)) {
            hint->second = number;
        }
    }
}

void
RotoCurveContext::onLayerItemAdded(const RotoLayer* layer,
                                   const RotoItemPtr& item)
{
    QMutexLocker l(&_imp->rotoContextMutex);

    if (_imp->indexedItemNames.find(layer) != _imp->indexedItemNames.end()) {
        indexItemNamesLocked(item.get());
    }
}

void
RotoCurveContext::onLayerItemRemoved(const RotoLayer* layer,
                                     const RotoItemPtr& item)
{
    QMutexLocker l(&_imp->rotoContextMutex);

    if (_imp->indexedItemNames.find(layer) != _imp->indexedItemNames.end()) {
        unindexItemNamesLocked(item.get());
    }
}

void
RotoCurveContext::onItemScriptNameWritten(RotoItem* item)
{
    const std::string name = item->getScriptName();
    QMutexLocker l(&_imp->rotoContextMutex);
    std::unordered_map<const RotoItem*, std::string>::iterator found = _imp->indexedItemNames.find(item);

    if ((found == _imp->indexedItemNames.end()) || (found->second == name)) {
        return;
    }
    const std::string oldName = found->second;
    found->second = name;
    _imp->itemsByName[name].push_back(item);
    releaseIndexedNameLocked(oldName, item);
}

RotoLayerPtr
RotoCurveContext::getDeepestSelectedLayer() const
{
    return findDeepestSelectedLayer();
}

RotoLayerPtr
RotoCurveContext::findDeepestSelectedLayer() const
{
    QMutexLocker k(&_imp->rotoContextMutex);

    return _imp->findDeepestSelectedLayer();
}

void
RotoCurveContext::incrementAge()
{
    _imp->incrementRotoAge();
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onRotoChanged(getNode());
    }
}

void
RotoCurveContext::evaluateChange()
{
    _imp->incrementRotoAge();
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onRotoChanged(getNode());
    }
    getNode()->getEffectInstance()->evaluateChangedRotoItems();
}

void
RotoCurveContext::evaluateChange_noIncrement()
{
    // Used for the rotopaint to optimize the portion to render (render only the bbox of the last tick of the mouse move)
    std::list<ViewerInstance*> viewers;

    getNode()->hasViewersConnected(&viewers);
    for (std::list<ViewerInstance*>::iterator it = viewers.begin();
         it != viewers.end();
         ++it) {
        (*it)->renderCurrentFrame(true);
    }
}

U64
RotoCurveContext::getAge()
{
    QMutexLocker l(&_imp->rotoContextMutex);

    return _imp->age;
}

U64
RotoCurveContext::getContentHash() const
{
    // Renders walk the base layer only (getCurvesByRenderOrder()); the other entries of
    // _imp->layers are nested in it.
    RotoLayerPtr base = getBaseLayer();

    ContentHasher h;
    h.appendBool(bool(base));
    if (base) {
        h.appendU64(base->getContentHash());
    }
    appendHostContentHash(h);

    return h.finalize();
}

U64
RotoCurveContext::getContentHashWithout(const RotoItem* skipped) const
{
    RotoLayerPtr base = getBaseLayer();

    ContentHasher h;
    h.appendBool(bool(base));
    if (base) {
        h.appendU64(base->getContentHashWithout(skipped));
    }
    appendHostContentHash(h);

    return h.finalize();
}

void
RotoCurveContext::onItemLockedChanged(const RotoItemPtr& item,
                                      RotoItem::SelectionReasonEnum reason)
{
    assert(item);
    /// refresh knobs
    int nbBeziersUnLockedBezier = 0;

    {
        QMutexLocker l(&_imp->rotoContextMutex);

        for (std::list<RotoItemPtr>::iterator it = _imp->selectedItems.begin(); it != _imp->selectedItems.end(); ++it) {
            BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(*it);
            if (isBezier && !isBezier->isLockedRecursive()) {
                ++nbBeziersUnLockedBezier;
            }
        }
    }
    bool dirty = nbBeziersUnLockedBezier > 1;
    bool enabled = nbBeziersUnLockedBezier > 0;

    for (std::list<KnobIWPtr>::iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        KnobIPtr knob = it->lock();
        if (!knob) {
            continue;
        }
        knob->setDirty(dirty);
        knob->setAllDimensionsEnabled(enabled);
    }
    _imp->lastLockedItem = item;
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onRotoChanged(getNode());
    }
    Q_EMIT itemLockedChanged((int)reason);
}

void
RotoCurveContext::onItemGloballyActivatedChanged(const RotoItemPtr& item)
{
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onRotoChanged(getNode());
    }
    Q_EMIT itemGloballyActivatedChanged(item);
}

void
RotoCurveContext::onItemsChanged()
{
    // Each reader re-resolves on the signal, so a batch of changes tells them once.
    if ((_imp->treeRefreshScopeDepth > 0) && (QThread::currentThread() == qApp->thread())) {
        _imp->itemsChangedPending = true;

        return;
    }
    if (const NodePtr node = getNode()) {
        Q_EMIT node->itemsChanged();
    }
}

void
RotoCurveContext::onItemScriptNameChanged(const RotoItemPtr& item)
{
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onRotoChanged(getNode());
    }
    Q_EMIT itemScriptNameChanged(item);
    onItemsChanged();
}

void
RotoCurveContext::onItemLabelChanged(const RotoItemPtr& item)
{
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onRotoChanged(getNode());
    }
    Q_EMIT itemLabelChanged(item);
}

void
RotoCurveContext::onItemKnobChanged()
{
    emitRefreshViewerOverlays();
    evaluateChange();
}

std::string
RotoCurveContext::getRotoNodeName() const
{
    return getNode()->getScriptName_mt_safe();
}

std::list<BezierPtr>
RotoCurveContext::getTrackLinkedCurves() const
{
    std::list<BezierPtr> ret;
    std::list<RotoDrawableItemPtr> items = getCurvesByRenderOrder(false);
    for (std::list<RotoDrawableItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
        BezierPtr curve = std::dynamic_pointer_cast<Bezier>(*it);
        if (curve && curve->hasTrackLinks()) {
            ret.push_back(curve);
        }
    }

    return ret;
}

void
RotoCurveContext::warnBoundedRippleOnLinkedPoint()
{
    NodePtr node = getNode();
    if (!node) {
        return;
    }
    node->setPersistentMessage(eMessageTypeWarning, tr("A point that follows a track has one offset for all frames, so ripple edit cannot limit an edit of it to some keyframes. The point was left unchanged: set ripple edit to All, or turn it off, to edit it.").toStdString());
    _imp->trackLinkWarningPosted = true;
}

void
RotoCurveContext::noteRippleEditCheck(bool refused)
{
    if (refused) {
        ++_imp->rippleEditsRefused;
    } else {
        ++_imp->rippleEditsAllowed;
    }
}

void
RotoCurveContext::getRippleEditCheckCounts(quint64* refused,
                                           quint64* allowed) const
{
    *refused = _imp->rippleEditsRefused;
    *allowed = _imp->rippleEditsAllowed;
}

void
RotoCurveContext::updateTrackLinks(bool redraw)
{
    const double time = getTimelineCurrentTime();
    std::list<std::string> missing;
    std::list<BezierPtr> curves = getTrackLinkedCurves();
    bool changed = false;
    for (std::list<BezierPtr>::const_iterator it = curves.begin(); it != curves.end(); ++it) {
        changed |= (*it)->refreshTrackLinks(time, &missing);
        if (redraw) {
            (*it)->invalidateContentHash();
            (*it)->invalidatePolygonOrientation();
        }
    }

    NodePtr node = getNode();
    if (node) {
        if (!missing.empty()) {
            std::string message = tr("Control points follow tracks that cannot be found and stay where they last were:").toStdString();
            for (std::list<std::string>::const_iterator it = missing.begin(); it != missing.end(); ++it) {
                message += "\n" + *it;
            }
            node->setPersistentMessage(eMessageTypeWarning, message);
            _imp->trackLinkWarningPosted = true;
        } else if (_imp->trackLinkWarningPosted) {
            node->clearPersistentMessage(false);
            _imp->trackLinkWarningPosted = false;
        }
    }

    if ((redraw || changed) && !curves.empty()) {
        evaluateChange();
        emitRefreshViewerOverlays();
    }
}

void
RotoCurveContext::refreshTrackLinkListeners()
{
    assert(QThread::currentThread() == qApp->thread());

    for (std::list<QMetaObject::Connection>::iterator it = _imp->trackLinkConnections.begin(); it != _imp->trackLinkConnections.end(); ++it) {
        QObject::disconnect(*it);
    }
    _imp->trackLinkConnections.clear();

    std::set<TrackMarker*> markers;
    std::set<TrackerContext*> contexts;
    std::set<Node*> nodes;
    std::list<BezierPtr> curves = getTrackLinkedCurves();
    for (std::list<BezierPtr>::const_iterator it = curves.begin(); it != curves.end(); ++it) {
        BezierCPs points = (*it)->getControlPoints();
        const BezierCPs& feathers = (*it)->getFeatherPoints();
        points.insert(points.end(), feathers.begin(), feathers.end());
        for (BezierCPs::const_iterator itP = points.begin(); itP != points.end(); ++itP) {
            TrackMarkerPtr marker = (*itP)->getLinkedTrack();
            if (!marker || !markers.insert(marker.get()).second) {
                continue;
            }
            std::list<QMetaObject::Connection>& c = _imp->trackLinkConnections;
            KnobDoublePtr centre = marker->getCenterKnob();
            KnobSignalSlotHandlerPtr handler = centre ? centre->getSignalSlotHandler() : KnobSignalSlotHandlerPtr();
            if (handler) {
                KnobSignalSlotHandler* h = handler.get();
                c.push_back(QObject::connect(h, &KnobSignalSlotHandler::valueChanged, this, [this]() { updateTrackLinks(true); }));
                c.push_back(QObject::connect(h, &KnobSignalSlotHandler::keyFrameSet, this, [this]() { updateTrackLinks(true); }));
                c.push_back(QObject::connect(h, &KnobSignalSlotHandler::keyFrameRemoved, this, [this]() { updateTrackLinks(true); }));
                c.push_back(QObject::connect(h, &KnobSignalSlotHandler::keyFrameMoved, this, [this]() { updateTrackLinks(true); }));
                c.push_back(QObject::connect(h, &KnobSignalSlotHandler::multipleKeyFramesSet, this, [this]() { updateTrackLinks(true); }));
                c.push_back(QObject::connect(h, &KnobSignalSlotHandler::multipleKeyFramesRemoved, this, [this]() { updateTrackLinks(true); }));
                c.push_back(QObject::connect(h, &KnobSignalSlotHandler::animationRemoved, this, [this]() { updateTrackLinks(true); }));
                c.push_back(QObject::connect(h, &KnobSignalSlotHandler::derivativeMoved, this, [this]() { updateTrackLinks(true); }));
                c.push_back(QObject::connect(h, &KnobSignalSlotHandler::keyFrameInterpolationChanged, this, [this]() { updateTrackLinks(true); }));
            }
            TrackerContextPtr context = marker->getContext();
            if (context && contexts.insert(context.get()).second) {
                // A removed or restored track changes which links resolve, and what to watch.
                c.push_back(QObject::connect(context.get(), &TrackerContext::trackRemoved, this, [this]() {
                    refreshTrackLinkListeners();
                    updateTrackLinks(true);
                }));
                c.push_back(QObject::connect(context.get(), &TrackerContext::trackInserted, this, [this]() {
                    refreshTrackLinkListeners();
                    updateTrackLinks(true);
                }));
            }
            NodePtr node = context ? context->getNode() : NodePtr();
            if (node && nodes.insert(node.get()).second) {
                c.push_back(QObject::connect(node.get(), &Node::activated, this, [this]() { updateTrackLinks(true); }));
                c.push_back(QObject::connect(node.get(), &Node::deactivated, this, [this]() { updateTrackLinks(true); }));
            }
        }
    }

    updateTrackLinks(false);
}

void
RotoCurveContext::resolveTrackLinks()
{
    NodePtr node = getNode();
    AppInstancePtr app = node ? node->getApp() : AppInstancePtr();
    if (!app) {
        return;
    }
    std::list<BezierPtr> curves = getTrackLinkedCurves();
    for (std::list<BezierPtr>::const_iterator it = curves.begin(); it != curves.end(); ++it) {
        BezierCPs points = (*it)->getControlPoints();
        const BezierCPs& feathers = (*it)->getFeatherPoints();
        points.insert(points.end(), feathers.begin(), feathers.end());
        for (BezierCPs::const_iterator itP = points.begin(); itP != points.end(); ++itP) {
            if (!(*itP)->isLinkedToTrack() || (*itP)->getLinkedTrack()) {
                continue;
            }
            NodePtr tracker = app->getNodeByFullySpecifiedName((*itP)->getTrackLinkTrackerName());
            TrackerContextPtr context = tracker ? tracker->getTrackerContext() : TrackerContextPtr();
            TrackMarkerPtr marker = context ? context->getMarkerByName((*itP)->getTrackLinkTrackName()) : TrackMarkerPtr();
            if (marker) {
                (*itP)->resolveTrackLink(marker);
                (*it)->invalidateContentHash();
            }
        }
    }
    refreshTrackLinkListeners();
}

void
RotoCurveContext::emitRefreshViewerOverlays()
{
    Q_EMIT refreshViewerOverlays();
}

void
RotoCurveContext::emitItemPanelColumnsChanged(const RotoItemPtr& item)
{
    Q_EMIT itemPanelColumnsChanged(item);
}

void
RotoCurveContext::getBeziersKeyframeTimes(std::list<double>* times) const
{
    std::list<RotoDrawableItemPtr> splines = getCurvesByRenderOrder();

    for (std::list<RotoDrawableItemPtr>::iterator it = splines.begin(); it != splines.end(); ++it) {
        std::set<double> splineKeys;
        Bezier* isBezier = dynamic_cast<Bezier*>(it->get());
        if (!isBezier) {
            continue;
        }
        isBezier->getKeyframeTimes(&splineKeys);
        for (std::set<double>::iterator it2 = splineKeys.begin(); it2 != splineKeys.end(); ++it2) {
            times->push_back(*it2);
        }
    }
}

static void
dequeueActionForLayer(RotoLayer* layer,
                      bool* evaluate)
{
    RotoItems items = layer->getItems_mt_safe();

    for (RotoItems::iterator it = items.begin(); it != items.end(); ++it) {
        Bezier* isBezier = dynamic_cast<Bezier*>(it->get());
        RotoLayer* isLayer = dynamic_cast<RotoLayer*>(it->get());
        if (isBezier) {
            *evaluate = *evaluate | isBezier->dequeueGuiActions();
        } else if (isLayer) {
            dequeueActionForLayer(isLayer, evaluate);
        }
    }
}

void
RotoCurveContext::dequeueGuiActions()
{
    bool evaluate = false;
    {
        QMutexLocker l(&_imp->rotoContextMutex);
        if (!_imp->layers.empty()) {
            dequeueActionForLayer(_imp->layers.front().get(), &evaluate);
        }
    }

    if (evaluate) {
        evaluateChange();
    }
}

KnobChoicePtr
RotoCurveContext::getMotionBlurTypeKnob() const
{
#ifdef NATRON_ROTO_ENABLE_MOTION_BLUR

    return _imp->motionBlurTypeKnob.lock();
#else

    return KnobChoicePtr();
#endif
}
void
RotoCurveContext::changeItemScriptName(const std::string& oldFullyQualifiedName,
                                       const std::string& newFullyQUalifiedName)
{
    if (oldFullyQualifiedName == newFullyQUalifiedName) {
        return;
    }
    std::string appID = getNode()->getApp()->getAppIDString();
    std::string nodeName = getNode()->getFullyQualifiedName();
    std::string nodeFullName = appID + "." + nodeName;
    std::string err;
    std::string declStr = nodeFullName + ".roto." + newFullyQUalifiedName + " = " + nodeFullName + ".roto." + oldFullyQualifiedName + "\n";
    std::string delStr = "del " + nodeFullName + ".roto." + oldFullyQualifiedName + "\n";
    std::string script = declStr + delStr;

    if (!appPTR->isBackground()) {
        getNode()->getApp()->printAutoDeclaredVariable(script);
    }
    if (!NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, 0)) {
        getNode()->getApp()->appendToScriptEditor(err);
    }
}

void
RotoCurveContext::removeItemAsPythonField(const RotoItemPtr& item)
{
    RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>(item.get());

    if (isStroke) {
        /// Strokes are unsupported in Python currently
        return;
    }
    std::string appID = getNode()->getApp()->getAppIDString();
    std::string nodeName = getNode()->getFullyQualifiedName();
    std::string nodeFullName = appID + "." + nodeName;
    std::string err;
    std::string script = "del " + nodeFullName + ".roto." + item->getFullyQualifiedName() + "\n";
    if (!appPTR->isBackground()) {
        getNode()->getApp()->printAutoDeclaredVariable(script);
    }
    if (!NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, 0)) {
        getNode()->getApp()->appendToScriptEditor(err);
    }
}
void
RotoCurveContext::declareItemAsPythonField(const RotoItemPtr& item)
{
    std::string appID = getNode()->getApp()->getAppIDString();
    std::string nodeName = getNode()->getFullyQualifiedName();
    std::string nodeFullName = appID + "." + nodeName;
    RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>(item.get());

    if (isStroke) {
        /// Strokes are unsupported in Python currently
        return;
    }
    RotoLayer* isLayer = dynamic_cast<RotoLayer*>(item.get());
    std::string err;
    std::string script = (nodeFullName + ".roto." + item->getFullyQualifiedName() + " = " + nodeFullName + ".roto.getItemByName(\"" + item->getScriptName() + "\")\n");
    if (!appPTR->isBackground()) {
        getNode()->getApp()->printAutoDeclaredVariable(script);
    }
    if (!NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, 0)) {
        getNode()->getApp()->appendToScriptEditor(err);
    }

    if (isLayer) {
        const RotoItems& items = isLayer->getItems();
        for (RotoItems::const_iterator it = items.begin(); it != items.end(); ++it) {
            declareItemAsPythonField(*it);
        }
    }
}

void
RotoCurveContext::declarePythonFields()
{
    for (std::list<RotoLayerPtr>::iterator it = _imp->layers.begin(); it != _imp->layers.end(); ++it) {
        declareItemAsPythonField(*it);
    }
}

namespace {
bool
hasGivenAncestor(const RotoItemPtr& item,
                 const std::set<const RotoItem*>& given)
{
    for (RotoLayerPtr parent = item->getParentLayer(); parent; parent = parent->getParentLayer()) {
        if (given.count(parent.get())) {
            return true;
        }
    }

    return false;
}

void
appendChildSerialization(const RotoItemPtr& item,
                         std::list<Serialization::RotoLayerChildSerialization>* children)
{
    RotoStrokeItemPtr isStroke = std::dynamic_pointer_cast<RotoStrokeItem>(item);
    BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(item);
    RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(item);

    if (!isStroke && !isBezier && !isLayer) {
        return;
    }
    children->push_back(Serialization::RotoLayerChildSerialization());
    Serialization::RotoLayerChildSerialization& child = children->back();
    if (isStroke) {
        child.type = Serialization::eRotoLayerChildTypeStroke;
        isStroke->toSerialization(&child.stroke);
        child.stroke.parentLayerName.clear();
    } else if (isBezier) {
        child.type = Serialization::eRotoLayerChildTypeBezier;
        isBezier->toSerialization(&child.bezier);
        child.bezier.parentLayerName.clear();
    } else {
        child.type = Serialization::eRotoLayerChildTypeLayer;
        isLayer->toSerialization(&child.layer);
        child.layer.parentLayerName.clear();
    }
}

Serialization::RotoItemSerialization&
childItemSerialization(Serialization::RotoLayerChildSerialization& child)
{
    switch (child.type) {
    case Serialization::eRotoLayerChildTypeStroke:
        return child.stroke;
    case Serialization::eRotoLayerChildTypeLayer:
        return child.layer;
    case Serialization::eRotoLayerChildTypeBezier:
    default:
        return child.bezier;
    }
}

// Drops the strokes a geometry host refuses and renames the items so no name is used twice,
// pointing each child at its layer's new name.
void
preparePastedChildren(const RotoCurveContext& context,
                      std::list<Serialization::RotoLayerChildSerialization>* children,
                      const std::string& parentName,
                      bool refuseStrokes,
                      std::map<std::string, std::string>* names,
                      std::set<std::string>* taken,
                      int* droppedStrokes)
{
    for (std::list<Serialization::RotoLayerChildSerialization>::iterator it = children->begin(); it != children->end();) {
        if (refuseStrokes && (it->type == Serialization::eRotoLayerChildTypeStroke)) {
            ++(*droppedStrokes);
            it = children->erase(it);
            continue;
        }
        Serialization::RotoItemSerialization& item = childItemSerialization(*it);
        const std::string original = item.name;
        std::string name = original;
        for (int i = 1; context.getItemByName(name) || taken->count(name); ++i) {
            std::stringstream ss;
            ss << original << "_copy";
            if (i > 1) {
                ss << i;
            }
            name = ss.str();
        }
        taken->insert(name);
        (*names)[original] = name;
        if (item.label.empty() || (item.label == original)) {
            item.label = name;
        }
        item.name = name;
        item.parentLayerName = parentName;
        if (it->type == Serialization::eRotoLayerChildTypeLayer) {
            preparePastedChildren(context, &it->layer.children, name, refuseStrokes, names, taken, droppedStrokes);
        }
        ++it;
    }
}
} // anonymous namespace

void
RotoCurveContext::itemsToSerialization(const std::list<RotoItemPtr>& items,
                                       Serialization::RotoContextSerialization* serialization) const
{
    std::set<const RotoItem*> given;

    for (std::list<RotoItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
        if (*it) {
            given.insert(it->get());
        }
    }
    std::set<const RotoItem*> written;
    for (std::list<RotoItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
        if (!*it || written.count(it->get()) || hasGivenAncestor(*it, given)) {
            continue;
        }
        written.insert(it->get());
        RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(*it);
        if (isLayer && !isLayer->getParentLayer()) {
            std::list<RotoItemPtr> children = isLayer->getItems_mt_safe();
            for (std::list<RotoItemPtr>::const_iterator c = children.begin(); c != children.end(); ++c) {
                appendChildSerialization(*c, &serialization->baseLayer.children);
            }
        } else {
            appendChildSerialization(*it, &serialization->baseLayer.children);
        }
    }
}

std::string
RotoCurveContext::encodeItems(const Serialization::RotoContextSerialization& serialization) const
{
    NodePtr node = getNode();
    Serialization::InlineBlobSink sink;

    return Serialization::encodeRotoYaml(serialization, node ? node->getFullyQualifiedName() : std::string("curves"), sink);
}

Serialization::RotoContextSerialization
RotoCurveContext::decodeItems(const std::string& blob)
{
    try {
        Serialization::NoBlobSource source;

        return Serialization::decodeRotoYaml(blob, source);
    } catch (const std::exception& e) {
        throw std::invalid_argument(std::string("The clipboard does not hold curves: ") + e.what());
    }
}

std::string
RotoCurveContext::serializeItems(const std::list<RotoItemPtr>& items) const
{
    Serialization::RotoContextSerialization serialization;

    itemsToSerialization(items, &serialization);

    return encodeItems(serialization);
}

int
RotoCurveContext::countPastableItems(const std::string& blob,
                                     int* droppedStrokes) const
{
    int dropped = 0;
    int count = 0;

    try {
        Serialization::RotoContextSerialization serialization = decodeItems(blob);
        std::map<std::string, std::string> names;
        std::set<std::string> taken;
        preparePastedChildren(*this, &serialization.baseLayer.children, std::string(), !isRotoPaint(), &names, &taken, &dropped);
        count = (int)serialization.baseLayer.children.size();
    } catch (const std::invalid_argument&) {
    }
    if (droppedStrokes) {
        *droppedStrokes = dropped;
    }

    return count;
}

std::list<RotoItemPtr>
RotoCurveContext::pasteSerialization(const Serialization::RotoContextSerialization& serialization,
                                     const RotoLayerPtr& layer,
                                     std::map<std::string, std::string>* names,
                                     int* droppedStrokes)
{
    assert(QThread::currentThread() == qApp->thread());

    std::list<RotoItemPtr> pasted;
    int dropped = 0;
    RotoLayerPtr target = layer;
    if (!target && !getLayers().empty()) {
        target = getLayers().front();
    }
    if (target) {
        Serialization::RotoLayerSerialization tree = serialization.baseLayer;
        std::set<std::string> taken;
        preparePastedChildren(*this, &tree.children, std::string(), !isRotoPaint(), names, &taken, &dropped);

        RotoCurveContextPtr thisShared = shared_from_this();
        for (std::list<Serialization::RotoLayerChildSerialization>::const_iterator it = tree.children.begin(); it != tree.children.end(); ++it) {
            RotoItemPtr item;
            switch (it->type) {
            case Serialization::eRotoLayerChildTypeBezier: {
                BezierPtr bezier(new Bezier(thisShared, kRotoBezierBaseName, RotoLayerPtr(), false));
                onItemCreated(bezier, true);
                bezier->fromSerialization(it->bezier);
                item = bezier;
                break;
            }
            case Serialization::eRotoLayerChildTypeStroke: {
                RotoStrokeItemPtr stroke(new RotoStrokeItem((RotoStrokeType)it->stroke.brushType, thisShared, kRotoPaintBrushBaseName, RotoLayerPtr()));
                onItemCreated(stroke, true);
                stroke->fromSerialization(it->stroke);
                item = stroke;
                break;
            }
            case Serialization::eRotoLayerChildTypeLayer: {
                RotoLayerPtr copy(new RotoLayer(thisShared, kRotoLayerBaseName, RotoLayerPtr()));
                onLayerCreated(copy);
                copy->fromSerialization(it->layer);
                item = copy;
                break;
            }
            }
            if (item) {
                pasted.push_back(item);
            }
        }
        // Inserted last first at the top, so they keep the text's order.
        {
            RotoTreeRefreshScope scope(shared_from_this());
            for (std::list<RotoItemPtr>::reverse_iterator it = pasted.rbegin(); it != pasted.rend(); ++it) {
                addItem(target, 0, *it, RotoItem::eSelectionReasonOther);
                incrementAge();
            }
        }
        resolveTrackLinks();
    }
    if (droppedStrokes) {
        *droppedStrokes = dropped;
    }

    return pasted;
}

std::list<RotoItemPtr>
RotoCurveContext::pasteItems(const std::string& blob,
                             const RotoLayerPtr& layer,
                             int* droppedStrokes)
{
    Serialization::RotoContextSerialization serialization = decodeItems(blob);
    std::map<std::string, std::string> names;
    std::list<RotoItemPtr> pasted;
    {
        RotoTreeRefreshScope scope(shared_from_this());
        pasted = pasteSerialization(serialization, layer, &names, droppedStrokes);
    }
    if (!pasted.empty()) {
        evaluateChange();
    }

    return pasted;
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_RotoCurveContext.cpp"
