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

#ifndef Engine_Nodes_Scene_USDComponentMaterial_h
#define Engine_Nodes_Scene_USDComponentMaterial_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneLayerMemo.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDCOMPONENTMATERIAL "USDComponentMaterial"

#define kUSDComponentMaterialParamFile "file"
#define kUSDComponentMaterialParamReload "reload"
#define kUSDComponentMaterialParamSourceRoot "sourceRoot"
#define kUSDComponentMaterialParamVariantSet "variantSet"
#define kUSDComponentMaterialParamVariantName "variantName"
#define kUSDComponentMaterialParamTargetPattern "targetPattern"
#define kUSDComponentMaterialParamMatchBy "matchBy"

#define kUSDComponentMaterialInputScene 0
#define kUSDComponentMaterialInputLook 1

NATRON_NAMESPACE_ENTER

/**
 * @brief Adds the material part of a USD component to the scene: a layer of its own, tagged as
 * the component's material, stacked over the Scene input so the geometry below it stays and
 * travels to the output. The layer holds a look baked from the Look input, or from the File
 * while the input is unconnected (SceneLook::bakeLook, with the materials under the source root
 * in a scope named mtl). The look's bindings land on every prim the Target Pattern matches in the
 * Scene input, by path or by name (SceneLook::matchByName), and its materials land once, each
 * directly under /ASSET/mtl. When /ASSET has a geometry variant set, the pattern is matched with
 * each of its variants selected in turn and the look lands on the union of the matches, its
 * geometry as overs, so it binds every geometry variant whichever one is selected. With a Variant Name the look is authored as that variant of the Variant Set on
 * /ASSET; the viewer shows it through a layer flagged as context (SceneLayerEntry::context) that
 * publishing leaves out. The look is read without loading any payload. The node checks the result
 * (SceneLook::checkLook) and warns about the prims the look binds that the geometry lacks, or that
 * a stronger opinion binds to another material.
 **/
class USDComponentMaterial
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
        InputSpec { .label = "Look", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDCOMPONENTMATERIAL,
        .label = "USDComponentMaterial",
        .description = "Add the materials of a USD component to the scene under /ASSET, from the Look input or a look file, "
                       "as a variant of the component's materials. The geometry below stays in the scene.",
        .grouping = PLUGIN_GROUP_USD_COMPOSITION,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDComponentMaterial.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDComponentMaterial(node);
    }

    explicit USDComponentMaterial(NodePtr node);

    virtual ~USDComponentMaterial();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual SceneEvaluationContext getSceneInputContext(int inputNb,
                                                        const SceneEvaluationContext& ctx,
                                                        double time,
                                                        ViewIdx view) const OVERRIDE FINAL;
    virtual void mapSceneInputReach(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    const std::vector<std::string>& in,
                                    std::vector<std::string>* out) const OVERRIDE FINAL;

    std::string getDefaultVariantName() const;
    void refreshKnobsEnabled();
    void reloadFile();
    // The geometry variant set on /ASSET in upstream and its variants, none when it has no such
    // set: the set the strongest geometry part names (SceneComponentPart::variantSet), else the
    // geo set of a component whose layers carry no part tags.
    bool findGeoVariants(const ScenePayload& upstream,
                         const SceneEvaluationContext& context,
                         std::string* variantSet,
                         std::vector<std::string>* variants,
                         std::string* errorMessage);

    KnobFileWPtr _file;
    KnobButtonWPtr _reload;
    KnobStringWPtr _sourceRoot;
    KnobStringWPtr _variantSet;
    KnobStringWPtr _variantName;
    PrimSelector _targetPattern;
    KnobChoiceWPtr _matchBy;
    // The layer holding the variant's selection, kept apart from the one the node's own memo
    // holds so that a change of selection re-authors only it.
    SceneLayerMemo _selectionMemo;

    // The look last baked, and what checking it found; defined with USD in the source file.
    struct Memo;
    std::unique_ptr<Memo> _memo;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDComponentMaterial_h
