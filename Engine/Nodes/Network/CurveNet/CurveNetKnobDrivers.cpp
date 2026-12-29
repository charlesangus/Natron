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

#include "CurveNetKnobDrivers.h"

#include <algorithm>

#include <QCoreApplication>
#include <QThread>

#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/Node.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

bool
isMainThread()
{
    return QThread::currentThread() == qApp->thread();
}

bool
isInProject(const Node& node)
{
    return node.isActivated() && !node.isBeingDestroyed();
}

void
appendChanged(std::vector<CurveNetKnobDrivers::Dimension>* changed,
              const CurveNetExportTarget& target)
{
    const CurveNetKnobDrivers::Dimension identity = target.getIdentity();
    const CurveNetKnobDrivers::Dimension group = target.getGroupIdentity();
    changed->push_back(identity);
    if (group != identity) {
        changed->push_back(group);
    }
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

CurveNetKnobDrivers::CurveNetKnobDrivers()
{
}

CurveNetKnobDrivers::~CurveNetKnobDrivers()
{
}

NodePtr
CurveNetKnobDrivers::activeDriver(const Entry& entry)
{
    const NodePtr driver = entry.driver.lock();
    if (!entry.target || entry.target->isGone() || !driver || !isInProject(*driver)) {
        return NodePtr();
    }
    const NodePtr owner = entry.target->getOwnerNode();

    return (!owner || isInProject(*owner)) ? driver : NodePtr();
}

NodePtr
CurveNetKnobDrivers::getDriver(const KnobI& knob,
                               int dimension) const
{
    return getDriver(Dimension(&knob, dimension));
}

NodePtr
CurveNetKnobDrivers::getDriver(const Dimension& target) const
{
    if (_entries.empty() || !isMainThread()) {
        return NodePtr();
    }
    const std::map<Dimension, Entry>::const_iterator found = _entries.find(target);

    // An entry whose target is gone belongs to an earlier object at this address.
    return (found != _entries.end()) ? activeDriver(found->second) : NodePtr();
}

std::vector<CurveNetExportTargetPtr>
CurveNetKnobDrivers::getDrivenParts(const Node& owner) const
{
    std::vector<CurveNetExportTargetPtr> parts;
    if (_entries.empty() || !isMainThread()) {
        return parts;
    }
    for (const std::pair<const Dimension, Entry>& entry : _entries) {
        int dimension = 0;
        const CurveNetExportTargetPtr& target = entry.second.target;
        if (target->getKnob(&dimension) || !activeDriver(entry.second)) {
            continue;
        }
        if (target->getOwnerNode().get() == &owner) {
            parts.push_back(target);
        }
    }

    return parts;
}

void
CurveNetKnobDrivers::setDriven(const NodePtr& node,
                               const std::vector<std::pair<KnobIPtr, int>>& dimensions)
{
    std::vector<CurveNetExportTargetPtr> targets;
    for (const std::pair<KnobIPtr, int>& dimension : dimensions) {
        const KnobIPtr& knob = dimension.first;
        if (!knob) {
            continue;
        }
        for (int i = 0, n = knob->getDimension(); i < n; ++i) {
            if ((dimension.second == -1) || (dimension.second == i)) {
                targets.push_back(CurveNetExportTarget::ofKnob(knob, i));
            }
        }
    }
    setDrivenTargets(node, targets);
}

void
CurveNetKnobDrivers::setDrivenTargets(const NodePtr& node,
                                      const std::vector<CurveNetExportTargetPtr>& targets)
{
    if (!node || !isMainThread()) {
        return;
    }
    std::map<Dimension, CurveNetExportTargetPtr> wanted;
    for (const CurveNetExportTargetPtr& target : targets) {
        if (target && !target->isGone() && target->isValid()) {
            wanted[target->getIdentity()] = target;
        }
    }

    std::vector<Dimension> changed;
    for (std::map<Dimension, Entry>::iterator it = _entries.begin(); it != _entries.end();) {
        if ((it->second.driver.lock() == node) && (wanted.count(it->first) == 0)) {
            if (it->second.isActive) {
                appendChanged(&changed, *it->second.target);
            }
            it = erase(it);
        } else {
            ++it;
        }
    }
    for (const std::pair<const Dimension, CurveNetExportTargetPtr>& dimension : wanted) {
        const CurveNetExportTargetPtr& target = dimension.second;
        std::map<Dimension, Entry>::iterator found = _entries.find(dimension.first);
        if ((found != _entries.end()) && found->second.target->isSameAs(*target) && (found->second.driver.lock() == node)) {
            continue;
        }
        const bool wasActive = (found != _entries.end()) && found->second.isActive;
        if (found != _entries.end()) {
            erase(found);
        }
        Entry entry;
        entry.target = target;
        entry.driver = node;
        entry.isActive = bool(activeDriver(entry));
        // Queued, because the node still lists a parameter while its handler is destroyed, and a
        // subscriber would find it by name.
        if (QObject* const lifetime = target->getLifetimeObject()) {
            entry.knobDestroyed = QObject::connect(lifetime, &QObject::destroyed, &_context, [this]() { update(); }, Qt::QueuedConnection);
        }
        if (entry.isActive || wasActive) {
            appendChanged(&changed, *target);
        }
        _entries[dimension.first] = entry;
    }
    watchNodes();
    notify(changed);
}

std::map<CurveNetKnobDrivers::Dimension, CurveNetKnobDrivers::Entry>::iterator
CurveNetKnobDrivers::erase(std::map<Dimension, Entry>::iterator it)
{
    QObject::disconnect(it->second.knobDestroyed);

    return _entries.erase(it);
}

void
CurveNetKnobDrivers::watchNodes()
{
    std::map<const Node*, NodePtr> needed;
    for (const std::pair<const Dimension, Entry>& entry : _entries) {
        for (const NodePtr& node : { entry.second.driver.lock(), entry.second.target->getOwnerNode() }) {
            if (node) {
                needed[node.get()] = node;
            }
        }
    }
    for (std::map<const Node*, WatchedNode>::iterator it = _watched.begin(); it != _watched.end();) {
        const std::map<const Node*, NodePtr>::const_iterator found = needed.find(it->first);
        if ((found != needed.end()) && (it->second.node.lock() == found->second)) {
            ++it;
            continue;
        }
        for (const QMetaObject::Connection& connection : it->second.connections) {
            QObject::disconnect(connection);
        }
        it = _watched.erase(it);
    }
    for (const std::pair<const Node* const, NodePtr>& node : needed) {
        WatchedNode& watched = _watched[node.first];
        if (!watched.connections.empty()) {
            continue;
        }
        watched.node = node.second;
        // linksChanged() follows every deletion of a node and every undo of one, whereas
        // deactivated() is left out for some. A group's own reach the nodes inside it.
        watched.connections.push_back(QObject::connect(node.first, &Node::linksChanged, &_context, [this]() { update(); }));
        watched.connections.push_back(QObject::connect(node.first, &QObject::destroyed, &_context, [this]() { update(); }));
    }
}

void
CurveNetKnobDrivers::update()
{
    std::vector<Dimension> changed;
    bool erased = false;
    for (std::map<Dimension, Entry>::iterator it = _entries.begin(); it != _entries.end();) {
        Entry& entry = it->second;
        const bool isActive = bool(activeDriver(entry));
        if (isActive != entry.isActive) {
            appendChanged(&changed, *entry.target);
            entry.isActive = isActive;
        }
        if (entry.target->isGone() || entry.driver.expired()) {
            it = erase(it);
            erased = true;
        } else {
            ++it;
        }
    }
    if (erased) {
        watchNodes();
    }
    notify(changed);
}

CurveNetKnobDrivers::Subscription
CurveNetKnobDrivers::subscribe(const Callback& callback)
{
    if (!callback || !isMainThread()) {
        return Subscription();
    }
    _callbacks.erase(std::remove_if(_callbacks.begin(), _callbacks.end(), [](const std::weak_ptr<const Callback>& weak) { return weak.expired(); }), _callbacks.end());
    const Subscription subscription = std::make_shared<const Callback>(callback);
    _callbacks.push_back(subscription);

    return subscription;
}

void
CurveNetKnobDrivers::notify(const std::vector<Dimension>& changed)
{
    if (changed.empty()) {
        return;
    }
    // A callback may subscribe or drop subscriptions.
    const std::vector<std::weak_ptr<const Callback>> callbacks = _callbacks;
    for (const std::weak_ptr<const Callback>& weak : callbacks) {
        if (const Subscription callback = weak.lock()) {
            (*callback)(changed);
        }
    }
}

NATRON_NAMESPACE_EXIT
