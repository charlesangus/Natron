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

#ifndef Engine_Nodes_Scene_USDAssignMaterial_h
#define Engine_Nodes_Scene_USDAssignMaterial_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneLayerMemo.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDASSIGNMATERIAL "USDAssignMaterial"

#define kUSDAssignMaterialParamMode "mode"
#define kUSDAssignMaterialParamPrimPattern "primPattern"
#define kUSDAssignMaterialParamReplaceMaterial "replaceMaterial"
#define kUSDAssignMaterialParamMaterialPath "materialPath"
#define kUSDAssignMaterialParamPurpose "purpose"
#define kUSDAssignMaterialParamStrength "strength"

#define kUSDAssignMaterialInputScene 0
#define kUSDAssignMaterialInputMaterial 1

NATRON_NAMESPACE_ENTER

struct SceneLayerEdit;

/**
 * @brief Binds one material to the prims a prim pattern names. Matches are grouped by root prim,
 * and each root gets one collection naming its matches plus one collection-based binding to the
 * material (SceneNodeAuthoring::authorCollectionBinding), named after the node, so a later
 * re-parent repairs one relationship per root. Each binding is written as the strongest on its
 * root, so of two assigns on the same root the later node wins.
 *
 * With the Material input connected, its root prims are grafted under the project's Materials
 * Scope (a root named like the scope passes through) and stacked on the scene, and the first
 * material in them, depth first, is bound. Otherwise Material Path names a material already in the
 * scene. Matches inside the scope are skipped with a warning, as is a pattern matching nothing.
 *
 * In Replace mode no geometry is named: every direct and collection-based binding to the materials
 * Replace Material matches is pointed at the material instead, in the node's layer, keeping the
 * binding's collection and strength. Bindings inside native instances cannot be edited from outside
 * and are kept with a warning.
 **/
class USDAssignMaterial
    : public NativeEffectBase {
public:
    enum ModeEnum {
        eModeAssign = 0,
        eModeReplace
    };

    enum PurposeEnum {
        ePurposeAll = 0,
        ePurposeFull,
        ePurposePreview
    };

    enum StrengthEnum {
        eStrengthStrongerThanDescendants = 0,
        eStrengthWeakerThanDescendants
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
        InputSpec { .label = "Material", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDASSIGNMATERIAL,
        .label = "USDAssignMaterial",
        .description = "Bind a material to the prims a pattern names (paths, with * and ? wildcards). Connect a "
                       "USDPreviewSurface to the Material input to place it in the project's Materials Scope and bind it, "
                       "or name a material already in the scene with Material Path. Each matched root prim gets one "
                       "collection and one binding, which later nodes keep when they move the prims. In Replace mode, "
                       "everything bound to the materials Replace Material names is bound to the material instead.",
        .grouping = PLUGIN_GROUP_USD_MATERIALS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDAssignMaterial.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDAssignMaterial(node);
    }

    explicit USDAssignMaterial(NodePtr node);

    static std::string getBindingName(const std::string& fullyQualifiedName);

    virtual ~USDAssignMaterial();

    // How many times the pattern was matched on a stage rather than taken from the last matches.
    U64 getPatternQueryCount() const;

    // How many times the matches were walked on a stage for their roots, instances and bindings.
    U64 getMatchWalkCount() const;

    // How many times the Material input's stage was searched for its material.
    U64 getMaterialSearchCount() const;

    // How many evaluations borrowed a stage of the Scene input.
    U64 getStageBorrowCount() const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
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

    void refreshMaterialPathEnabled();
    void refreshModeKnobs();

    KnobChoiceWPtr _mode;
    KnobStringWPtr _primPattern;
    KnobStringWPtr _replaceMaterial;
    KnobStringWPtr _materialPath;
    KnobChoiceWPtr _purpose;
    KnobChoiceWPtr _strength;
    // Mutable for mapSceneInputReach(), which reads what the last graft of a context named.
    mutable SceneGraftMemo _graftMemo;
    PrimPatternCache _patternMatches;
    PrimPatternCache _replaceMatches;

    // The last placement read for a projection in Geometry space, which costs frames x gprims.
    struct PlacementMemo;
    std::unique_ptr<PlacementMemo> _placementMemo;

    // The roots, instances and bindings the last walk of the matches found, or in Replace mode the
    // bindings to the old materials and the prims they reach, by input structure.
    struct WalkMemo;
    std::unique_ptr<WalkMemo> _walkMemo;

    std::atomic<U64> _stageBorrowCount { 0 };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDAssignMaterial_h
