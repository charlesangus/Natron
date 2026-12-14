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

/*
 * The functions below are ported from OpenUSD 26.08, pxr/imaging/hdMtlx/hdMtlx.cpp:
 *
 * Copyright 2021 Pixar
 *
 * Licensed under the terms set forth in the LICENSE.txt file available at
 * https://openusd.org/license.
 */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "MtlxDocumentBuilder.h"

#include <string>
#include <unordered_map>
#include <utility>

#include <MaterialXCore/Definition.h>
#include <MaterialXCore/Interface.h>
#include <MaterialXCore/Node.h>
#include <MaterialXCore/Types.h>

#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"

#ifdef emit
#define NATRON_MTLXDOCUMENTBUILDER_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hdMtlx/hdMtlx.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/schema.h>
#ifdef NATRON_MTLXDOCUMENTBUILDER_CPP_RESTORE_EMIT
#undef NATRON_MTLXDOCUMENTBUILDER_CPP_RESTORE_EMIT
#define emit
#endif

PXR_NAMESPACE_USING_DIRECTIVE

namespace mx = MaterialX;

NATRON_NAMESPACE_ENTER

namespace {

const std::string kSurfaceNodeDef = "ND_surface";

std::string
mxNodeString(const mx::NodeDefPtr& nodeDef)
{
    return nodeDef->hasNamespace() ? nodeDef->getNamespace() + ":" + nodeDef->getNodeString() : nodeDef->getNodeString();
}

std::string
mtlxTypeOf(const TfToken& usdTypeName)
{
    static const std::unordered_map<TfToken, std::string, TfToken::HashFunctor> table = {
        { TfToken("bool"), "boolean" },
        { TfToken("int"), "integer" },
        { TfToken("intarray"), "integerarray" },
        { TfToken("float"), "float" },
        { TfToken("floatarray"), "floatarray" },
        { TfToken("color3f"), "color3" },
        { TfToken("color3fArray"), "color3array" },
        { TfToken("color4f"), "color4" },
        { TfToken("color4fArray"), "color4array" },
        { TfToken("float2"), "vector2" },
        { TfToken("float2Array"), "vector2array" },
        { TfToken("float3"), "vector3" },
        { TfToken("float3Array"), "vector3array" },
        { TfToken("float4"), "vector4" },
        { TfToken("float4Array"), "vector4array" },
        { TfToken("matrix3d"), "matrix33" },
        { TfToken("matrix4d"), "matrix44" },
        { TfToken("asset"), "filename" },
        { TfToken("string"), "string" },
        { TfToken("stringArray"), "stringarray" }
    };
    const auto it = table.find(usdTypeName);
    return it == table.end() ? std::string() : it->second;
}

std::string
inputTypeOf(const mx::NodeDefPtr& nodeDef,
            const std::string& inputName,
            const TfToken& usdTypeName)
{
    if (!usdTypeName.IsEmpty()) {
        return mtlxTypeOf(usdTypeName);
    }
    if (!nodeDef) {
        return std::string();
    }
    const mx::InputPtr input = nodeDef->getActiveInput(inputName);
    return input ? input->getType() : std::string();
}

void
addParameterInputs(HdMaterialNetworkInterface* network,
                   const TfToken& hdNodeName,
                   const mx::NodeDefPtr& nodeDef,
                   const mx::NodePtr& node)
{
    static const TfToken typeNamePrefix("typeName");
    for (const TfToken& paramName : network->GetAuthoredNodeParameterNames(hdNodeName)) {
        const std::string& inputName = paramName.GetString();
        // Colour spaces and type names arrive as namespaced parameters beside the value they
        // describe, and GetNodeParameterData already folds them into that value's data.
        if (SdfPath::StripPrefixNamespace(inputName, SdfFieldKeys->ColorSpace).second
            || SdfPath::StripPrefixNamespace(inputName, typeNamePrefix).second) {
            continue;
        }
        const HdMaterialNetworkInterface::NodeParamData data = network->GetNodeParameterData(hdNodeName, paramName);
        const std::string value = HdMtlxConvertToString(data.value);
        const std::string type = inputTypeOf(nodeDef, inputName, data.typeName);
        const mx::InputPtr input = node->setInputValue(inputName, value, type);
        if (!data.colorSpace.IsEmpty()) {
            input->setColorSpace(data.colorSpace);
        }
    }
}

mx::NodePtr
addMaterialXNode(HdMaterialNetworkInterface* network,
                 const TfToken& hdNodeName,
                 const mx::DocumentPtr& document,
                 const mx::NodeGraphPtr& graph)
{
    const TfToken hdNodeType = network->GetNodeType(hdNodeName);
    mx::NodeDefPtr nodeDef = HdMtlxGetNodeDef(hdNodeType, document);
    if (!nodeDef) {
        TF_WARN("NodeDef not found for Node '%s'", hdNodeType.GetText());
        nodeDef = document->getNodeDef(kSurfaceNodeDef);
    }

    const std::string nodeName = HdMtlxCreateNameFromPath(SdfPath(hdNodeName.GetString()));
    const std::string category = mxNodeString(nodeDef);
    const std::string& type = nodeDef->getType();
    const std::string nodeDefString = nodeDef->getName() == kSurfaceNodeDef ? hdNodeType.GetString() : nodeDef->getName();

    mx::NodePtr node = graph->getNode(nodeName);
    if (!node) {
        node = graph->addNode(category, nodeName, type);
        if (node->getNodeDef()) {
            node->setNodeDefString(nodeDefString);
        }
    }
    addParameterInputs(network, hdNodeName, nodeDef, node);
    return node;
}

mx::InputPtr
addNodeInput(HdMaterialNetworkInterface* network,
             const HdMaterialNetworkInterface::InputConnection& connection,
             const TfToken& inputName,
             const mx::DocumentPtr& document,
             const mx::NodePtr& node,
             const mx::NodePtr& upstream)
{
    mx::InputPtr input = node->getInput(inputName);
    if (input) {
        return input;
    }
    if (upstream->isMultiOutputType()) {
        const TfToken upstreamType = network->GetNodeType(connection.upstreamNodeName);
        const mx::NodeDefPtr upstreamDef = HdMtlxGetNodeDef(upstreamType, document);
        if (!upstreamDef) {
            TF_WARN("Could not find nodedef for node of type '%s'\n", upstreamType.GetText());
            return input;
        }
        const mx::OutputPtr output = upstreamDef->getOutput(connection.upstreamOutputName.GetString());
        input = node->addInput(inputName, output->getType());
        input->setConnectedOutput(output);
    } else {
        input = node->addInput(inputName, upstream->getType());
    }
    return input;
}

mx::OutputPtr
addNodeGraphOutput(HdMaterialNetworkInterface* network,
                   const HdMaterialNetworkInterface::InputConnection& connection,
                   const std::string& outputPrefix,
                   const mx::DocumentPtr& document,
                   const mx::NodeGraphPtr& graph,
                   const mx::NodePtr& upstream)
{
    mx::OutputPtr output;
    const std::string outputName = outputPrefix + "_" + connection.upstreamOutputName.GetString();
    if (upstream->isMultiOutputType()) {
        const TfToken upstreamType = network->GetNodeType(connection.upstreamNodeName);
        const mx::NodeDefPtr upstreamDef = HdMtlxGetNodeDef(upstreamType, document);
        if (!upstreamDef) {
            TF_WARN("Could not find nodedef for node of type '%s'\n", upstreamType.GetText());
            return output;
        }
        const mx::OutputPtr upstreamOutput = upstreamDef->getOutput(connection.upstreamOutputName.GetString());
        output = graph->addOutput(outputName, upstreamOutput->getType());
        output->setOutputString(upstreamOutput->getName());
    } else {
        output = graph->addOutput(outputName, upstream->getType());
    }
    output->setConnectedNode(upstream);
    return output;
}

void
gatherUpstreamNodes(HdMaterialNetworkInterface* network,
                    const HdMaterialNetworkInterface::InputConnection& connection,
                    const mx::DocumentPtr& document,
                    mx::NodeGraphPtr* graph,
                    mx::NodePtr* upstream)
{
    const TfToken& hdNodeName = connection.upstreamNodeName;
    if (network->GetNodeType(hdNodeName).IsEmpty()) {
        TF_WARN("Could not find the connected Node '%s'", hdNodeName.GetText());
        return;
    }
    if (!*graph) {
        *graph = document->addNodeGraph(document->createValidChildName(SdfPath(hdNodeName).GetParentPath().GetName()));
    }
    const mx::NodePtr node = addMaterialXNode(network, hdNodeName, document, *graph);
    if (!node) {
        return;
    }
    for (const TfToken& connectionName : network->GetNodeInputConnectionNames(hdNodeName)) {
        for (const HdMaterialNetworkInterface::InputConnection& next : network->GetNodeInputConnection(hdNodeName, connectionName)) {
            gatherUpstreamNodes(network, next, document, graph, upstream);
            // hdMtlx tests the pointer rather than the node here, so it dereferences a null node
            // where this skips; every other case connects the same node.
            if (!*upstream) {
                continue;
            }
            const mx::NodePtr nextNode = *upstream;
            const mx::InputPtr input = addNodeInput(network, next, connectionName, document, node, nextNode);
            input->setConnectedNode(nextNode);
        }
    }
    *upstream = node;
}

void
createNodeGraphFromTerminalConnections(HdMaterialNetworkInterface* network,
                                       const TfToken& terminalNode,
                                       const TfTokenVector& connectionNames,
                                       const mx::DocumentPtr& document,
                                       const mx::NodePtr& shader)
{
    mx::NodeGraphPtr graph;
    for (const TfToken& connectionName : connectionNames) {
        const std::string& graphOutput = connectionName.GetString();
        for (const HdMaterialNetworkInterface::InputConnection& connection : network->GetNodeInputConnection(terminalNode, connectionName)) {
            mx::NodePtr upstream;
            gatherUpstreamNodes(network, connection, document, &graph, &upstream);
            if (!upstream) {
                continue;
            }
            const mx::OutputPtr output = addNodeGraphOutput(network, connection, graphOutput, document, graph, upstream);
            const mx::InputPtr input = addNodeInput(network, connection, connectionName, document, shader, upstream);
            input->setConnectedOutput(output);
        }
    }
}

} // anon namespace

