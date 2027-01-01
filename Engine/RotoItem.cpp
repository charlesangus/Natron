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

#include "RotoItem.h"

#include <algorithm> // min, max
#include <cassert>
#include <limits>
#include <locale>
#include <mutex>
#include <sstream>
#include <stdexcept>

#include <QLineF>
#include <QDebug>

#include "Engine/AppInstance.h"
#include "Engine/BezierCP.h"
#include "Engine/ContentHasher.h"
#include "Engine/CoonsRegularization.h"
#include "Engine/FeatherPoint.h"
#include "Engine/Format.h"
#include "Engine/GraphEditRecorder.h"
#include "Engine/Hash64.h"
#include "Engine/Image.h"
#include "Engine/ImageParams.h"
#include "Engine/Interpolation.h"
#include "Engine/Node.h"
#include "Engine/RenderStats.h"
#include "Engine/RotoContextPrivate.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoStrokeItem.h"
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


////////////////////////////////////RotoItem////////////////////////////////////


NATRON_NAMESPACE_ANONYMOUS_ENTER

class RotoMetaTypesRegistration
{
public:
    inline RotoMetaTypesRegistration()
    {
        qRegisterMetaType<RotoItem*>("RotoItem");
    }
};

NATRON_NAMESPACE_ANONYMOUS_EXIT


static RotoMetaTypesRegistration registration;
RotoItem::RotoItem(const RotoCurveContextPtr& context,
                   const std::string& name,
                   RotoLayerPtr parent)
    : itemMutex()
    , _imp(new RotoItemPrivate(context, name, parent))
{
}

RotoItem::~RotoItem()
{
}

void
RotoItem::clone(const RotoItem*  other)
{
    QMutexLocker l(&itemMutex);

    _imp->parentLayer = other->_imp->parentLayer;
    _imp->scriptName = other->_imp->scriptName;
    _imp->label = other->_imp->label;
    _imp->globallyActivated = other->_imp->globallyActivated;
    _imp->locked = other->_imp->locked;
}

void
RotoItem::setParentLayer(RotoLayerPtr layer)
{
    ///called on the main-thread only
    assert( QThread::currentThread() == qApp->thread() );

    RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>(this);
    if (isStroke) {
        if (!layer) {
            isStroke->deactivateNodes();
        } else {
            isStroke->activateNodes();
        }
    }

    {
        QMutexLocker l(&itemMutex);
        _imp->parentLayer = layer;
    }
    if (layer) {
        bindKnobsToItem();
    }
}

RotoLayerPtr
RotoItem::getParentLayer() const
{
    QMutexLocker l(&itemMutex);

    return _imp->parentLayer.lock();
}

void
RotoItem::setGloballyActivated_recursive(bool a)
{
    {
        QMutexLocker l(&itemMutex);
        _imp->globallyActivated = a;
        RotoLayer* layer = dynamic_cast<RotoLayer*>(this);
        if (layer) {
            const RotoItems & children = layer->getItems();
            for (RotoItems::const_iterator it = children.begin(); it != children.end(); ++it) {
                (*it)->setGloballyActivated_recursive(a);
            }
        }
    }
}

void
RotoItem::setGloballyActivated(bool a,
                               bool setChildren)
{
    ///called on the main-thread only
    assert( QThread::currentThread() == qApp->thread() );
    if (setChildren) {
        setGloballyActivated_recursive(a);
    } else {
        QMutexLocker l(&itemMutex);
        _imp->globallyActivated = a;
    }
    RotoCurveContextPtr c = _imp->context.lock();
    if (c) {
        RotoDrawableItem* isDrawable = dynamic_cast<RotoDrawableItem*>(this);
        if (isDrawable) {
            isDrawable->invalidateContentHash();
        }
        c->evaluateChange();
        c->onItemGloballyActivatedChanged(shared_from_this());
    }
}

bool
RotoItem::isGloballyActivated() const
{
    QMutexLocker l(&itemMutex);

    return _imp->globallyActivated;
}

static bool
isDeactivated_imp(const RotoLayerPtr& item)
{
    if ( !item->isGloballyActivated() ) {
        return true;
    } else {
        RotoLayerPtr parent = item->getParentLayer();
        if (parent) {
            return isDeactivated_imp(parent);
        }
    }

    return false;
}

