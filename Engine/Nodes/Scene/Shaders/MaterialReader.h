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

#ifndef Engine_Nodes_Scene_Shaders_MaterialReader_h
#define Engine_Nodes_Scene_Shaders_MaterialReader_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/usd/usdShade/types.h>

#include "Global/Macros.h"

#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

class MtlxLibrary;

/**
 * @brief Reads the MaterialX network of a material on a stage into a plain description, from
 * which a shader network can be rebuilt. Reading creates no nodes and touches no node API, so it
 * may run on any thread; it never loads a payload.
 **/
namespace MaterialReader {
enum ProblemKindEnum {
    eProblemKindNoPath,
    eProblemKindInvalidPath,
    eProblemKindMissing,
    eProblemKindUnloaded,
    eProblemKindNotMaterial,
    eProblemKindInstance,
    eProblemKindNoMaterialXNetwork,
    eProblemKindNativeNetwork,
    eProblemKindNoShaderId,
    eProblemKindUnknownShaderId,
    eProblemKindOlderNodeDef,
    eProblemKindBrokenConnection,
    eProblemKindOutsideMaterial,
};

/**
 * @brief Something the reader could not read, or a fact about the material the user should know.
 * path is the prim or property it is about (the payload or instance that holds the material, for
 * those kinds).
 **/
struct Problem {
    ProblemKindEnum kind = eProblemKindMissing;
    PXR_NS::SdfPath path;
    std::string message;
};

struct TimeSample {
    double time = 0.;
    PXR_NS::VtValue value;
};

/**
 * @brief An input of a shader, nodegraph or material, by base name (without "inputs:"). value is
 * the default value, empty when none is authored; samples are its time samples, in time order.
 * colorSpace is empty unless one is authored on the input.
 **/
struct Input {
    PXR_NS::TfToken name;
    PXR_NS::SdfValueTypeName typeName;
    PXR_NS::VtValue value;
    std::vector<TimeSample> samples;
    PXR_NS::TfToken colorSpace;
};

// An output, by base name (without "outputs:"), of any name.
struct Output {
    PXR_NS::TfToken name;
    PXR_NS::SdfValueTypeName typeName;
};

/**
 * @brief One source of an input or output: target and source are property paths, such as
 * /Looks/M/Surface.inputs:bsdf and /Looks/M/Graph.outputs:bsdf_out. A material's interface inputs
 * appear as sources; terminals appear as targets on the material's outputs.
 **/
struct Connection {
    PXR_NS::SdfPath target;
    PXR_NS::SdfPath source;
};

enum TerminalEnum {
    eTerminalSurface,
    eTerminalDisplacement,
    eTerminalVolume,
};

/**
 * @brief A terminal the reader read: the material output it came from (output, such as
 * "mtlx:surface", or the universal "surface"), that output's render context ("mtlx", or empty
 * for the universal one), and what the output connects to, a shader's or nodegraph's output of
 * any name.
 **/
struct Terminal {
    TerminalEnum terminal = eTerminalSurface;
    PXR_NS::TfToken output;
    PXR_NS::TfToken renderContext;
    PXR_NS::SdfPath source;
};

/**
 * @brief A shader a terminal reaches. id is its info:id as authored, empty when it has none.
 * hasNodeDef is false when the id names no nodedef in the library, or there is no id; such a
 * shader is rebuilt as a placeholder from its id, inputs and outputs. When id names an older
 * version of a nodedef, currentNodeDef is the default version's name and
 * inputsMissingFromCurrent the inputs set on the shader that version lacks. graph is the
 * innermost nodegraph holding the shader, empty when none does.
 **/
struct Shader {
    PXR_NS::SdfPath path;
    PXR_NS::TfToken id;
    bool hasNodeDef = false;
    std::string currentNodeDef;
    std::vector<PXR_NS::TfToken> inputsMissingFromCurrent;
    PXR_NS::SdfPath graph;
    std::vector<Input> inputs;
    std::vector<Output> outputs;
};

/**
 * @brief A nodegraph the read network passes through or holds a reached shader of, with its
 * interface inputs and outputs, the reached nodegraphs nested directly in it, and the paths of
 * the reached shaders directly in it.
 **/
struct NodeGraph {
    PXR_NS::SdfPath path;
    std::vector<Input> inputs;
    std::vector<Output> outputs;
    std::vector<NodeGraph> graphs;
    std::vector<PXR_NS::SdfPath> shaders;
};

// A connected terminal output of a render context other than MaterialX and the universal one.
struct NativeNetwork {
    PXR_NS::TfToken renderContext;
    PXR_NS::TfToken output;
};

/**
 * @brief What the reader found. read is false when the material could not be read at all (see
 * problems); otherwise terminals is empty only when the material has no MaterialX network.
 *
 * renderContexts lists the render contexts with a connected terminal output, the universal one
 * as an empty token. shaders and connections hold only what the read terminals reach, in walk
 * order. graphs holds the reached nodegraphs that no other reached nodegraph holds.
 * unreachedShaders counts the shaders under the material that no material output reaches.
 **/
struct MaterialDescription {
    PXR_NS::SdfPath material;
    bool read = false;
    std::vector<PXR_NS::TfToken> renderContexts;
    std::vector<Terminal> terminals;
    std::vector<Shader> shaders;
    std::vector<Connection> connections;
    std::vector<NodeGraph> graphs;
    std::vector<Input> interfaceInputs;
    std::vector<NativeNetwork> nativeNetworks;
    int unreachedShaders = 0;
    std::vector<Problem> problems;

    const Shader* findShader(const PXR_NS::SdfPath& path) const;
    const NodeGraph* findGraph(const PXR_NS::SdfPath& path) const;
    const Terminal* findTerminal(TerminalEnum terminal) const;
    bool hasProblem(ProblemKindEnum kind) const;
};

/**
 * @brief Reads the material at materialPath on stage, walking from its terminals.
 *
 * Each terminal is read from the material's "mtlx" output, else from its universal output when
 * the shader behind it is a MaterialX one. A material that is not on the stage because a
 * payload holding it is unloaded, that sits inside an instance, or that is not a material is
 * not read, and a problem says why. Nodedefs and their versions are looked up in library.
 **/
MaterialDescription readMaterial(const PXR_NS::UsdStageRefPtr& stage,
                                 const std::string& materialPath,
                                 const MtlxLibrary& library);

// As above, with MtlxLibrary::standard().
MaterialDescription readMaterial(const PXR_NS::UsdStageRefPtr& stage,
                                 const std::string& materialPath);
} // namespace MaterialReader

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_MaterialReader_h
