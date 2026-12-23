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

#ifndef Engine_Nodes_Scene_USDGraft_h
#define Engine_Nodes_Scene_USDGraft_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/ScenePathMapping.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDGRAFT "USDGraft"

#define kUSDGraftParamPrimPath "primPath"
#define kUSDGraftParamKind "kind"
#define kUSDGraftParamParentType "parentType"
#define kUSDGraftParamParentSpecifier "parentSpecifier"
#define kUSDGraftParamMakeUnique "makeUnique"
#define kUSDGraftParamDestinationAsParent "destinationAsParent"
#define kUSDGraftParamFrameOffsetMode "frameOffsetMode"
#define kUSDGraftParamFrameOffset "frameOffset"
#define kUSDGraftParamSourceCount "sourceCount"
// The stems of a row's knobs, which the row's number follows (enable1, sourcePath1...).
#define kUSDGraftRowEnable "enable"
#define kUSDGraftRowSourcePath "sourcePath"
#define kUSDGraftRowDestinationPath "destinationPath"
#define kUSDGraftRowKeepPosition "keepPosition"
#define kUSDGraftRowKeepMaterial "keepMaterial"

NATRON_NAMESPACE_ENTER

/**
 * @brief Grafts prims of its Source input, each with everything under it, into its Main input's
 * scene. Each enabled row names a Source Path and a Destination Path, which is appended to Prim
 * Path. With Destination As Parent on, /geo/sphere grafts as <Prim Path>/<Destination Path>/sphere;
 * off, as <Prim Path>/<Destination Path> itself.
 *
 * A graft is a definition at its path that internally references the source in a layer stacking
 * Source's whole stack, so it follows upstream edits. Where the path already holds a Main prim, the
 * two compose, Main's local opinions stronger than the referenced graft; Make Unique instead gives
 * the graft the first "_<n>" suffix free of Main's prims and of the other rows' grafts, rows taken
 * in order. Missing ancestors are authored with Parent Type and Parent Specifier, and the Prim Path
 * prim, when the node creates it, with Kind.
 *
 * A relationship or connection of a grafted prim that points into a prim another row grafts
 * follows that graft; one into the project's Materials Scope carries the material along to Main's
 * Materials Scope. Any other target leaving the graft is dropped with a node warning, as is a row
 * whose Source Path Source does not define, which grafts nothing. A blank or disabled row and an
 * unconnected Source contribute nothing. An invalid Prim Path, Source Path or Destination Path, and
 * a row that would graft at /, are node errors.
 *
 * A row with Keep Position on grafts its prim where the Source scene has it in world space,
 * not where the new parent puts it: the node authors a transform op on the grafted prim, in a layer
 * above the graft, that cancels the difference between the two parents' world transforms. It is
 * sampled over the project's frame range when either parent's transform might change in time. A
 * grafted prim that is not transformable gets a node warning and no op.
 *
 * One time offset applies to every row's samples, in frames at the project's frame rate. Frame
 * Offset Mode picks it: Match Start Times moves Source's start time onto Main's, Offset moves the
 * samples by Frame Offset, and Match And Offset does both.
 **/
class USDGraft
    : public NativeEffectBase,
      public ScenePathMapping {
public:
    enum KindEnum {
        eKindNone = 0,
        eKindGroup,
        eKindAssembly,
        eKindComponent,
        eKindSubcomponent
    };

    enum ParentTypeEnum {
        eParentTypeXform = 0,
        eParentTypeScope,
        eParentTypeNone
    };

    enum ParentSpecifierEnum {
        eParentSpecifierDefine = 0,
        eParentSpecifierOver
    };

    enum FrameOffsetModeEnum {
        eFrameOffsetModeMatchStartTimes = 0,
        eFrameOffsetModeOffset,
        eFrameOffsetModeMatchAndOffset
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Main", .kind = eDataKindScene },
        InputSpec { .label = "Source", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDGRAFT,
        .label = "USDGraft",
        .description = "Graft prims of the Source scene, each with everything under it, into the Main scene. Each row "
                       "names a source prim and where it goes, under Prim Path. Relationships and connections between "
                       "grafted prims follow them, and material bindings into the Materials Scope are carried along.",
        .grouping = PLUGIN_GROUP_USD_EDIT,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDGraft.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDGraft(node);
    }

    explicit USDGraft(NodePtr node);

    virtual ~USDGraft();

    // The node defines no prim of its own: Prim Path may well be Main's.
    virtual std::string getDefinedPrimPath() const OVERRIDE FINAL;

    /**
     * @brief For a path at or under a graft, the path in Source (input 1) it was grafted from, and
     * the same path in Main (input 0) when the graft composed with a prim Main held there, else
     * nothing; for a path under the Materials Scope root passed through, the same path in both;
     * for any other path, the same path in Main and nothing in Source. The grafts are those the
     * last evaluation authored for the same knobs, or else those the knobs alone give, without the
     * suffixes Make Unique takes from Main's prims: those are learned on the first evaluation.
     **/
    virtual std::string mapToInputPath(int inputNb, const std::string& outputPath) const OVERRIDE FINAL;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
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

    // The knob values renderScene() reads; defined in USDGraft.cpp.
    struct Knobs;

    bool readKnobs(double time,
                   ViewIdx view,
                   Knobs* knobs,
                   std::string* errorMessage) const;

    /**
     * @brief The (source, grafted) paths of the grafts on context at time and view, in row order:
     * what the last evaluation of context, or failing that of any context, authored for the same
     * knobs, else what the knobs alone give. False when the knobs name none or are invalid.
     * composed, when given, receives the grafted paths that composed with a prim Main held there,
     * and passedThrough the name of the root passed through at its own path, both as that
     * evaluation found them and empty when the knobs alone give the grafts.
     **/
    bool getGrafts(double time,
                   ViewIdx view,
                   U64 context,
                   std::vector<std::pair<std::string, std::string>>* grafts,
                   std::vector<std::string>* composed = nullptr,
                   std::string* passedThrough = nullptr) const;

    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDGraft_h