bool
RotoItem::isDeactivatedRecursive() const
{
    RotoLayerPtr parent;
    {
        QMutexLocker l(&itemMutex);
        if (!_imp->globallyActivated) {
            return true;
        }
        parent = _imp->parentLayer.lock();
    }

    if (parent) {
        return isDeactivated_imp(parent);
    }

    return false;
}

void
RotoItem::setLocked_recursive(bool locked,
                              RotoItem::SelectionReasonEnum reason)
{
    {
        {
            QMutexLocker m(&itemMutex);
            _imp->locked = locked;
        }
        getContext()->onItemLockedChanged(shared_from_this(), reason);
        RotoLayer* layer = dynamic_cast<RotoLayer*>(this);
        if (layer) {
            const RotoItems & children = layer->getItems();
            for (RotoItems::const_iterator it = children.begin(); it != children.end(); ++it) {
                (*it)->setLocked_recursive(locked, reason);
            }
        }
    }
}

void
RotoItem::setLocked(bool l,
                    bool lockChildren,
                    RotoItem::SelectionReasonEnum reason)
{
    ///called on the main-thread only
    assert( QThread::currentThread() == qApp->thread() );
    if (!lockChildren) {
        {
            QMutexLocker m(&itemMutex);
            _imp->locked = l;
        }
        getContext()->onItemLockedChanged(shared_from_this(), reason);
    } else {
        setLocked_recursive(l, reason);
    }
}

bool
RotoItem::getLocked() const
{
    QMutexLocker l(&itemMutex);

    return _imp->locked;
}

static
bool
isLocked_imp(const RotoLayerPtr& item)
{
    if ( item->getLocked() ) {
        return true;
    } else {
        RotoLayerPtr parent = item->getParentLayer();
        if (parent) {
            return isLocked_imp(parent);
        }
    }

    return false;
}

bool
RotoItem::isLockedRecursive() const
{
    RotoLayerPtr parent;
    {
        QMutexLocker l(&itemMutex);
        if (_imp->locked) {
            return true;
        }
        parent = _imp->parentLayer.lock();
    }

    if (parent) {
        return isLocked_imp(parent);
    } else {
        return false;
    }
}

int
RotoItem::getHierarchyLevel() const
{
    int ret = 0;
    RotoLayerPtr parent;

    {
        QMutexLocker l(&itemMutex);
        parent = _imp->parentLayer.lock();
    }

    while (parent) {
        parent = parent->getParentLayer();
        ++ret;
    }

    return ret;
}

RotoCurveContextPtr
RotoItem::getContext() const
{
    return _imp->context.lock();
}

RotoContextPtr
RotoItem::getPaintContext() const
{
    return std::dynamic_pointer_cast<RotoContext>(_imp->context.lock());
}

bool
RotoItem::setScriptName(const std::string & name)
{
    ///called on the main-thread only
    assert( QThread::currentThread() == qApp->thread() );

    if ( name.empty() ) {
        return false;
    }


    std::string cpy = NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(name);

    if ( cpy.empty() ) {
        return false;
    }

    RotoItemPtr existingItem = getContext()->getItemByName(name);
    if ( existingItem && (existingItem.get() != this) ) {
        return false;
    }

    std::string oldFullName = getFullyQualifiedName();
    bool oldNameEmpty;
    {
        QMutexLocker l(&itemMutex);
        oldNameEmpty = _imp->scriptName.empty();
        _imp->scriptName = cpy;
    }
    std::string newFullName = getFullyQualifiedName();
    RotoCurveContextPtr c = _imp->context.lock();
    if (c) {
        if (!oldNameEmpty) {
            RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>(this);
            ///Strokes are unsupported in Python currently
            if (!isStroke) {
                c->changeItemScriptName(oldFullName, newFullName);
            }
        }
        c->onItemScriptNameChanged( shared_from_this() );
    }

    return true;
}

static void
getScriptNameRecursive(RotoLayer* item,
                       std::string* scriptName)
{
    scriptName->insert(0, ".");
    scriptName->insert( 0, item->getScriptName() );
    RotoLayerPtr parent = item->getParentLayer();
    if (parent) {
        getScriptNameRecursive(parent.get(), scriptName);
    }
}

std::string
RotoItem::getFullyQualifiedName() const
{
    std::string name = getScriptName();
    RotoLayerPtr parent = getParentLayer();

    if (parent) {
        getScriptNameRecursive(parent.get(), &name);
    }

    return name;
}

