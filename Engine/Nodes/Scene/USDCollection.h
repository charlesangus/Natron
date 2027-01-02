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

#ifndef Engine_Nodes_Scene_USDCollection_h
#define Engine_Nodes_Scene_USDCollection_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDCOLLECTION "USDCollection"

#define kUSDCollectionParamCollectionName "collectionName"
#define kUSDCollectionParamCreatePrimIfMissing "createPrimIfMissing"
#define kUSDCollectionParamExpansionRule "expansionRule"
#define kUSDCollectionParamIncludeRoot "includeRoot"
#define kUSDCollectionParamIncludes "includes"
#define kUSDCollectionParamAddExclusions "addExclusions"
#define kUSDCollectionParamExcludes "excludes"
#define kUSDCollectionParamPatternIsPathExpression "patternIsPathExpression"
#define kUSDCollectionParamIncludeInstanceProxies "includeInstanceProxies"

NATRON_NAMESPACE_ENTER

/**
 * @brief Authors one USD collection (UsdCollectionAPI) on a prim of its input scene. Includes and
 * Excludes are prim patterns resolved against the input's composed stage at every evaluation and
 * written as the collection's includes and excludes targets; with Pattern Is Path Expression on,
 * the Includes text is written as the collection's membershipExpression instead. A collection of
 * the same name already on the prim is replaced. Other nodes' prim patterns can name the
 * collection as /prim.collection:name or %name.
 **/
class USDCollection
    : public NativeEffectBase {
public:
    enum ExpansionRuleEnum {
        eExpansionRuleExplicitOnly = 0,
        eExpansionRuleExpandPrims,
        eExpansionRuleExpandPrimsAndProperties
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDCOLLECTION,
        .label = "USDCollection",
        .description = "Author a USD collection on a prim of the input scene: a named set of prims, given by an Includes "
                       "pattern and an optional Excludes pattern (USD path expressions), that light linking, material "
                       "binding and other nodes' prim patterns can refer to as /prim.collection:name or %name. "
                       "The patterns are resolved to prims at every evaluation; with Pattern Is Path Expression on, "
                       "the Includes text is stored as the collection's membership expression and USD evaluates it.",
        .grouping = PLUGIN_GROUP_USD_EDIT,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDCollection.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
        .primPathKnob = kSceneParamPrimPath,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDCollection(node);
    }

    explicit USDCollection(NodePtr node);

    virtual ~USDCollection();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void refreshKnobs();

    KnobStringWPtr _collectionName;
    KnobStringWPtr _primPath;
    KnobBoolWPtr _createPrimIfMissing;
    KnobChoiceWPtr _expansionRule;
    KnobBoolWPtr _includeRoot;
    PrimSelector _includes;
    KnobBoolWPtr _addExclusions;
    PrimSelector _excludes;
    KnobBoolWPtr _patternIsPathExpression;
    KnobBoolWPtr _includeInstanceProxies;
    PrimPatternCache _includeMatches;
    PrimPatternCache _excludeMatches;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDCollection_h
