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

#include "PyroMicrosolverNode.h"

#include <QtCore/QCoreApplication>

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Pyro/PyroMerge.h"

NATRON_NAMESPACE_ENTER

PyroMicrosolverNode::PyroMicrosolverNode(NodePtr node)
    : NativeEffectBase(node)
{
}

PyroMicrosolverNode::~PyroMicrosolverNode()
{
}

std::vector<int>
PyroMicrosolverNode::sideInputs() const
{
    return std::vector<int>();
}

bool
pyroIsMicrosolverChainNode(const Node& node)
{
    const std::string id = node.getPluginID();

    if ((id == PLUGINID_NATRON_INPUT) || (id == PLUGINID_NATRON_PYROMERGE) || (id == PLUGINID_NATRON_GROUP)) {
        return true;
    }

    return dynamic_cast<const PyroMicrosolverNode*>(node.getEffectInstance().get()) != nullptr;
}

bool
PyroMicrosolverNode::refusesInputNode(int inputNb,
                                      const Node& upstream,
                                      std::string* reason) const
{
    // Geometry side inputs take ordinary geometry nodes; the port and data-kind checks judge them.
    if (getInputDataKind(inputNb) != eDataKindNetwork) {
        return false;
    }
    return pyroRefusesMicrosolverChainInput(upstream, reason);
}

bool
pyroRefusesMicrosolverChainInput(const Node& upstream,
                                 std::string* reason)
{
    if (pyroIsMicrosolverChainNode(upstream)) {
        return false;
    }
    if (reason) {
        *reason = QCoreApplication::translate("PyroMicrosolverNode", "it takes pyro microsolvers only").toStdString();
    }

    return true;
}

NATRON_NAMESPACE_EXIT
