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

#ifndef Engine_Nodes_Scene_Shaders_ShaderView_h
#define Engine_Nodes_Scene_Shaders_ShaderView_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Loop/LoopEndCooks.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/HydraRefinement.h"
#include "Engine/Nodes/Scene/SceneLayerEmitter.h"
#include "Engine/RectI.h"

#define PLUGINID_NATRON_SHADERVIEW "ShaderView"

#define kShaderViewParamShape "shape"
#define kShaderViewParamRenderer "renderer"
#define kShaderViewParamResolution "resolution"
#define kShaderViewParamSamples "samples"
#define kShaderViewParamUdimTile "udimTile"
#define kShaderViewParamUdimAll "udimAll"
#define kShaderViewParamSize "size"
#define kShaderViewParamEnvironment "environment"
#define kShaderViewParamLightRotation "lightRotation"
#define kShaderViewParamLightTilt "lightTilt"
#define kShaderViewParamPauseRefinement "pauseRefinement"

// The Shape menu's entries, in ShaderView::ShapeEnum order.
#define kShaderViewShapeTile "tile"
#define kShaderViewShapeSphere "sphere"
#define kShaderViewShapeShaderBall "shaderBall"

// The Renderer menu's entries, in ShaderView::RendererEnum order.
#define kShaderViewRendererStorm "storm"
#define kShaderViewRendererCycles "cycles"
#define kShaderViewRendererMoonRay "moonray"

NATRON_NAMESPACE_ENTER

/**
 * @brief The picture of one output of a node of a shader builder's graph: the material
 * ShaderView::authorNodeView() authors for it, bound to the shape ShaderView::authorScene()
 * authors, rendered square at Resolution through HydraRender as USDRender renders, with its
 * refinement, pause, cancel and live textures.
 *
 * Internal and never saved: create() makes one outside the project, and setViewedNode() names
 * what it shows. A value or pattern renders unlit at kUnlitSamples, the Tile's at the pixel centres
 * so it shows the value exactly; a BSDF or surface renders lit at Samples. Where the renderer
 * floors emission at zero, as MoonRay does, both passes of the value render and the output is
 * their difference. The Tile renders only the window asked for; the curved shapes render whole.
 *
 * With UDIM All, the Tile is the grid of the tiles of the <UDIM> textures the viewed output reads
 * (udimTilesRead()), 1001 alone when it reads none: each tile Resolution pixels a side at its
 * place in the grid from 1001 at the bottom left, the grid's tiles that are absent transparent.
 * The Sphere and the Shader Ball show 1001 while All is on.
 *
 * Each output of the viewed node is a layer named by its port, and the Output node's connected
 * surface terminals are a layer each, drawn by the terminal's own renderer. The Color layer is the
 * output setViewedNode() names, with alpha the shape's coverage; a lit Shader Ball also shows the
 * ball's core, base and bars and stands on a ground disc, all in a fixed neutral material, so its
 * alpha covers them too. A render draws only the layers
 * asked for, one Hydra render per output, as each output is its own material.
 *
 * What keeps the picture from being what was asked for is one persistent message on this node, naming
 * the node and the reason, and gone once the cause is: an output with no picture, a volume alone on
 * the Output node, a MaterialX node the renderer cannot translate (drawn anyway, in the renderer's own
 * fallback), a texture file or UDIM tile that is missing (drawn as the renderer draws it), UDIM All on a
 * curved shape, and a renderer that is missing or cannot start (transparent black).
 *
 * Its hash covers the viewed output, what it reads in its graph, the builder inputs those read,
 * and the knobs, so an edit elsewhere in the graph leaves the picture cached.
 **/
