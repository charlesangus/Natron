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

#include "RotoLayer.h"

#include <algorithm> // min, max
#include <sstream>
#include <locale>
#include <limits>
#include <cassert>
#include <stdexcept>

#include <QLineF>
#include <QDebug>

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/ContentHasher.h"
#include "Engine/CoonsRegularization.h"
#include "Engine/FeatherPoint.h"
#include "Engine/Format.h"
#include "Engine/Hash64.h"
#include "Engine/Image.h"
#include "Engine/ImageParams.h"
#include "Engine/Interpolation.h"
#include "Engine/RenderStats.h"
#include "Engine/RotoContextPrivate.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/RotoWorkCounters.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/Transform.h"
#include "Engine/ViewerInstance.h"

#define kBlurCImgParamSize "size"

#define kTransformParamTranslate "translate"
#define kTransformParamRotate "rotate"
#define kTransformParamScale "scale"
#define kTransformParamUniform "uniform"
#define kTransformParamSkewX "skewX"
#define kTransformParamSkewY "skewY"
#define kTransformParamSkewOrder "skewOrder"
#define kTransformParamCenter "center"
#define kTransformParamFilter "filter"
#define kTransformParamResetCenter "resetCenter"
#define kTransformParamBlackOutside "black_outside"

//This will enable correct evaluation of beziers
//#define ROTO_USE_MESH_PATTERN_ONLY

// The number of pressure levels is 256 on an old Wacom Graphire 4, and 512 on an entry-level Wacom Bamboo
// 512 should be OK, see:
// http://www.davidrevoy.com/article182/calibrating-wacom-stylus-pressure-on-krita
#define ROTO_PRESSURE_LEVELS 512

#ifndef M_PI
#define M_PI        3.14159265358979323846264338327950288   /* pi             */
#endif

NATRON_NAMESPACE_ENTER

namespace {

// Adds the drawables whose link in the render tree changes when the item at position is put
// there or taken away: the item and the nearest drawable before it. Returns false when they may
// not be all: the item is a layer, or a layer before it whose bottom drawables link to it.
bool
findRelinkedDrawables(const RotoItems& items,
                      RotoItems::const_iterator position,
                      std::list<RotoDrawableItemPtr>* relinked)
{
    RotoDrawableItemPtr isDrawable = std::dynamic_pointer_cast<RotoDrawableItem>(*position);

    if (!isDrawable) {
        return false;
    }
    relinked->push_back(isDrawable);
    if (position == items.begin()) {
        return true;
    }
    --position;
    RotoDrawableItemPtr above = std::dynamic_pointer_cast<RotoDrawableItem>(*position);
    if (!above) {
        return false;
    }
    relinked->push_back(above);

    return true;
}

} // namespace

////////////////////////////////////Layer////////////////////////////////////

RotoLayer::RotoLayer(const RotoCurveContextPtr& context,
                     const std::string& n,
                     const RotoLayerPtr& parent)
    : RotoItem(context, n, parent)
    , _imp(new RotoLayerPrivate())
{
    for (std::list<KnobIPtr>::const_iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        KnobSignalSlotHandler* handler = (*it)->getSignalSlotHandler().get();
        if (!handler) {
            continue;
        }
        QObject::connect(handler, &KnobSignalSlotHandler::valueChanged, this, [this](ViewSpec, int, int) {
            onTransformKnobChanged();
        });
    }
}

void
RotoLayer::onTransformKnobChanged()
{
    // The layer's children hash their ancestors' transforms, so marking the node dirty is enough.
    invalidateContentHash();
    RotoCurveContextPtr context = getContext();
    if (context) {
        context->emitRefreshViewerOverlays();
    }
}

const std::list<KnobIPtr>&
RotoLayer::getKnobs() const
{
    return _imp->knobs;
}

void
RotoLayer::getLocalTransformAtTime(double time,
                                   Transform::Matrix3x3* matrix) const
{
    _imp->transform.getMatrixAtTime(time, matrix);
}

