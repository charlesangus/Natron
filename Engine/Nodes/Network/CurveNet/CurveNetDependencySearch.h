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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetDependencySearch_h
#define Engine_Nodes_Network_CurveNet_CurveNetDependencySearch_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Looks for what would close a cycle through a curve node, its self, if self came to depend
 * on a knob dimension or on a node's output.
 *
 * From a dimension it follows its link, the dimensions its expression reads, the metadata it reads,
 * the curve nodes it reads through curveNet(), the network that drives it (CurveNetKnobDrivers),
 * and what the curve node holding it is told to read (CurveNetCookable::appendToldReads()). From a
 * node it follows the knobs whose metadata reads fold into its hash, its inputs, its extra hash
 * sources, everything inside it for a network reached as a whole, and the disabled knobs of the
 * groups around a curve node. Reaching self, selfKnob, or self's network as a whole closes a cycle.
 * A network that drives a dimension, or one holding a node read through curveNet(), is reached as a
 * whole: what it makes may depend on any node in it.
 *
 * Each dimension and node is visited once over all the searches of one object, so a cycle that
 * does not hold self ends the search like any other dead end, and a diamond costs no more than its
 * nodes. After a search finds a cycle, what it left unexpanded is visited again by the next one.
 *
 * Main thread only.
 **/
class CurveNetDependencySearch {
public:
    enum class Closure {
        None,

        /// Reached self or selfKnob, not through a driver or a curveNet() read.
        Self,

        /// Through a dimension self's network drives.
        Driven,

        /// Through a dimension whose expression reads self's network through curveNet().
        CurveNetRead,
    };

    struct Cycle {
        Closure closure = Closure::None;

        /// The dimension that was driven or that reads: null with Self, and for a driven target
        /// that is not a knob's.
        KnobIPtr knob;
        int dimension = -1;

        /// Names what was driven or reads, empty with Self.
        std::string path;

        bool isFound() const { return closure != Closure::None; }
    };

    /// drivers may be null; selfKnob is the knob of self that will read, which may be null.
    CurveNetDependencySearch(const NodePtr& self,
                             const KnobIPtr& selfKnob,
                             const CurveNetKnobDrivers* drivers);

    CurveNetDependencySearch(const CurveNetDependencySearch&) = delete;
    CurveNetDependencySearch& operator=(const CurveNetDependencySearch&) = delete;

    /// Whether self depending on dimension of target (-1 for all) would close a cycle.
    Cycle search(const KnobIPtr& target, int dimension);

    /// Whether self depending on the output of target would close a cycle.
    Cycle searchNode(const NodePtr& target);

    /// Whether self is in a network, which then is what drives and is read.
    bool isInNetwork() const { return bool(_selfNetwork); }

    /// Every dimension the searches reached, whose driver changing may make or break a cycle.
    std::set<CurveNetKnobDrivers::Dimension> takeReached();

    /**
     * @brief The curve nodes outside self's network the searches met driving a dimension or read
     * through curveNet(), in the order met, each once.
     **/
    std::vector<NodePtr> takeForeignDrivers();

    /// Moves when what a curve node is told to read changes. Main thread only.
    static U64 toldReadsGeneration();
    static void noteToldReadsChanged();

private:
    struct Lead {
        KnobIPtr knob;
        int dimension = -1;
        Closure closure = Closure::None;
        std::string path;
    };

    struct NodeToExpand {
        NodePtr node;
        bool isWholeNetwork;
        Lead lead; //< the dimension whose driver or curveNet() read led here, if one did
    };

    Cycle run();
    void reach(const KnobIPtr& knob, int dimension);
    void reach(const NodePtr& node, bool isWholeNetwork, const Lead& lead);
    void meetDriver(const NodePtr& driver);
    void expandDimension(const KnobIPtr& knob, int dimension);
    void expandNode(const NodeToExpand& next);

    const NodePtr _self;
    const NodePtr _selfNetwork;
    const KnobIPtr _selfKnob;
    const CurveNetKnobDrivers* const _drivers;

    std::set<CurveNetKnobDrivers::Dimension> _reached; //< by the searches that found a cycle
    std::set<CurveNetKnobDrivers::Dimension> _dimensions;
    std::set<std::pair<const Node*, bool>> _nodes;
    std::vector<std::pair<KnobIPtr, int>> _dimensionsLeft;
    std::vector<NodeToExpand> _nodesLeft;
    std::set<const Node*> _driversMet;
    std::vector<NodePtr> _foreignDrivers;
    bool _isFound = false;
    Lead _found;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetDependencySearch_h