class ShaderViewRender
    : public NativeEffectBase {
public:
    // The samples of an unlit view of a curved shape, which only its silhouette needs.
    static constexpr int kUnlitSamples = 4;

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_SHADERVIEW,
        .label = "ShaderView",
        .description = "The picture of one output of a shader node, on a tile, a sphere or a shader ball.",
        .grouping = PLUGIN_GROUP_USD_MATERIALS,
        .majorVersion = 1,
        .minorVersion = 0,
        .internal = true,
        .outputKind = eDataKindImage,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ShaderViewRender(node);
    }

    // A ShaderView outside the project, with no interface; null when it cannot be made.
    static NodePtr create(const AppInstancePtr& app);

    explicit ShaderViewRender(NodePtr node);

    virtual ~ShaderViewRender();

    /**
     * @brief Shows output of node, its first for an empty name; a null node shows nothing. An edit
     * of node or of what it reads then re-renders the view. Main thread.
     **/
    void setViewedNode(const NodePtr& node,
                       const std::string& output);

    NodePtr getViewedNode() const WARN_UNUSED_RETURN;
    std::string getViewedOutput() const WARN_UNUSED_RETURN;

    /**
     * @brief The outputs of node published as layers, in order: its output ports, or for the
     * Output node its terminals that a surface is connected to. Empty for a node with neither.
     **/
    static std::vector<std::string> outputsOf(const NodePtr& node) WARN_UNUSED_RETURN;

    /**
     * @brief The layer output is published as: RGBA named by the port, prefixed with "out_" where
     * the name is taken by a colour layer.
     **/
    static ImageLayerDesc outputLayer(const std::string& output) WARN_UNUSED_RETURN;

    // The output the Color layer shows: the one setViewedNode() named, else the first.
    std::string getColourOutput() const WARN_UNUSED_RETURN;

    /**
     * @brief The request render() makes for the Color layer in the window roi, in pixels at
     * mipmapLevel, of the pass negated says, and in *pixels the part of the image it renders. False
     * with *error set when the view has no picture, has no such pass, or fails to author.
     **/
    bool prepareRequest(double time,
                        ViewIdx view,
                        unsigned int mipmapLevel,
                        const RectI& roi,
                        bool negated,
                        HydraRender::Request* request,
                        RectI* pixels,
                        std::string* error) WARN_UNUSED_RETURN;

    // prepareRequest() for the layer of output, one of outputsOf() the viewed node.
    bool prepareOutputRequest(const std::string& output,
                              double time,
                              ViewIdx view,
                              unsigned int mipmapLevel,
                              const RectI& roi,
                              bool negated,
                              HydraRender::Request* request,
                              RectI* pixels,
                              std::string* error) WARN_UNUSED_RETURN;

    /**
     * @brief The UDIM tiles of the <UDIM> textures the viewed node reads, sorted: the tile files on
     * disk, from 1001 to 1100, of each file knob of its graph upstream that no port feeds, and the
     * tiles each image fed to a builder input it reads declares (kNatronMetadataKeyUdimTiles).
     **/
    static std::vector<int> udimTilesRead(const NodePtr& viewed) WARN_UNUSED_RETURN;

    // The tiles the Tile lays out: udimTilesRead(), or 1001 alone; empty unless UDIM All is on and Shape is Tile.
    std::vector<int> getGridTiles() const WARN_UNUSED_RETURN;

    // How many scene layers have been authored for output, both passes counted.
    U64 getOutputAuthorCount(const std::string& output) const WARN_UNUSED_RETURN;

    virtual LayerKnobSpec getLayerKnobSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return LayerKnobSpec();
    }

    virtual bool isMultiPlanar() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual void getComponentsNeededAndProduced(double time,
                                                ViewIdx view,
                                                EffectInstance::ComponentsNeededMap* comps,
                                                double* passThroughTime,
                                                int* passThroughView,
                                                int* passThroughInputNb) OVERRIDE FINAL;

    // Only the Tile renders a window: a curved shape renders whole once for all its tiles.
    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual FramesNeededMap getFramesNeeded(double time, ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    virtual void purgeCaches() OVERRIDE FINAL;

    bool refinementPaused() const WARN_UNUSED_RETURN;
    HydraRefinement::Progress refinementProgress() const WARN_UNUSED_RETURN;

private:
    struct Setup;

    // What each output's renders keep: the layers of its two passes, and HydraRender owners so
    // that each output and pass keeps its own engine.
    struct OutputState {
        SceneLayerEmitter layer;
        SceneLayerEmitter negatedLayer;
        char owner = 0;
        char negatedOwner = 0;
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual void appendExtraHashSources(std::vector<NodePtr>* sources) const OVERRIDE FINAL;
    virtual void abortCooksStaleAfterEdit() OVERRIDE FINAL;

    int resolution() const WARN_UNUSED_RETURN;

    // The image's size: Resolution square, or Resolution a tile over the grid of tiles.
    void imageSize(const std::vector<int>& tiles,
                   int* width,
                   int* height) const;

    /**
     * @brief The nodes outside the viewed node's graph whose state the view reads: the images fed
     * to the builder inputs its graph reads, and the builder itself when it reads a Parameter,
     * whose value is the builder's knob.
     **/
    static std::vector<NodePtr> readSources(const NodePtr& viewed) WARN_UNUSED_RETURN;

    bool prepare(const std::string& output,
                 double time,
                 ViewIdx view,
                 unsigned int mipmapLevel,
                 const RectI& roi,
                 bool negated,
                 Setup* setup,
                 std::string* error) WARN_UNUSED_RETURN;

    OutputState* stateOf(const std::string& output);

    // The owners of every output's renders.
    std::vector<const void*> owners() const WARN_UNUSED_RETURN;

    void unregisterViewed();

    KnobChoiceWPtr _shape;
    KnobChoiceWPtr _renderer;
    KnobIntWPtr _resolution;
    KnobIntWPtr _samples;
    KnobIntWPtr _udimTile;
    KnobBoolWPtr _udimAll;
    KnobDoubleWPtr _size;
    KnobFileWPtr _environment;
    KnobDoubleWPtr _lightRotation;
    KnobDoubleWPtr _lightTilt;
    KnobBoolWPtr _pauseRefinement;

    mutable std::mutex _viewedMutex;
    // Under _viewedMutex: what is viewed, and the nodes this is registered on as an off-graph
    // viewer, the viewed node and its builder.
    NodeWPtr _viewed;
    std::string _output;
    std::vector<NodeWPtr> _registeredOn;
    // The node, kept for unregistering from a destructor its weak pointer no longer reaches.
    const Node* _self = nullptr;

    mutable std::mutex _statesMutex;
    // Under _statesMutex, by output; held by pointer so that a state outlives a lookup.
    std::map<std::string, std::unique_ptr<OutputState>> _states;
    HydraRefinement _refinement;
    LoopEndCooks _cooks { this, LoopEndCooks::eStaleWhenEdited };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Shaders_ShaderView_h