void
RotoLayer::getTransformAtTime(double time,
                              Transform::Matrix3x3* matrix) const
{
    *matrix = Transform::Matrix3x3(1, 0, 0, 0, 1, 0, 0, 0, 1);
    RotoCurveContextPtr context = getContext();
    if (!context || !context->layersOwnTransforms()) {
        return;
    }
    getLocalTransformAtTime(time, matrix);
    for (RotoLayerPtr layer = getParentLayer(); layer; layer = layer->getParentLayer()) {
        Transform::Matrix3x3 parent;
        layer->getLocalTransformAtTime(time, &parent);
        *matrix = Transform::matMul(parent, *matrix);
    }
}

U64
RotoLayer::getKnobsGeneration() const
{
    return _imp->knobsGeneration->load(std::memory_order_acquire);
}

bool
RotoLayer::transformFollowsKnobsContent(U64 knobsGeneration) const
{
    assert(QThread::currentThread() == qApp->thread());

    return _imp->transformFollows.get(_imp->transform, knobsGeneration);
}

void
RotoLayer::appendTransformContentHash(ContentHasher& h) const
{
    for (std::list<KnobIPtr>::const_iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        h.appendU64((*it)->getContentHash());
    }
}

RotoLayer::~RotoLayer()
{
}

void
RotoLayer::clone(const RotoItem* other)
{
    RotoItem::clone(other);
    const RotoLayer* isOtherLayer = dynamic_cast<const RotoLayer*>(other);

    if (!isOtherLayer) {
        return;
    }
    for (std::list<KnobIPtr>::iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        KnobIPtr otherKnob = isOtherLayer->getKnobByName((*it)->getName());
        if (otherKnob) {
            (*it)->clone(otherKnob);
        }
    }
    for (std::list<KnobIPtr>::const_iterator it = _imp->hostKnobs.begin(); it != _imp->hostKnobs.end(); ++it) {
        KnobIPtr otherKnob = isOtherLayer->getHostKnobByName((*it)->getName());
        if (otherKnob) {
            (*it)->clone(otherKnob);
        }
    }
    RotoLayerPtr this_shared = std::dynamic_pointer_cast<RotoLayer>( shared_from_this() );
    assert(this_shared);

    // Built without itemMutex held: creating and attaching a copy's nodes hashes them, and that
    // reads whether this layer is activated, which takes itemMutex.
    RotoItems copies;
    std::list<RotoLayerPtr> layers;
    const RotoItems otherItems = isOtherLayer->getItems_mt_safe();
    for (RotoItems::const_iterator it = otherItems.begin(); it != otherItems.end(); ++it) {
        RotoLayerPtr isLayer = std::dynamic_pointer_cast<RotoLayer>(*it);
        BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(*it);
        RotoStrokeItemPtr isStroke = std::dynamic_pointer_cast<RotoStrokeItem>(*it);
        if (isBezier) {
            // clone() needs the copy owned by a shared_ptr, so it runs after construction.
            BezierPtr copy(new Bezier(getContext(), isBezier->getScriptName(), RotoLayerPtr(), false));
            getContext()->onItemCreated(copy, true);
            copy->clone(isBezier.get());
            copy->setParentLayer(this_shared);
            copies.push_back(copy);
        } else if (isStroke) {
            RotoStrokeItemPtr copy(new RotoStrokeItem(isStroke->getBrushType(), getContext(), isStroke->getScriptName(), RotoLayerPtr()));
            getContext()->onItemCreated(copy, true);
            copy->clone(isStroke.get());
            copy->setParentLayer(this_shared);
            copies.push_back(copy);
        } else {
            assert(isLayer);
            if (isLayer) {
                // clone() needs the copy owned by a shared_ptr, so it runs after construction.
                RotoLayerPtr copy(new RotoLayer(getContext(), isLayer->getScriptName(), RotoLayerPtr()));
                getContext()->onLayerCreated(copy);
                copy->clone(isLayer.get());
                copy->setParentLayer(this_shared);
                copies.push_back(copy);
                layers.push_back(copy);
            }
        }
    }

    {
        QMutexLocker l(&itemMutex);
        _imp->swapItems(copies);
    }
    {
        RotoCurveContextPtr context = getContext();
        const RotoItems& items = _imp->items;
        for (RotoItems::const_iterator it = copies.begin(); it != copies.end(); ++it) {
            context->onLayerItemRemoved(this, *it);
        }
        for (RotoItems::const_iterator it = items.begin(); it != items.end(); ++it) {
            context->onLayerItemAdded(this, *it);
        }
    }
    for (std::list<RotoLayerPtr>::const_iterator it = layers.begin(); it != layers.end(); ++it) {
        getContext()->addLayer(*it);
    }
    // The children are hashed in order.
    invalidateContentHash();
}