std::string
RotoItem::getScriptName() const
{
    QMutexLocker l(&itemMutex);

    return _imp->scriptName;
}

std::string
RotoItem::getLabel() const
{
    QMutexLocker l(&itemMutex);

    return _imp->label;
}

void
RotoItem::setLabel(const std::string& label)
{
    {
        QMutexLocker l(&itemMutex);
        _imp->label = label;
    }
    RotoCurveContextPtr c = _imp->context.lock();

    if (c) {
        c->onItemLabelChanged( shared_from_this() );
    }
}

void
RotoItem::restoreSavedState(const std::string& name,
                            const std::string& label,
                            bool activated,
                            const std::string& parentLayerName,
                            bool locked)
{
    {
        QMutexLocker l(&itemMutex);
        _imp->globallyActivated = activated;
        _imp->locked = locked;
        _imp->scriptName = name;
        if (!label.empty()) {
            _imp->label = label;
        } else {
            _imp->label = _imp->scriptName;
        }
        std::locale loc;
        std::string cpy;
        for (std::size_t i = 0; i < _imp->scriptName.size(); ++i) {
            ///Ignore starting digits
            if ( cpy.empty() && std::isdigit(_imp->scriptName[i], loc) ) {
                continue;
            }

            ///Spaces becomes underscores
            if ( std::isspace(_imp->scriptName[i], loc) ) {
                cpy.push_back('_');
            }
            ///Non alpha-numeric characters are not allowed in python
            else if ( (_imp->scriptName[i] == '_') || std::isalnum(_imp->scriptName[i], loc) ) {
                cpy.push_back(_imp->scriptName[i]);
            }
        }
        if ( !cpy.empty() ) {
            _imp->scriptName = cpy;
        } else {
            l.unlock();
            std::string uniqueName = getContext()->generateUniqueName(kRotoBezierBaseName);
            l.relock();
            _imp->scriptName = uniqueName;
        }
    }
    RotoLayerPtr parent = getContext()->getLayerByName(parentLayerName);

    {
        QMutexLocker l(&itemMutex);
        _imp->parentLayer = parent;
    }
}

std::string
RotoItem::getRotoNodeName() const
{
    return getContext()->getRotoNodeName();
}

static RotoItemPtr
getPreviousInLayer(const RotoLayerPtr& layer,
                   const RotoItemConstPtr& item)
{
    RotoItems layerItems = layer->getItems_mt_safe();

    if ( layerItems.empty() ) {
        return RotoItemPtr();
    }
    RotoItems::iterator found = layerItems.end();
    if (item) {
        for (RotoItems::iterator it = layerItems.begin(); it != layerItems.end(); ++it) {
            if (*it == item) {
                found = it;
                break;
            }
        }
        assert( found != layerItems.end() );
    } else {
        found = layerItems.end();
    }

    if ( found != layerItems.end() ) {
        ++found;
        if ( found != layerItems.end() ) {
            return *found;
        }
    }

    //Item was still not found, find in great parent layer
    RotoLayerPtr parentLayer = layer->getParentLayer();
    if (!parentLayer) {
        return RotoItemPtr();
    }
    RotoItems greatParentItems = parentLayer->getItems_mt_safe();

    found = greatParentItems.end();
    for (RotoItems::iterator it = greatParentItems.begin(); it != greatParentItems.end(); ++it) {
        if (*it == layer) {
            found = it;
            break;
        }
    }
    assert( found != greatParentItems.end() );
    RotoItemPtr ret = getPreviousInLayer(parentLayer, layer);
    assert(ret != item);

    return ret;
}

RotoItemPtr
RotoItem::getPreviousItemInLayer() const
{
    RotoLayerPtr layer = getParentLayer();

    if (!layer) {
        return RotoItemPtr();
    }

    return getPreviousInLayer( layer, shared_from_this() );
}

U64
RotoItem::getGeometryGeneration() const
{
    return _imp->contentGeneration.load(std::memory_order_acquire);
}

U64
RotoItem::getLiveContentHash() const
{
    ContentHasher h;

    appendLiveContentHash(h);

    return h.finalize();
}

