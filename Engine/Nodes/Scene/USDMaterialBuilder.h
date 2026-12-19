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

#ifndef Engine_Nodes_Scene_USDMaterialBuilder_h
#define Engine_Nodes_Scene_USDMaterialBuilder_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <mutex>
#include <utility>
#include <vector>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Scene/SceneLayerEmitter.h"

#define PLUGINID_NATRON_USDMATERIALBUILDER "USDMaterialBuilder"

NATRON_NAMESPACE_ENTER

/**
 * @brief A network builder for shader networks: the shader nodes inside it make one material for
 * each of its targets, and its output is a scene.
 **/
class USDMaterialBuilder
    : public NetworkBuilder {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new USDMaterialBuilder(n);
    }

    USDMaterialBuilder(const NodePtr& node);

    static std::vector<std::string> builderTargets();

    virtual ~USDMaterialBuilder();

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
        return PLUGINID_NATRON_USDMATERIALBUILDER;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "USDMaterialBuilder";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE FINAL;

    virtual DataKindEnum getOutputDataKind() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eDataKindScene;
    }

    // Each input brings in an image an image file port of a shader reads, or geometry whose VDB
    // grids a VDB file port reads.
    virtual DataKindEnum getInputDataKind(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eDataKindPolymorphic;
    }

    virtual bool canRefuseInputKinds() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool inputRefusesDataKind(int inputNb,
                                      DataKindEnum kind,
                                      std::string* reason) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // How many layers the node has authored.
    U64 getSceneLayerAuthorCount() const WARN_UNUSED_RETURN;

    // A new builder holds its Output node, with no shader yet.
    virtual void populateNewGraph() OVERRIDE FINAL;

protected:
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL;

private:
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Keeps the grids the layer of an evaluation context at a time names, for VdbMapStore holds
    // only what someone else keeps.
    void pinVdbMapGrids(double time,
                        std::vector<GeoVDBGridConstPtr> grids);

    KnobStringWPtr _primPath;
    SceneLayerEmitter _sceneLayer;
    std::mutex _vdbPinsMutex;
    // Newest first, by evaluation context and time.
    std::list<std::pair<std::pair<U64, double>, std::vector<GeoVDBGridConstPtr>>> _vdbPins;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDMaterialBuilder_h