void
RotoLayer::addItem(const RotoItemPtr & item,
                   bool declareToPython )
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    RotoLayerPtr parentLayer = item->getParentLayer();
    if (parentLayer) {
        parentLayer->removeItem(item);
    }

    item->setParentLayer( std::dynamic_pointer_cast<RotoLayer>( shared_from_this() ) );
    std::list<RotoDrawableItemPtr> relinked;
    bool local;
    {
        QMutexLocker l(&itemMutex);
        _imp->appendItem(item);
        local = findRelinkedDrawables(_imp->items, _imp->findItem(item.get()), &relinked);
    }
    getContext()->onLayerItemAdded(this, item);
    if (declareToPython) {
        getContext()->declareItemAsPythonField(item);
    }
    // The children are hashed in order.
    invalidateContentHash();
    if (local) {
        getContext()->onStructureChangedLocally(relinked);
    } else {
        getContext()->onStructureChanged();
    }
    getContext()->onItemsChanged();
}

void
RotoLayer::insertItem(const RotoItemPtr & item,
                      int index)
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    assert(index >= 0);

    RotoLayerPtr parentLayer = item->getParentLayer();
    if ( parentLayer && (parentLayer.get() != this) ) {
        parentLayer->removeItem(item);
    }

    std::list<RotoDrawableItemPtr> relinked;
    bool local = false;
    {
        QMutexLocker l(&itemMutex);
        if (parentLayer.get() != this) {
            item->setParentLayer( std::dynamic_pointer_cast<RotoLayer>( shared_from_this() ) );
        } else {
            RotoItems::iterator found = _imp->findItem(item.get());
            if ( found != _imp->items.end() ) {
                _imp->eraseItem(found);
            }
        }
        RotoItems::iterator it = _imp->items.begin();
        if ( index >= (int)_imp->items.size() ) {
            it = _imp->items.end();
        } else {
            std::advance(it, index);
        }
        ///insert before the iterator
        _imp->insertItemBefore(it, item);
        // A move within this layer also relinks the items around its old place.
        if (parentLayer.get() != this) {
            local = findRelinkedDrawables(_imp->items, _imp->findItem(item.get()), &relinked);
        }
    }
    getContext()->onLayerItemAdded(this, item);
    invalidateContentHash();
    getContext()->declareItemAsPythonField(item);
    if (local) {
        getContext()->onStructureChangedLocally(relinked);
    } else {
        getContext()->onStructureChanged();
    }
    getContext()->onItemsChanged();
}

void
RotoLayer::removeItem(const RotoItemPtr& item)
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    bool removed = false;
    std::list<RotoDrawableItemPtr> relinked;
    bool local = false;
    {
        QMutexLocker l(&itemMutex);
        if (_imp->findItem(item.get()) != _imp->items.end()) {
            l.unlock();
            getContext()->removeItemAsPythonField(item);
            l.relock();
            RotoItems::iterator found = _imp->findItem(item.get());
            if (found != _imp->items.end()) {
                local = findRelinkedDrawables(_imp->items, found, &relinked);
                _imp->eraseItem(found);
                removed = true;
            }
        }
    }
    if (removed) {
        getContext()->onLayerItemRemoved(this, item);
    }
    item->setParentLayer( RotoLayerPtr() );
    invalidateContentHash();
    RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>( item.get() );
    if (isStroke) {
        isStroke->disconnectNodes();
    }
    if (local) {
        getContext()->onStructureChangedLocally(relinked);
    } else {
        getContext()->onStructureChanged();
    }
    getContext()->onItemsChanged();
}

int
RotoLayer::getChildIndex(const RotoItemPtr & item) const
{
    QMutexLocker l(&itemMutex);
    int i = 0;

    for (RotoItems::iterator it = _imp->items.begin(); it != _imp->items.end(); ++it, ++i) {
        if (*it == item) {
            return i;
        }
    }

    return -1;
}

