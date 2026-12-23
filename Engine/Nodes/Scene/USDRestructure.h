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

#ifndef Engine_Nodes_Scene_USDRestructure_h
#define Engine_Nodes_Scene_USDRestructure_h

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
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/ScenePathMapping.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDRESTRUCTURE "USDRestructure"

#define kUSDRestructureParamPrimPattern "primPattern"
#define kUSDRestructureParamOperation "operation"
#define kUSDRestructureParamNewParent "newParent"
#define kUSDRestructureParamCreateParents "createParents"
#define kUSDRestructureParamParentType "parentType"
#define kUSDRestructureParamParentSpecifier "parentSpecifier"
#define kUSDRestructureParamOnlyDefineMissing "onlyDefineMissing"
#define kUSDRestructureParamMethod "method"
#define kUSDRestructureParamInvalidRelocate "invalidRelocate"
#define kUSDRestructureParamOldName "oldName"
#define kUSDRestructureParamNewName "newName"
#define kUSDRestructureParamSourceMode "sourceMode"
#define kUSDRestructureParamTotalNumber "totalNumber"
#define kUSDRestructureParamDuplicateName "duplicateName"
#define kUSDRestructureParamSeparateDestination "separateDestination"
#define kUSDRestructureParamDestination "destination"
#define kUSDRestructureParamParentKind "parentKind"
#define kUSDRestructureParamReferenceType "referenceType"
#define kUSDRestructureParamInstanceable "instanceable"
#define kUSDRestructureParamPivot "pivot"
#define kUSDRestructureParamCumulative "cumulative"
#define kUSDRestructureParamRecordCustomData "recordCustomData"
#define kUSDRestructureParamCustomDataName "customDataName"
#define kUSDRestructureParamCollectionPrim "collectionPrim"
#define kUSDRestructureParamCollectionName "collectionName"
#define kUSDRestructureParamPromoteCollections "promoteCollections"
#define kUSDRestructureParamPromoteSourceCollections "promoteSourceCollections"
#define kUSDRestructureParamRemoveReferences "removeReferences"
#define kUSDRestructureParamRemovePayloads "removePayloads"
#define kUSDRestructureParamRemoveInherits "removeInherits"
#define kUSDRestructureParamRemoveSpecializes "removeSpecializes"

NATRON_NAMESPACE_ENTER

/**
 * @brief Whether name fits oldPattern, which is literal text where each "*" stands for any run of
 * characters, empty included. A blank oldPattern fits every name.
 **/
bool matchesOldName(const std::string& oldPattern,
                    const std::string& name);

/**
 * @brief The name a prim called name, the index-th match, takes under oldPattern and newPattern,
 * or an empty string when name does not fit oldPattern (matchesOldName()). In newPattern "@name"
 * is name, "@index" is index in decimal, and the k-th "*" is the text the k-th "*" of oldPattern
 * matched, each "*" of oldPattern taking the shortest run that lets the rest fit. A "*" of
 * newPattern with no counterpart in oldPattern is kept as is. The result is not checked as a prim
 * name, and is empty too when newPattern expands to nothing.
 **/
std::string computeRenamedName(const std::string& oldPattern,
                               const std::string& newPattern,
                               const std::string& name,
                               int index);

/**
 * @brief The name pattern gives the copy-th of numCopy copies of the src-th of numSrc sources,
 * named srcName at srcPath: "@copy", "@numcopy", "@src", "@numsrc", "@srcname" and "@srcpath"
 * stand for those values, the longest token taken where several fit, and the rest is kept as is.
 * The result is not checked as a prim name.
 **/
std::string computeDuplicateName(const std::string& pattern,
                                 int copy,
                                 int numCopy,
                                 int src,
                                 int numSrc,
                                 const std::string& srcName,
                                 const std::string& srcPath);

