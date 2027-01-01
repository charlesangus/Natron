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

#ifndef Tests_Scene_ShaderBuilderTestUtils_h
#define Tests_Scene_ShaderBuilderTestUtils_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <string>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"

#include "Scene/ShaderManifestTestUtils.h"

NATRON_NAMESPACE_ENTER

inline NodeCollectionPtr
builderGraph(const NodePtr& builder)
{
    return builder ? std::dynamic_pointer_cast<NodeCollection>(builder->getEffectInstance()) : NodeCollectionPtr();
}

// The Output node a builder is created with.
inline NodePtr
builderOutput(const NodePtr& builder)
{
    const NetworkBuilder* network = builder ? dynamic_cast<const NetworkBuilder*>(builder->getEffectInstance().get()) : nullptr;

    return network ? network->getResultNode() : NodePtr();
}

// Connects port of downstream to upstream's output (its first for an empty name), checked as a
// user's connection is.
inline bool
connectShaderPort(const NodePtr& upstream,
                  const NodePtr& downstream,
                  const std::string& port,
                  const std::string& output = std::string())
{
    NetworkPorts* network = networkPortsOf(downstream);
    if (!network) {
        return false;
    }
    const std::vector<std::string> ports = network->getPorts();
    const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), port);
    if (it == ports.end()) {
        return false;
    }

    return network->connectPort((int)(it - ports.begin()), upstream, output);
}

inline NetworkNode::ConnectionCheckEnum
checkShaderConnection(const NodePtr& upstream,
                      const NodePtr& downstream,
                      const std::string& port)
{
    const NetworkNode* from = shaderEffect(upstream);
    const NetworkNode* to = shaderEffect(downstream);
    if (!from || !to) {
        return NetworkNode::eConnectionNoSuchInput;
    }

    return NetworkNode::checkConnection(*from, std::string(), *to, port);
}

NATRON_NAMESPACE_EXIT

#endif // Tests_Scene_ShaderBuilderTestUtils_h
