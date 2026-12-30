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

#ifndef Engine_Nodes_Scene_Shaders_MaterialNetworkLoader_h
#define Engine_Nodes_Scene_Shaders_MaterialNetworkLoader_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/Shaders/MaterialReader.h"

// A builder knob of this name, when it has one, receives the baseline of the last load.
#define kMaterialNetworkLoaderParamBaseline "materialBaseline"

NATRON_NAMESPACE_ENTER

class MtlxLibrary;

/**
 * @brief Rebuilds the network a MaterialReader description holds as nodes of a network builder:
 * one MaterialX node per shader with a nodedef, a placeholder per other shader, a Group per
 * nodegraph and a Parameter per material input, wired as on the stage and to the builder's
 * Output.
 **/
namespace MaterialNetworkLoader {

/**
 * @brief What the stage held for one input or output when it was loaded. value and the sample
 * values are encoded by encodeValue(); source is the property path the input connects to, empty
 * when it connects to nothing.
 **/
struct BaselineEntry {
    std::string typeName;
    bool hasValue = false;
    std::string value;
    std::vector<std::pair<double, std::string>> samples;
    std::string colorSpace;
    std::string source;

    bool operator==(const BaselineEntry& other) const;
    bool operator!=(const BaselineEntry& other) const
    {
        return !(*this == other);
    }
};

/**
 * @brief The loaded values and links, which later edits are measured against. inputs holds, by
 * prim path then input name (without "inputs:"), each input of a shader, nodegraph or of the
 * material; outputs holds, likewise, each nodegraph output and material terminal output that
 * connects to something. nodes names, by prim path, the node made for each shader and
 * nodegraph, by its fully qualified name.
 **/
struct MaterialBaseline {
    std::string material;
    std::map<std::string, std::map<std::string, BaselineEntry>> inputs;
    std::map<std::string, std::map<std::string, BaselineEntry>> outputs;
    std::map<std::string, std::string> nodes;

    const BaselineEntry* findInput(const std::string& primPath,
                                   const std::string& name) const;

    const BaselineEntry* findOutput(const std::string& primPath,
                                    const std::string& name) const;

    bool operator==(const MaterialBaseline& other) const;

    // As JSON, to save with a node.
    std::string toString() const;

    // False, leaving *baseline empty, when text is not what toString() writes.
    static bool fromString(const std::string& text,
                           MaterialBaseline* baseline);
};

/**
 * @brief value as text: the components of a number, vector or matrix, row by row, space
 * separated; a string or token as it is; an asset path as authored. Any thread.
 **/
std::string encodeValue(const PXR_NS::VtValue& value);

// The value encodeValue() wrote for a value of type; empty when text does not read as one.
PXR_NS::VtValue decodeValue(const std::string& text,
                            const PXR_NS::SdfValueTypeName& type);

struct LoadResult {
    bool loaded = false;
    // By prim path: the node of each shader and nodegraph.
    std::map<std::string, NodePtr> nodes;
    // Every node the load created, in creation order.
    std::vector<NodePtr> created;
    // The wires made, those from the terminals to the Output included.
    int connections = 0;
    std::vector<std::string> warnings;
    MaterialBaseline baseline;
};

/**
 * @brief Creates the network of description in builder, a node whose effect is a NetworkBuilder
 * holding the mtlx target and a result node, and returns what it made. Nothing is recorded for
 * undo; the caller groups the load into its own step. The builder's graph is laid out from its
 * Output, and each Group's from its Group Outputs. Main thread.
 **/
LoadResult loadMaterialNetwork(const MaterialReader::MaterialDescription& description,
                               const NodePtr& builder,
                               const MtlxLibrary& library);

// As above, with MtlxLibrary::standard().
LoadResult loadMaterialNetwork(const MaterialReader::MaterialDescription& description,
                               const NodePtr& builder);

/**
 * @brief The name the load gives the node of a shader. base is the plug-in ID of its nodedef's
 * variant or, for a placeholder, its shader id, made script-safe with namespace dots as
 * underscores; nodeString is its nodedef's node (the shader id for a placeholder). primName is
 * appended when it is not generic, or when shared says another shader of the same scope has the
 * same base. A prim name is generic when, lowercased with digits and underscores removed, it is
 * empty, "node" or "shader", is part of nodeString or is base. With no base the name is
 * primName. The collection still makes the name unique.
 **/
std::string loadedShaderName(const std::string& base,
                             const std::string& nodeString,
                             const std::string& primName,
                             bool shared);

// base as loadedShaderName() uses it: script-safe, '.' and every other character a script name cannot hold as '_'.
std::string loadedShaderBase(const std::string& base);

/**
 * @brief The area the layout keeps for node: its size, else what a node of its ports and outputs
 * takes when drawn. Main thread.
 **/
void nodeFootprint(const NodePtr& node,
                   double* width,
                   double* height);

} // namespace MaterialNetworkLoader

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_MaterialNetworkLoader_h