void
RotoItem::invalidateContentHash()
{
    _imp->contentGeneration.fetch_add(1, std::memory_order_acq_rel);

    // The context's node hashes the items, and marking it marks the paint tree's nodes too.
    RotoCurveContextPtr context = getContext();
    NodePtr node = context ? context->getNode() : NodePtr();
    if (node) {
        node->markHashDirty();
        if (GraphEditRecorder::isActive()) {
            GraphEditRecorder::onRotoChanged(node);
        }
    }
}

namespace {
std::mutex g_contentRehashedHookMutex;
std::function<void(const RotoItem*)> g_contentRehashedHook;
} // anonymous namespace

void
RotoItem::setContentRehashedHookForTests(const std::function<void(const RotoItem*)>& hook)
{
    std::lock_guard<std::mutex> lock(g_contentRehashedHookMutex);
    g_contentRehashedHook = hook;
}

void
RotoItem::notifyContentRehashedForTests() const
{
    std::function<void(const RotoItem*)> hook;
    {
        std::lock_guard<std::mutex> lock(g_contentRehashedHookMutex);
        hook = g_contentRehashedHook;
    }
    if (hook) {
        hook(this);
    }
}

const std::list<KnobIPtr>&
RotoItem::getKnobs() const
{
    static const std::list<KnobIPtr> none;

    return none;
}

void
RotoItem::bindKnobsToItem()
{
    const std::weak_ptr<KnobItemOwner> owner = std::weak_ptr<RotoItem>(weak_from_this());
    const std::list<KnobIPtr>& knobs = getKnobs();
    for (std::list<KnobIPtr>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        if (KnobHelper* const helper = dynamic_cast<KnobHelper*>(it->get())) {
            helper->setItemOwner(owner);
        }
    }
}

NodePtr
RotoItem::getItemNode() const
{
    const RotoCurveContextPtr context = getContext();

    return context ? context->getNode() : NodePtr();
}

bool
RotoItem::isItemInNode() const
{
    const RotoCurveContextPtr context = getContext();
    const RotoLayerPtr base = context ? context->getBaseLayer() : RotoLayerPtr();
    if (!base) {
        return false;
    }
    if (base.get() == this) {
        return true;
    }
    for (RotoLayerPtr layer = getParentLayer(); layer; layer = layer->getParentLayer()) {
        if (layer == base) {
            return true;
        }
    }

    return false;
}

std::string
RotoItem::getItemPath() const
{
    return getFullyQualifiedName();
}

std::vector<KnobIPtr>
RotoItem::getItemKnobs() const
{
    const std::list<KnobIPtr>& knobs = getKnobs();

    return std::vector<KnobIPtr>(knobs.begin(), knobs.end());
}

KnobIPtr
RotoItem::getKnobByName(const std::string& name) const
{
    const std::list<KnobIPtr>& knobs = getKnobs();
    for (std::list<KnobIPtr>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        if ((*it)->getName() == name) {
            return *it;
        }
    }

    return KnobIPtr();
}

U64
RotoItem::getContentHash() const
{
    const U64 generation = _imp->contentGeneration.load(std::memory_order_acquire);
    U64 geometry = 0;
    {
        QMutexLocker k(&_imp->contentHashMutex);
        if (_imp->geometryHashValid && (_imp->geometryHashGeneration == generation)) {
            geometry = _imp->geometryHash;
        }
    }
    if (geometry == 0) {
        ContentHasher g;
        appendGeometryContentHash(g);
        geometry = g.finalize();
        notifyContentRehashedForTests();

        QMutexLocker k(&_imp->contentHashMutex);
        if (!_imp->geometryHashValid || (_imp->geometryHashGeneration <= generation)) {
            _imp->geometryHash = geometry;
            _imp->geometryHashGeneration = generation;
            _imp->geometryHashValid = true;
        }
    }

    ContentHasher h;
    h.appendU64(geometry);
    appendLiveContentHash(h);

    return h.finalize();
}

void
RotoItem::appendGeometryContentHash(ContentHasher& /*h*/) const
{
}

void
RotoItem::appendLiveContentHash(ContentHasher& h) const
{
    // Recursive so that the hash of a lone item, as folded by its internal nodes, still sees
    // a deactivated ancestor layer.
    h.appendBool(isDeactivatedRecursive());
    // An item is drawn through its ancestor layers' transforms.
    for (RotoLayerPtr layer = getParentLayer(); layer; layer = layer->getParentLayer()) {
        layer->appendTransformContentHash(h);
    }
}

NATRON_NAMESPACE_EXIT