/**
 * @brief Restructures the namespace of its input scene: Reparent moves the prims Prim Pattern
 * matches under New Parent, outermost matches first, a match under another match moving with it.
 * Each move is authored in the node's layer as a USD relocate when Method allows and the move is
 * valid as one (SceneOps::canRelocate()), and otherwise as a definition at the new path that
 * internally references the old one, which is deactivated (SceneOps::authorMoves()).
 * Relationships and connections that point into or out of a moved prim are retargeted.
 *
 * A target that already holds a prim, two matches with one target, a New Parent at or under a
 * match, a missing New Parent with Create Parents off and an invalid pattern are node errors. A
 * move Method Relocate cannot author is reported per Invalid Relocate.
 *
 * Rename moves each match whose name fits Old Name to the name New Name gives it, in the same
 * parent, with the same Method; a match under a renamed match is renamed too, outermost first. A
 * result that is not a valid prim name, a target that already holds a prim and two matches with
 * one target are node errors.
 *
 * Duplicate defines Total Number copies of each outermost match, beside it or under Destination,
 * each with a Reference Type arc to the match and named by Duplicate Name. Source Mode says
 * whether the matches count as copies and what active and visibility the matches and the copies
 * get. Links inside a match follow each copy through the arc; links from inside a match to
 * outside it keep their targets. A copy name that is not a valid prim name, that holds a prim
 * already or that another copy takes, and a Destination at or under a match are node errors.
 *
 * The transform knobs give each copy an xformOp:transform:duplicate op, first in its op order
 * and so applied after the match's own ops, which follow it. With Cumulative the n-th copy made
 * (counting from 1, so the match under Source Mode First Duplicate is not one) is transformed n
 * times over, else once. A match that cannot hold a transform is copied untransformed, with a
 * warning unless the transform is the identity.
 *
 * Record Custom Data gives each match that has copies a string array under customData Name in its
 * customData, the paths of its copies. Collection Prim, when set, holds a UsdCollectionAPI
 * collection called Collection Name that includes every copy, and is defined per Create Parents
 * when missing. Promote Collections is a space separated list of patterns, "*" standing for any
 * run of characters, and copies each collection on or under a match whose name fits one onto
 * Collection Prim: its targets under the match are rewritten to each copy, the others kept, and
 * collections of one name are merged, a promoted one named Collection Name into the copies
 * collection. Promote Source Collections adds the original targets too. A collection in
 * expression mode cannot be rewritten and is skipped with a warning.
 **/
