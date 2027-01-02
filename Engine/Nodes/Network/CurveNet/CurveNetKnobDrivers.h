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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetKnobDrivers_h
#define Engine_Nodes_Network_CurveNet_CurveNetKnobDrivers_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#include <QObject>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExportTarget.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Which curve node drives which knob dimension, or other CurveNetExportTarget, of a project.
 * AppInstance owns one. It only
 * records the relation, so that a dependency cycle through it can be found: it sets no value and
 * folds nothing into a hash.
 *
 * Declaring
 *  - A driving node declares all it drives at once with setDriven(), again whenever that changes,
 *    and after a load: nothing here is saved.
 *  - A dimension has one driver, the last to declare it. The one it replaced does not get it back
 *    by itself when the new one lets go.
 *  - Declare before making the knob return the curve's value or fold its hash. Subscribers are
 *    told before setDriven() returns, and one that reads the knob has dropped its dependency on it
 *    by then, so the cycle never exists.
 *
 * Lifetime
 *  - Knobs, targets' objects and nodes are held weakly. An entry goes when its target or its driver
 *    is destroyed.
 *  - A deleted parameter counts as destroyed even while something still holds its knob. Subscribers
 *    are told from the event loop, once its node no longer has it. Undoing the deletion creates
 *    another knob, which the driver has to declare.
 *  - While the driver, or the node the knob belongs to, is deleted but can still be restored, the
 *    entry stays and getDriver() returns null. Undoing the deletion brings it back.
 *
 * Cost: a knob knows nothing of this, so one that is not driven pays nothing. getDriver() is one
 * test while nothing is driven and one search among the driven dimensions otherwise.
 *
 * Main thread only: elsewhere setDriven() and subscribe() do nothing and getDriver() returns null.
 **/
class CurveNetKnobDrivers {
public:
    /// The address identifies the knob or object and must not be dereferenced: it may be gone.
    typedef CurveNetExportTarget::Identity Dimension;

    /// Told of the dimensions whose getDriver() changed, once every change is made. May declare,
    /// subscribe and drop subscriptions.
    typedef std::function<void(const std::vector<Dimension>& changed)> Callback;

    /// Keeps a callback registered. It may outlive the registry.
    typedef std::shared_ptr<const Callback> Subscription;

    CurveNetKnobDrivers();

    ~CurveNetKnobDrivers();

    CurveNetKnobDrivers(const CurveNetKnobDrivers&) = delete;
    CurveNetKnobDrivers& operator=(const CurveNetKnobDrivers&) = delete;

    /**
     * @brief Makes dimensions exactly what node drives; an empty list lets go of everything. A
     * dimension of -1 stands for all of the knob's. Null knobs and dimensions a knob does not have
     * are left out.
     **/
    void setDriven(const NodePtr& node, const std::vector<std::pair<KnobIPtr, int>>& dimensions);

    /// setDriven() of targets of any kind. Null and invalid targets are left out.
    void setDrivenTargets(const NodePtr& node, const std::vector<CurveNetExportTargetPtr>& targets);

    /**
     * @brief The node driving a dimension of knob, or null.
     **/
    NodePtr getDriver(const KnobI& knob, int dimension) const WARN_UNUSED_RETURN;

    /// The node driving a target, or null.
    NodePtr getDriver(const Dimension& target) const WARN_UNUSED_RETURN;

    /**
     * @brief The targets of owner that are not knob dimensions and have a driver, which depending
     * on owner's output depends on too.
     **/
    std::vector<CurveNetExportTargetPtr> getDrivenParts(const Node& owner) const WARN_UNUSED_RETURN;

    /**
     * @brief How many entries there are, those of deleted nodes that can be restored included.
     **/
    std::size_t size() const WARN_UNUSED_RETURN
    {
        return _entries.size();
    }

    /**
     * @brief Calls callback on every change for as long as the returned object is kept.
     **/
    Subscription subscribe(const Callback& callback) WARN_UNUSED_RETURN;

private:
    struct Entry {
        CurveNetExportTargetPtr target;
        NodeWPtr driver;
        bool isActive = false; //< whether getDriver() returned the driver when last announced
        QMetaObject::Connection knobDestroyed;
    };

    struct WatchedNode {
        NodeWPtr node;
        std::vector<QMetaObject::Connection> connections;
    };

    static NodePtr activeDriver(const Entry& entry);
    std::map<Dimension, Entry>::iterator erase(std::map<Dimension, Entry>::iterator it);
    void watchNodes();
    void update();
    void notify(const std::vector<Dimension>& changed);

    std::map<Dimension, Entry> _entries;
    std::map<const Node*, WatchedNode> _watched;
    std::vector<std::weak_ptr<const Callback>> _callbacks;

    // Receives what is connected, so that nothing arrives once this is destroyed.
    QObject _context;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetKnobDrivers_h
