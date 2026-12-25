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

#ifndef Engine_Nodes_Scene_USDInstanceOverlap_h
#define Engine_Nodes_Scene_USDInstanceOverlap_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PrimSelector.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDINSTANCEOVERLAP "USDInstanceOverlap"

#define kUSDInstanceOverlapParamInstancer "instancer"
#define kUSDInstanceOverlapParamShape "shape"
#define kUSDInstanceOverlapParamPadding "padding"
#define kUSDInstanceOverlapParamUpAxis "upAxis"
#define kUSDInstanceOverlapParamMode "mode"
#define kUSDInstanceOverlapParamPriority "priority"
#define kUSDInstanceOverlapParamPriorityAttribute "priorityAttribute"
#define kUSDInstanceOverlapParamSeed "seed"
#define kUSDInstanceOverlapParamIterations "iterations"
#define kUSDInstanceOverlapParamLeftoverAction "leftoverAction"
#define kUSDInstanceOverlapParamHideInstead "hideInstead"
#define kUSDInstanceOverlapParamOutputGroup "outputGroup"
#define kUSDInstanceOverlapParamCollisionPattern "collisionPattern"
#define kUSDInstanceOverlapParamCollisionPurpose "collisionPurpose"

NATRON_NAMESPACE_ENTER

/**
 * @brief Removes the overlapping instances of the point instancers a pattern selects, or pushes
 * them apart, through the InstanceOverlap helper. Each instance is its prototype's bounds at the
 * Collision Purpose (UsdGeomBBoxCache) under its world transform. The instances are solved once,
 * at the first frame of the project's frame range; instances the input already hides or
 * deactivates never collide.
 *
 * Remove authors the instancer's per-instance arrays (protoIndices, ids, positions, orientations,
 * scales, velocities, accelerations, angular velocities and the vertex and varying primvars) with
 * the losers taken out, at each of their time samples, matched by id. An instancer without ids
 * gets the original indices of the kept instances as its ids, so the input's invisibleIds and
 * inactiveIds still name the same instances. Hide Instead adds the losers to invisibleIds instead.
 * Push authors moved positions, re-projected onto the closest point of the Collision Pattern
 * prims (SceneRayCaster). An Output Group keeps every instance and authors a per-instance int
 * primvar of that name, 1 on the removed and pushed instances.
 **/
class USDInstanceOverlap
    : public NativeEffectBase {
public:
    enum CollisionPurposeEnum {
        eCollisionPurposeDefault = 0,
        eCollisionPurposeRender,
        eCollisionPurposeProxy
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDINSTANCEOVERLAP,
        .label = "USDInstanceOverlap",
        .description = "Remove the overlapping instances of point instancers, or push them apart. Each instance is tested "
                       "as its prototype's bounds, turned and scaled with it. Remove takes the losers out of the "
                       "instancer's arrays, or hides them with Hide Instead; Push moves instances apart, onto the "
                       "Collision Pattern prims when it is set. The instances are solved at the first frame of the "
                       "project's frame range.",
        .grouping = PLUGIN_GROUP_USD_EDIT,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDInstanceOverlap.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
        .primPathKnob = kUSDInstanceOverlapParamInstancer,
        .primPathKnobTakesPattern = true,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDInstanceOverlap(node);
    }

    explicit USDInstanceOverlap(NodePtr node);

    virtual ~USDInstanceOverlap();

    // How many times the instancers were read and solved, for tests.
    U64 getSolveCount() const;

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

    void updateVisibility();

    // The last solve, keyed on what it read; defined in USDInstanceOverlap.cpp.
    struct SolveCache;

    PrimSelector _instancer;
    PrimSelector _collisionPattern;
    KnobChoiceWPtr _shape;
    KnobDoubleWPtr _padding;
    KnobChoiceWPtr _upAxis;
    KnobChoiceWPtr _mode;
    KnobChoiceWPtr _priority;
    KnobStringWPtr _priorityAttribute;
    KnobIntWPtr _seed;
    KnobIntWPtr _iterations;
    KnobChoiceWPtr _leftoverAction;
    KnobBoolWPtr _hideInstead;
    KnobStringWPtr _outputGroup;
    KnobChoiceWPtr _collisionPurpose;
    PrimPatternCache _instancerMatches;
    PrimPatternCache _collisionMatches;
    std::unique_ptr<SolveCache> _solveCache;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDInstanceOverlap_h
