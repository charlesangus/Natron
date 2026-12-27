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

#ifndef Engine_Nodes_Scene_USDEditMaterial_h
#define Engine_Nodes_Scene_USDEditMaterial_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <string>
#include <vector>

#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/SceneLayerEmitter.h"
#include "Engine/Nodes/Scene/Shaders/RendererSupport.h"

#define PLUGINID_NATRON_USDEDITMATERIAL "USDEditMaterial"
#define PLUGINID_NATRON_SHADERSCENEINPUT "ShaderSceneInput"

#define kUSDEditMaterialParamMaterialPath "materialPath"

// The input the edited scene comes in on; the Inputs inside bring images in after it.
#define kUSDEditMaterialInputScene 0

NATRON_NAMESPACE_ENTER

class Plugin;

/**
 * @brief A network builder that edits a material already in the scene: the shader nodes inside
 * hold the material's network, and the node writes back what is changed, at the material's own
 * path. Input 0 is the scene, carried by the Scene node inside; each Input inside adds an Image
 * input after it. With nothing changed the scene passes through as it came in.
 **/
class USDEditMaterial
    : public NetworkBuilder {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new USDEditMaterial(n);
    }

    USDEditMaterial(const NodePtr& node);

    static std::vector<std::string> builderTargets();

    // Declares what a group plug-in cannot tell before it has nodes: its input kinds and prim path knob.
    static void describePlugin(Plugin* plugin);

    virtual ~USDEditMaterial();

    virtual int getMajorVersion() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 1;
    }

    virtual int getMinorVersion() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 0;
    }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return PLUGINID_NATRON_USDEDITMATERIAL;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "USDEditMaterial";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE FINAL;

    virtual DataKindEnum getOutputDataKind() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eDataKindScene;
    }

    // The scene on the input the Scene node stands for, an image on every other.
    virtual DataKindEnum getInputDataKind(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The Scene node.
    virtual int getGraphInputCount() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 1;
    }

    virtual bool takesInputsBesideGraphInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    // Finds the shaders the renderer chosen in Check Renderer cannot translate and shows their count.
    // Main thread.
    std::vector<RendererSupport::UnsupportedNode> refreshRendererCheck();

    // A new node holds its Scene and Output nodes, with no shader yet.
    virtual void populateNewGraph() OVERRIDE FINAL;

protected:
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL;

    virtual void onNetworkEdited() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;

private:
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobStringWPtr _materialPath;
    RendererSupport::RendererCheck _rendererCheck;
    SceneLayerEmitter _sceneLayer;
};

/**
 * @brief The Scene node of a USDEditMaterial's graph: it stands for the node's scene input,
 * which always comes first. It has no ports, and users cannot delete it.
 **/
class ShaderSceneInputNode
    : public NetworkNode {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ShaderSceneInputNode(node);
    }

    explicit ShaderSceneInputNode(NodePtr node);

    virtual bool isGroupInputConnector() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    // A required input left unconnected would stop the viewer rerendering after an edit.
    virtual bool isGroupInputOptional() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    // The lowest key, which no Input is given while this node holds it.
    virtual int getGroupInputOrder() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 0;
    }
};

// Adds the Scene node's layout and registers its plug-in. Main thread, at startup.
void registerShaderSceneInputPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDEditMaterial_h