class USDRestructure
    : public NativeEffectBase,
      public ScenePathMapping {
public:
    enum OperationEnum {
        eOperationReparent = 0,
        eOperationRename,
        eOperationDuplicate,
        eOperationRemoveArcs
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

    enum MethodEnum {
        eMethodAuto = 0,
        eMethodRelocate,
        eMethodReference
    };

    enum InvalidRelocateEnum {
        eInvalidRelocateDoNothing = 0,
        eInvalidRelocateMessage,
        eInvalidRelocateWarning,
        eInvalidRelocateError
    };

    enum SourceModeEnum {
        // The matches are deactivated, and the copies authored active.
        eSourceModeDeactivate = 0,
        // The matches are made invisible, and the copies authored visible (inherited).
        eSourceModeHide,
        // Each match is copy 0 and is left as it is; Total Number counts it.
        eSourceModeFirstDuplicate,
        // The matches are made classes (abstract); the copies get nothing more.
        eSourceModeClasses,
        // The matches are inactive already; the copies are authored active.
        eSourceModeDeactivated,
        // The matches are invisible already; the copies are authored visible (inherited).
        eSourceModeHidden
    };

    enum ReferenceTypeEnum {
        eReferenceTypeReference = 0,
        eReferenceTypeInherits,
        eReferenceTypeSpecializes
    };

    enum ParentKindEnum {
        eParentKindAutomatic = 0,
        eParentKindNone,
        eParentKindAssembly,
        eParentKindGroup,
        eParentKindComponent,
        eParentKindSubcomponent
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDRESTRUCTURE,
        .label = "USDRestructure",
        .description = "Restructure the scene's namespace. Reparent moves the prims a pattern selects (a USD path "
                       "expression) under New Parent, with everything beneath them, and keeps the relationships and "
                       "connections that point into or out of them. A move is authored as a USD relocate where that "
                       "is valid, or as a reference to the old path, which is deactivated. Rename renames them, and "
                       "Duplicate makes copies of them, each composing its source through a USD arc.",
        .grouping = PLUGIN_GROUP_USD_EDIT,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDRestructure.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
        .primPathKnob = kUSDRestructureParamPrimPattern,
        .primPathKnobTakesPattern = true,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDRestructure(node);
    }

    explicit USDRestructure(NodePtr node);

    virtual ~USDRestructure();

    // The node defines no prim of its own: the parents it creates hold no opinions of the node's.
    virtual std::string getDefinedPrimPath() const OVERRIDE FINAL;

    /**
     * @brief Where the prim at outputPath in the node's scene was in input 0's scene, undoing the
     * moves the knobs name (a pattern of plain paths) or the last evaluation authored. Empty for a
     * path a move vacated and for any other input.
     **/
    virtual std::string mapToInputPath(int inputNb, const std::string& outputPath) const OVERRIDE FINAL;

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
    virtual SceneEvaluationContext getSceneInputContext(int inputNb,
                                                        const SceneEvaluationContext& ctx,
                                                        double time,
                                                        ViewIdx view) const OVERRIDE FINAL;
    virtual void mapSceneInputReach(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    const std::vector<std::string>& in,
                                    std::vector<std::string>* out) const OVERRIDE FINAL;

    void refreshKnobVisibility();

    /**
     * @brief The (source, target) paths of the moves the node makes on context at time and view:
     * from the knobs alone when Prim Pattern is a union of plain paths, else what the last
     * evaluation of context, or failing that of any context, authored for the same Prim Pattern
     * and New Parent. False when there are none to tell.
     **/
    bool getMoves(double time,
                  ViewIdx view,
                  U64 context,
                  std::vector<std::pair<std::string, std::string>>* moves) const;

    // The moves each evaluation context last authored; defined in USDRestructure.cpp.
    struct MoveMemo;

    // What renderScene() has resolved for Duplicate; defined in USDRestructure.cpp.
    struct DuplicateInputs;

    StatusEnum renderDuplicates(const SceneRenderActionArgs& args,
                                const DuplicateInputs& inputs,
                                ScenePayload* outputScene,
                                std::string* errorMessage);

    // What renderScene() has resolved for Remove Arcs; defined in USDRestructure.cpp.
    struct RemoveArcsInputs;

    StatusEnum renderRemoveArcs(const SceneRenderActionArgs& args,
                                const RemoveArcsInputs& inputs,
                                ScenePayload* outputScene,
                                std::string* errorMessage);

    PrimSelector _primPattern;
    KnobChoiceWPtr _operation;
    KnobStringWPtr _newParent;
    KnobBoolWPtr _createParents;
    KnobChoiceWPtr _parentType;
    KnobChoiceWPtr _parentSpecifier;
    KnobBoolWPtr _onlyDefineMissing;
    KnobChoiceWPtr _method;
    KnobChoiceWPtr _invalidRelocate;
    KnobBoolWPtr _removeReferences;
    KnobBoolWPtr _removePayloads;
    KnobBoolWPtr _removeInherits;
    KnobBoolWPtr _removeSpecializes;
    KnobStringWPtr _oldName;
    KnobStringWPtr _newName;
    KnobChoiceWPtr _sourceMode;
    KnobIntWPtr _totalNumber;
    KnobStringWPtr _duplicateName;
    KnobBoolWPtr _separateDestination;
    KnobStringWPtr _destination;
    KnobChoiceWPtr _parentKind;
    KnobChoiceWPtr _referenceType;
    KnobBoolWPtr _instanceable;
    SceneTransformKnobs _transform;
    KnobDoubleWPtr _pivot;
    KnobBoolWPtr _cumulative;
    KnobBoolWPtr _recordCustomData;
    KnobStringWPtr _customDataName;
    KnobStringWPtr _collectionPrim;
    KnobStringWPtr _collectionName;
    KnobStringWPtr _promoteCollections;
    KnobBoolWPtr _promoteSourceCollections;
    PrimPatternCache _matches;
    std::unique_ptr<MoveMemo> _moveMemo;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDRestructure_h