mx::DocumentPtr
mtlxBuildTerminalDocument(HdMaterialNetworkInterface* network,
                          const TfToken& terminalNode,
                          const TfTokenVector& connectionNames,
                          const MtlxLibrary& library)
{
    if (!network) {
        return mx::DocumentPtr();
    }

    static const TfToken versionKey("mtlx:version");
    mx::DocumentPtr document = mx::createDocument();
    std::string version = "1.38";
    const VtValue authoredVersion = network->GetMaterialConfigValue(versionKey);
    if (authoredVersion.IsHolding<std::string>()) {
        version = authoredVersion.Get<std::string>();
    }
    document->setVersionString(version);
    // Upgrades from before 1.38 rewrite every nodedef and nodegraph the document reaches, which
    // includes a data library's; those documents get their own copy so the shared library is never
    // written. Later upgrades only walk the document's own elements.
    if (document->getVersionIntegers() < std::make_pair(1, 38)) {
        document->importLibrary(library.document());
    } else {
        document->setDataLibrary(library.document());
    }

    const TfToken terminalType = network->GetNodeType(terminalNode);
    const mx::NodeDefPtr terminalNodeDef = HdMtlxGetNodeDef(terminalType, document);
    if (!terminalNodeDef) {
        TF_WARN("Unsupported terminal node type '%s' cannot find the associated NodeDef.", terminalType.GetText());
    }
    const std::string terminalCategory = terminalNodeDef ? mxNodeString(terminalNodeDef) : std::string();
    const std::string terminalMxType = terminalNodeDef ? terminalNodeDef->getType() : mx::SURFACE_SHADER_TYPE_STRING;
    const std::string terminalName = HdMtlxGetMxTerminalName(terminalMxType);
    const mx::NodePtr shader = document->addNode(terminalCategory, terminalName, terminalMxType);

    const std::string materialName = network->GetMaterialPrimPath().GetName();
    document->addMaterialNode(document->createValidChildName(materialName), shader);

    createNodeGraphFromTerminalConnections(network, terminalNode, connectionNames, document, shader);
    addParameterInputs(network, terminalNode, terminalNodeDef, shader);

    try {
        document->upgradeVersion();
    } catch (const mx::Exception&) {
        // hdMtlx keeps a document that fails to upgrade as it stands, and validation reports it.
    }

    std::string message;
    if (!document->validate(&message)) {
        TF_WARN("Validation warnings for generated MaterialX file.\n%s\n", message.c_str());
    }
    return document;
}

NATRON_NAMESPACE_EXIT
