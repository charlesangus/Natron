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

#include <functional>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <pxr/pxr.h>

#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/SceneLayerEmitter.h"
#include "Engine/Nodes/Scene/Shaders/RendererSupport.h"
#include "Engine/UndoCommand.h"

PXR_NAMESPACE_OPEN_SCOPE
class UsdStage;
template <class T>
class TfRefPtr;
PXR_NAMESPACE_CLOSE_SCOPE

#define PLUGINID_NATRON_USDEDITMATERIAL "USDEditMaterial"
#define PLUGINID_NATRON_SHADERSCENEINPUT "ShaderSceneInput"

#define kUSDEditMaterialParamMaterialPath "materialPath"
#define kUSDEditMaterialParamLoad "load"
#define kUSDEditMaterialParamResetToScene "resetToScene"

// The input the edited scene comes in on; the Inputs inside bring images in after it.
#define kUSDEditMaterialInputScene 0

NATRON_NAMESPACE_ENTER

class Plugin;

namespace MaterialReader {
struct MaterialDescription;
}

/**
 * @brief What a Load did. loaded is false when nothing changed, and message says why. When
 * needsConfirmation is set, a different material would replace the edits of the one loaded; a
 * load with replaceEdits goes ahead. droppedEdits lists the edits that could not be kept, as their
 * prims are gone or changed.
 **/
struct MaterialLoadReport {
    bool loaded = false;
    bool needsConfirmation = false;
    std::string message;
    std::vector<std::string> droppedEdits;
    std::vector<std::string> warnings;

    // The message, the dropped edits and the warnings, one per line; empty when there are none.
    std::string toString() const;
};

/**
 * @brief One Load of a USDEditMaterial, undone as one step. The first redo() builds the network
 * of the description; when it is of the material already loaded, the edits of the network, the
 * values and links that differ from its baseline, the loaded shaders deleted and the nodes not
 * loaded from the stage, are carried over to it; nodes added inside a loaded Group are not, and
 * the report lists them. The new baseline is the description's. Later undo() and redo() swap the two
 * networks and their baselines, the one out of the graph kept deactivated. Main thread.
 **/
class MaterialLoadCommand
    : public UndoCommand {
public:
    /**
     * @brief Measures the edits of builder's network against its baseline, so the stage is read
     * here and never by redo(). composed is the stage description was read from, for the types
     * of its inputs and the resolved paths of its assets; it may be null. With merge false the
     * network is replaced whole and no edit is kept.
     **/
    MaterialLoadCommand(const NodePtr& builder,
                        const MaterialReader::MaterialDescription& description,
                        const PXR_NS::TfRefPtr<PXR_NS::UsdStage>& composed,
                        bool merge);

    virtual ~MaterialLoadCommand();

    virtual void redo() OVERRIDE FINAL;

    virtual void undo() OVERRIDE FINAL;

    // Whether the network holds edits the load throws away: values, links, deleted or added nodes
    // of a network it replaces whole.
    bool dropsEdits() const;

    // What the first redo() did.
    const MaterialLoadReport& getReport() const;

    // By prim path, the node made for each shader and nodegraph; empty before the first redo().
    std::map<std::string, NodePtr> getLoadedNodes() const;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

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

    // Reads the input scene off the main thread and loads it, replacing the whole network when
    // reset is set; the GUI installs it so the engine has no GUI dependency.
    using LoadHandler = std::function<void(const NodePtr& node, bool reset)>;

    static void setLoadHandler(const LoadHandler& handler);

    // Material Path, trimmed. Any thread.
    std::string getMaterialPathValue() const;

    // Why description cannot be loaded, as the reader put it; empty when it can be.
    static std::string getLoadRefusal(const MaterialReader::MaterialDescription& description);

    /**
     * @brief The command loading description, read from composed (which may be null), or null
     * with report saying why: description is refused, or it is of another material than the one
     * loaded, the network holds edits and replaceEdits is false. With reset the network is
     * replaced whole, even by the material already loaded, and its edits are dropped. Main thread.
     **/
    std::shared_ptr<MaterialLoadCommand> prepareMaterialLoad(const MaterialReader::MaterialDescription& description,
                                                             const PXR_NS::TfRefPtr<PXR_NS::UsdStage>& composed,
                                                             bool replaceEdits,
                                                             MaterialLoadReport* report,
                                                             bool reset = false);

    using PushUndoFunc = std::function<void(const UndoCommandPtr& command)>;

    /**
     * @brief Runs command, when there is one, through push, or the node's undo stack when push is
     * empty, and returns its report, else refused. Either is kept as the last load's report. Main
     * thread.
     **/
    MaterialLoadReport commitMaterialLoad(const std::shared_ptr<MaterialLoadCommand>& command,
                                          const MaterialLoadReport& refused,
                                          const PushUndoFunc& push = PushUndoFunc());

    // prepareMaterialLoad() then commitMaterialLoad(). Main thread.
    MaterialLoadReport loadMaterialFrom(const MaterialReader::MaterialDescription& description,
                                        const PXR_NS::TfRefPtr<PXR_NS::UsdStage>& composed,
                                        bool replaceEdits);

    /**
     * @brief prepareMaterialLoad() of Material Path, read from the input scene at the current
     * frame before returning. No payload is loaded, so a material inside one is refused. Main
     * thread.
     **/
    std::shared_ptr<MaterialLoadCommand> prepareMaterialLoadFromInput(bool replaceEdits,
                                                                      MaterialLoadReport* report,
                                                                      bool reset = false);

    // prepareMaterialLoadFromInput() then commitMaterialLoad(); for scripts. Main thread.
    MaterialLoadReport loadMaterial(bool replaceEdits,
                                    bool reset = false);

    // The toString() of the last load's report. Main thread.
    std::string getLastLoadReport() const;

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
    KnobButtonWPtr _load;
    KnobButtonWPtr _resetToScene;
    std::string _lastLoadReport;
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
