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

#ifndef Engine_Nodes_Scene_USDConfigurePrim_h
#define Engine_Nodes_Scene_USDConfigurePrim_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

// Free of USD, like every node header.

#define PLUGINID_NATRON_USDCONFIGUREPRIM "USDConfigurePrim"

#define kUSDConfigurePrimParamPrimPattern "primPattern"
#define kUSDConfigurePrimParamKind "kind"
#define kUSDConfigurePrimParamFixKindHierarchy "fixKindHierarchy"
#define kUSDConfigurePrimParamActive "active"
#define kUSDConfigurePrimParamInstanceable "instanceable"
#define kUSDConfigurePrimParamHidden "hidden"
#define kUSDConfigurePrimParamSpecifier "specifier"
#define kUSDConfigurePrimParamAssetIdentifier "assetIdentifier"
#define kUSDConfigurePrimParamAssetName "assetName"
#define kUSDConfigurePrimParamAssetVersion "assetVersion"
#define kUSDConfigurePrimParamAssetDependencies "assetDependencies"
#define kUSDConfigurePrimParamAssetInfo "assetInfo"
#define kUSDConfigurePrimParamCustomData "customData"

NATRON_NAMESPACE_ENTER

/**
 * @brief Edits the metadata of the prims a pattern matches: kind, active, instanceable, hidden,
 * specifier, asset info and custom data, as over specs in the node's own layer. Each field writes
 * an opinion only once its toggle (AuthoredKnobSet) is on, and a table writes only its rows, so
 * the node never stamps defaults over its input. Fix Kind Hierarchy gives the ancestors of each
 * configured model the group kind they need for the model hierarchy to hold.
 **/
class USDConfigurePrim
    : public NativeEffectBase {
public:
    enum KindEnum {
        eKindNone = 0,
        eKindAssembly,
        eKindGroup,
        eKindComponent,
        eKindSubcomponent
    };

    enum SpecifierEnum {
        eSpecifierDefine = 0,
        eSpecifierOver,
        eSpecifierClass
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDCONFIGUREPRIM,
        .label = "USDConfigurePrim",
        .description = "Edit the metadata of the prims a pattern matches: kind, active, instanceable, hidden, specifier, asset "
                       "info and custom data. Only the fields whose toggle is on are written.",
        .grouping = PLUGIN_GROUP_USD_EDIT,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDConfigurePrim.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDConfigurePrim(node);
    }

    explicit USDConfigurePrim(NodePtr node);

    virtual ~USDConfigurePrim();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    struct Knobs;
    std::unique_ptr<Knobs> _knobs;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDConfigurePrim_h
