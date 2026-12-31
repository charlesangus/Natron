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

#ifndef Engine_Nodes_Scene_Shaders_ShaderAuthoring_h
#define Engine_Nodes_Scene_Shaders_ShaderAuthoring_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <map>
#include <memory>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

struct LiveTextureSource;
struct NetworkAttribute;
struct NetworkChoice;
struct SceneLayerEdit;
struct ShaderTerminal;
class NetworkNode;
enum class ShaderParameterType;

namespace ShaderAuthoring {
// node past any Dots, without following an Input of the builder out.
NodePtr skipDots(NodePtr node);

// What feeds input inputNb of node past any Dots, without following an Input of the builder out;
// null for a negative inputNb.
NodePtr realSource(const NodePtr& node, int inputNb);

const NetworkAttribute* findAttribute(const NetworkNode& network, const std::string& name);

// The input of node a port named port is, -1 for no such port.
int portInput(const NetworkNode& node, const std::string& port);

// The live texture of the image each Input of a builder brings in, keyed by that Input node.
typedef std::map<const Node*, LiveTextureSource> InputTextures;

// A grid of the geometry an Input of a builder brings in, as its natronvdb:// URI names it.
struct VdbMapGrid {
    std::string name;
    GeoVDBGridConstPtr grid;
    // Hashing a grid reads every voxel, so only a grid a VDB port names gets a version, once
    // authoring has set referenced.
    U64 version = 0;
    bool referenced = false;
};

// The VDB grids of the geometry an Input of a builder brings in at time, in primitive order. With
// a failure, the geometry could not be had and the grids are empty.
struct VdbMapInput {
    std::string nodeName;
    double time = 0.;
    std::vector<VdbMapGrid> grids;
    std::string failure;
};

// Keyed by that Input node.
typedef std::map<const Node*, VdbMapInput> InputVolumes;

/**
 * @brief The value type an input of attribute is authored with: from its knob, or for a port
 * alone from its type. Invalid for a knob whose values are not authored (curves and ramps).
 **/
PXR_NS::SdfValueTypeName inputValueType(const NetworkAttribute& attribute);

// The value type of an output or port of the target's type name type, Token for a closure or object.
PXR_NS::SdfValueTypeName portValueType(const std::string& type);

// An input authored beside an image file input so that the image is read as it is.
struct ImageSetting {
    // Without "inputs:".
    std::string input;
    PXR_NS::SdfValueTypeName type;
    PXR_NS::VtValue value;
};

/**
 * @brief The settings (NetworkAttribute::imageSettings) of the image file input input, without
 * "inputs:", of the shaders whose info:id is shaderId, as the shader manifests give them. False when
 * no manifest has such an image file input. Any thread.
 **/
bool findImageSettings(const std::string& shaderId,
                       const std::string& input,
                       std::vector<ImageSetting>* settings);

// The value of choice for an input of type, a Choice's: inputValueType() of its attribute.
PXR_NS::VtValue choiceValue(const PXR_NS::SdfValueTypeName& type, const NetworkChoice& choice);

// The value type of the interface input a shader Parameter of type is authored as.
PXR_NS::SdfValueTypeName parameterValueType(ShaderParameterType type);

/**
 * @brief What the material input of a shader Parameter is authored as. When every shader input
 * the Parameter feeds reads one value type its value converts to, it is authored as that type, so
 * that each renderer gets the type its input reads; otherwise as the Parameter's own type, and the
 * inputs reading another type are refused, keeping their own value.
 **/
struct ParameterFeed {
    PXR_NS::SdfValueTypeName type;
    // Each refused input, as its node and attribute.
    std::vector<std::pair<NodePtr, std::string>> refused;
};

// The feed of the Parameter node parameter, from the shader inputs of its group it is wired to.
ParameterFeed parameterFeed(const NodePtr& parameter);

// The value type of the input attribute of network.
PXR_NS::SdfValueTypeName shaderInputType(const NetworkAttribute& attribute);

/**
 * @brief Whether the Parameter node parameter, whose parameterFeed() is feed, feeds the input
 * attribute of network: the connection is one checkConnection() accepts and feed does not refuse.
 **/
bool parameterFeeds(const NodePtr& parameter, const ParameterFeed& feed, const NetworkNode& network, const std::string& attribute);

/**
 * @brief Authors usdAttribute, created with type (inputValueType() of attribute), from knob, the
 * knob of attribute: its default at edit's first frame, or when animated a time sample at every
 * frame edit samples. File, curve and ramp values are never sampled. Returns false when knob is
 * not of the kind attribute says or USD refuses the value.
 **/
bool authorKnobValue(const NetworkAttribute& attribute,
                     const KnobIPtr& knob,
                     const PXR_NS::SdfValueTypeName& type,
                     bool animated,
                     const PXR_NS::UsdAttribute& usdAttribute,
                     const SceneLayerEdit& edit);

// The value at frame of knob, the value of a Parameter of type, as a target value; empty when it does not convert.
PXR_NS::VtValue parameterValue(ShaderParameterType type, const KnobIPtr& knob, const PXR_NS::TfType& target, double frame);

/**
 * @brief Authors the shader network the material Output node result reads into stage: a
 * UsdShadeMaterial at materialPath, under it one UsdShadeShader per shader node a terminal reaches,
 * at <materialPath>/<renderer>/<node script name>, with its info:id, the inputs whose knob is
 * animated or differs from its default, the connections between them and the material's
 * render-context outputs. Animated knobs are sampled per edit. A null result authors a material
 * with no outputs.
 *
 * An image file port (NetworkAttribute::imageSettings) fed by an Input of the builder gets the
 * natron:// URI of that Input's entry in textures, recorded in edit for the consumer's pre-render,
 * and the settings that read the image's values as they are; with no entry the knob's file is
 * authored and a warning says why.
 *
 * A VDB file port (NetworkAttribute::vdb) fed by an Input of the builder with an entry in volumes
 * gets the natronvdb:// URI of the grid its node's grid_name names at the entry's time, or of the
 * geometry's first grid when that is empty, and grid_name the grid's name. That grid is marked
 * referenced, also with a null stage. A grid the geometry lacks, or geometry that could not be
 * had, gets a URI of version 0, which the store never holds, and a warning.
 *
 * A knob that is an alias of a parameter of the builder (promoted to it) authors no value: its
 * input is connected to the material's interface input of the builder parameter's name, which
 * holds that parameter's value, time-sampled when it is animated. Every knob aliasing the same
 * parameter connects to the same interface input.
 *
 * Appends to *warnings, once each, what is left out: the branch of a node that is not a shader,
 * such as a missing plug-in's placeholder, values that cannot be authored, and the absence of any
 * terminal. With a null stage nothing is authored and only the warnings are gathered; edit may
 * then be null too. Returns false with *errorMessage set when authoring fails.
 *
 * A preview terminal's network is authored on the universal render context (outputs:surface).
 * When recorded is given, the textures recorded in edit are looked up and added there, so that a
 * second author of the same material records each Input's image once.
 **/
bool authorShaderNetwork(const NodePtr& result,
                         const PXR_NS::UsdStageRefPtr& stage,
                         const PXR_NS::SdfPath& materialPath,
                         const SceneLayerEdit* edit,
                         const InputTextures& textures,
                         std::vector<std::string>* warnings,
                         std::string* errorMessage,
                         InputTextures* recorded = NULL,
                         InputVolumes* volumes = NULL);

class NetworkAuthor;

/**
 * @brief Authors nodes of a builder's graph into one material as authorShaderNetwork() does, for a
 * caller that picks what the material's outputs read. Shaders, Groups, Parameters, promoted knobs
 * and image Inputs are authored the same way, each node once per target. builder is the builder
 * whose parameters promoted knobs alias; the other arguments are authorShaderNetwork()'s.
 **/
class MaterialNetworkAuthor {
public:
    MaterialNetworkAuthor(const PXR_NS::UsdStageRefPtr& stage,
                          const PXR_NS::UsdShadeMaterial& material,
                          const PXR_NS::SdfPath& materialPath,
                          const SceneLayerEdit* edit,
                          const KnobHolder* builder,
                          const InputTextures& textures,
                          std::vector<std::string>* warnings,
                          InputTextures* recorded = NULL,
                          InputVolumes* volumes = NULL);
    ~MaterialNetworkAuthor();

