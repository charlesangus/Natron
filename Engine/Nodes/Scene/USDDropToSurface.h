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

#ifndef Engine_Nodes_Scene_USDDropToSurface_h
#define Engine_Nodes_Scene_USDDropToSurface_h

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
#include "Engine/Nodes/Scene/PrimSelector.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDDROPTOSURFACE "USDDropToSurface"

#define kUSDDropToSurfaceParamPrimPattern "primPattern"
#define kUSDDropToSurfaceParamCollisionPattern "collisionPattern"
#define kUSDDropToSurfaceParamCollisionPurpose "collisionPurpose"
#define kUSDDropToSurfaceParamDirection "direction"
#define kUSDDropToSurfaceParamCustomDirection "customDirection"
#define kUSDDropToSurfaceParamContact "contact"
#define kUSDDropToSurfaceParamAlignToNormal "alignToNormal"
#define kUSDDropToSurfaceParamUpAxis "upAxis"
#define kUSDDropToSurfaceParamAlignAmount "alignAmount"
#define kUSDDropToSurfaceParamOffset "offset"
#define kUSDDropToSurfaceParamSearchFromAbove "searchFromAbove"
#define kUSDDropToSurfaceParamMaxDistance "maxDistance"
#define kUSDDropToSurfaceParamMissAction "missAction"

NATRON_NAMESPACE_ENTER

/**
 * @brief Drops prims and point instances onto the surfaces below them (SceneDrop): each moves
 * along Direction until it touches the Collision Scene's meshes, or those of the Scene input
 * other than what is dropped when the Collision Scene input is not connected.
 *
 * A dropped prim gets an xformOp:transform:<node name> op holding its new world matrix, with
 * resetXformStack before it. Dropped instances get new positions, and orientations when they
 * align, on their instancer. The node solves at the first frame of the project's frame range, and
 * at every frame of it when what is dropped or what it lands on varies over time.
 **/
class USDDropToSurface
    : public NativeEffectBase {
public:
    enum CollisionPurposeEnum {
        eCollisionPurposeDefault = 0,
        eCollisionPurposeRender,
        eCollisionPurposeProxy
    };

    enum UpAxisEnum {
        eUpAxisPositiveX = 0,
        eUpAxisPositiveY,
        eUpAxisPositiveZ,
        eUpAxisNegativeX,
        eUpAxisNegativeY,
        eUpAxisNegativeZ
    };

    enum MissActionEnum {
        eMissActionLeaveInPlace = 0,
        eMissActionHide,
        eMissActionDeactivate
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
        InputSpec { .label = "Collision Scene", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDDROPTOSURFACE,
        .label = "USDDropToSurface",
        .description = "Drop prims and point instances onto the surfaces below them, such as props onto terrain. Each one "
                       "moves along Direction until its bounds or its pivot touch the Collision Scene, or the rest of the "
                       "Scene input when the Collision Scene is not connected, and can turn to follow the surface.",
        .grouping = PLUGIN_GROUP_USD_EDIT,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDDropToSurface.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
        .primPathKnob = kUSDDropToSurfaceParamPrimPattern,
        .primPathKnobTakesPattern = true,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDDropToSurface(node);
    }

    explicit USDDropToSurface(NodePtr node);

    virtual ~USDDropToSurface();

    // How many times the inputs were read and solved, for tests.
    U64 getSolveCount() const;

    // How many frames the last solve dropped at, for tests: one when nothing it reads may move.
    std::size_t getSolvedFrameCount() const;

    // The xformOp:transform:... name the node authors where the prim has no op of that name yet.
    std::string getBaseOpName() const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    // Its layer holds xform ops, visibility, active and instancer arrays on existing prims.
    virtual bool mayAuthorRenderSettingsScope() const OVERRIDE FINAL
    {
        return false;
    }
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void updateVisibility();

    // The last solve, keyed on what it read; defined in USDDropToSurface.cpp.
    struct SolveCache;

    PrimSelector _primPattern;
    PrimSelector _collisionPattern;
    KnobChoiceWPtr _collisionPurpose;
    KnobChoiceWPtr _direction;
    KnobDoubleWPtr _customDirection;
    KnobChoiceWPtr _contact;
    KnobBoolWPtr _alignToNormal;
    KnobChoiceWPtr _upAxis;
    KnobDoubleWPtr _alignAmount;
    KnobDoubleWPtr _offset;
    KnobBoolWPtr _searchFromAbove;
    KnobDoubleWPtr _maxDistance;
    KnobChoiceWPtr _missAction;
    PrimPatternCache _primMatches;
    PrimPatternCache _collisionMatches;
    std::unique_ptr<SolveCache> _solveCache;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDDropToSurface_h