const RotoItems &
RotoLayer::getItems() const
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->items;
}

RotoDrawableItem*
RotoLayer::findDrawableBelow(const RotoItem* item) const
{
    QMutexLocker l(&itemMutex);
    RotoItems::iterator it = _imp->findItem(item);

    if (it == _imp->items.end()) {
        return 0;
    }
    for (++it; it != _imp->items.end(); ++it) {
        RotoWorkCounters::add(RotoWorkCounters::eCounterPreviousItemsVisited);
        RotoDrawableItem* isDrawable = dynamic_cast<RotoDrawableItem*>(it->get());
        if (isDrawable) {
            return isDrawable;
        }
    }

    return 0;
}

RotoItemPtr
RotoLayer::getItemBelow(const RotoItem* item) const
{
    QMutexLocker l(&itemMutex);
    RotoItems::iterator it = _imp->findItem(item);

    if (it == _imp->items.end()) {
        return RotoItemPtr();
    }
    ++it;

    return (it == _imp->items.end()) ? RotoItemPtr() : *it;
}

bool
RotoLayer::hasItems_mt_safe() const
{
    QMutexLocker l(&itemMutex);

    return !_imp->items.empty();
}

RotoItems
RotoLayer::getItems_mt_safe() const
{
    QMutexLocker l(&itemMutex);

    RotoWorkCounters::add(RotoWorkCounters::eCounterLayerItemListCopies);
    RotoWorkCounters::add(RotoWorkCounters::eCounterLayerItemsCopied, _imp->items.size());

    return _imp->items;
}

void
RotoLayer::addHostKnob(const KnobIPtr& knob)
{
    if (!knob) {
        return;
    }
    _imp->hostKnobs.push_back(knob);
    KnobSignalSlotHandlerPtr handler = knob->getSignalSlotHandler();
    if (handler) {
        QObject::connect(handler.get(), &KnobSignalSlotHandler::valueChanged, this, [this](ViewSpec, int, int) {
            RotoCurveContextPtr context = getContext();
            if (context) {
                context->evaluateChange();
            }
        });
    }
}

const std::list<KnobIPtr>&
RotoLayer::getHostKnobs() const
{
    return _imp->hostKnobs;
}

KnobIPtr
RotoLayer::getHostKnobByName(const std::string& name) const
{
    for (std::list<KnobIPtr>::const_iterator it = _imp->hostKnobs.begin(); it != _imp->hostKnobs.end(); ++it) {
        if ((*it)->getName() == name) {
            return *it;
        }
    }

    return KnobIPtr();
}

void
RotoLayer::appendLiveContentHash(ContentHasher& h) const
{
    appendLiveContentHashWithout(h, nullptr);
}

U64
RotoLayer::getContentHashWithout(const RotoItem* skipped) const
{
    ContentHasher h;

    appendGeometryContentHash(h);
    appendLiveContentHashWithout(h, skipped);

    return h.finalize();
}

void
RotoLayer::appendLiveContentHashWithout(ContentHasher& h,
                                        const RotoItem* skipped) const
{
    RotoItem::appendLiveContentHash(h);
    appendTransformContentHash(h);

    for (std::list<KnobIPtr>::const_iterator it = _imp->hostKnobs.begin(); it != _imp->hostKnobs.end(); ++it) {
        if ((*it)->isRenderHashed()) {
            h.appendU64((*it)->getContentHash());
        }
    }

    // Children render in reverse list order, so the order is part of the content. Every shape's
    // own paint node holds an empty context that is rehashed whenever the tree changes, so the
    // empty case skips the copy.
    RotoItems items;
    if (hasItems_mt_safe()) {
        items = getItems_mt_safe();
    }
    h.appendU64(items.size() - std::size_t(std::count_if(items.begin(), items.end(), [skipped](const RotoItemPtr& item) { return item.get() == skipped; })));
    for (RotoItems::const_iterator it = items.begin(); it != items.end(); ++it) {
        if (it->get() != skipped) {
            h.appendU64((*it)->getContentHash());
        }
    }
}

NATRON_NAMESPACE_EXIT