    MaterialNetworkAuthor(const MaterialNetworkAuthor&) = delete;
    MaterialNetworkAuthor& operator=(const MaterialNetworkAuthor&) = delete;

    // Where the nodes of the builder's own graph are authored for target.
    PXR_NS::SdfPath targetScope(const std::string& target) const;

    /**
     * @brief Authors upstream (past any Dots), a node of the graph authored under scope for target,
     * and sets *source to its output named output, its first for an empty name. *connected is
     * false, with a warning, when upstream is left out.
     **/
    bool authorSource(const NodePtr& upstream,
                      const std::string& output,
                      const std::string& target,
                      const PXR_NS::SdfPath& scope,
                      PXR_NS::UsdShadeConnectionSourceInfo* source,
                      bool* connected,
                      std::string* errorMessage);

    /**
     * @brief Authors upstream (past any Dots), which may be inside shader Groups, as authorSource()
     * does within the NodeGraph of each Group enclosing it, and sets *source to its output named
     * output, of value type type, passed out through each NodeGraph to the material's own scope
     * for target. *connected is false, with a warning, when upstream is left out.
     **/
    bool authorEnclosedSource(const NodePtr& upstream,
                              const std::string& output,
                              const PXR_NS::SdfValueTypeName& type,
                              const std::string& target,
                              PXR_NS::UsdShadeConnectionSourceInfo* source,
                              bool* connected,
                              std::string* errorMessage);

    /**
     * @brief Authors the material's interface input of the Parameter node parameter (past any
     * Dots) as *input, of type *type, as a shader input it feeds reads it. *authored is false when
     * parameter is no Parameter, or, with a warning, when its input cannot be authored.
     **/
    bool authorParameterInput(const NodePtr& parameter,
                              PXR_NS::UsdShadeInput* input,
                              PXR_NS::SdfValueTypeName* type,
                              bool* authored,
                              std::string* errorMessage);

    // Authors the material settings of the Output node output.
    bool authorSettings(const NetworkNode& output,
                        std::string* errorMessage);

private:
    std::unique_ptr<NetworkAuthor> _imp;
};

/**
 * @brief Connects the material's output of terminal, on the terminal's render context, to source:
 * a Cycles terminal is connected past a NodeGraph's output to the shader output it passes on.
 **/
bool connectTerminal(const PXR_NS::UsdShadeMaterial& material,
                     const ShaderTerminal& terminal,
                     PXR_NS::UsdShadeConnectionSourceInfo source,
                     std::string* errorMessage);

/**
 * @brief Authors, at the edit target of stage, a stage composing a loaded material at
 * materialPath, the nodes added to the loaded network that a link reaches. Each added shader and
 * Group is authored in full, as authorShaderNetwork() authors it, under the scope given for its
 * reader, named after it, with a suffix when the stage has a prim of that name there already. The
 * nodes of loaded still stand for the prims they were loaded from: a link to one reads that prim,
 * which is left as it is. graphs are the NodeGraphs of the loaded Groups. An image is authored as
 * its knob's file; edit samples animated knobs. builder is the network builder holding the nodes.
 **/
class LoadedNetworkAuthor {
public:
    LoadedNetworkAuthor(const PXR_NS::UsdStageRefPtr& stage,
                        const PXR_NS::SdfPath& materialPath,
                        const SceneLayerEdit& edit,
                        const KnobHolder* builder,
                        const std::unordered_set<const Node*>& loaded,
                        const std::vector<PXR_NS::SdfPath>& graphs,
                        std::vector<std::string>* warnings);
    ~LoadedNetworkAuthor();

    /**
     * @brief Sets *source to the stage property upstream (past any Dots) is, read by its output
     * named output (its first for an empty name) from a target node of the graph authored as
     * scope, authoring upstream first when it was added. *source is empty when upstream is left
     * out, which a warning says. Returns false with *errorMessage set when authoring fails.
     **/
    bool resolve(const NodePtr& upstream,
                 const std::string& output,
                 const std::string& target,
                 const PXR_NS::SdfPath& scope,
                 PXR_NS::SdfPath* source,
                 PXR_NS::SdfValueTypeName* type,
                 std::string* errorMessage);

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};
} // namespace ShaderAuthoring

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_ShaderAuthoring_h
