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

#ifndef Engine_Nodes_Scene_USDModifyPointInstances_h
#define Engine_Nodes_Scene_USDModifyPointInstances_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PrimSelector.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDMODIFYPOINTINSTANCES "USDModifyPointInstances"

#define kUSDModifyPointInstancesParamInstances "instances"
#define kUSDModifyPointInstancesParamInstancer "instancer"
#define kUSDModifyPointInstancesParamModifyUsing "modifyUsing"
#define kUSDModifyPointInstancesParamGroup "group"
#define kUSDModifyPointInstancesParamUseImportFrame "useImportFrame"
#define kUSDModifyPointInstancesParamImportFrame "importFrame"
#define kUSDModifyPointInstancesParamSnippet "snippet"
#define kUSDModifyPointInstancesParamAddDuplicates "addDuplicates"
#define kUSDModifyPointInstancesParamSkipValidation "skipValidation"
#define kUSDModifyPointInstancesParamEnableTransform "enableTransform"
#define kUSDModifyPointInstancesParamTransformModifyUsing "transformModifyUsing"
#define kUSDModifyPointInstancesParamMatchByID "matchByID"
#define kUSDModifyPointInstancesParamTransformGroup "transformGroup"
#define kUSDModifyPointInstancesParamTransformOrder "transformOrder"
#define kUSDModifyPointInstancesParamRotateOrder "rotateOrder"
#define kUSDModifyPointInstancesParamTranslate "translate"
#define kUSDModifyPointInstancesParamRotate "rotate"
#define kUSDModifyPointInstancesParamScale "scale"
#define kUSDModifyPointInstancesParamShear "shear"
#define kUSDModifyPointInstancesParamUniformScale "uniformScale"
#define kUSDModifyPointInstancesParamPivotTranslate "pivotTranslate"
#define kUSDModifyPointInstancesParamPivotRotate "pivotRotate"
#define kUSDModifyPointInstancesParamMoveCentroidToOrigin "moveCentroidToOrigin"
#define kUSDModifyPointInstancesParamMovePivotToCentroid "movePivotToCentroid"
#define kUSDModifyPointInstancesParamMatchPivotToInstance "matchPivotToInstance"
#define kUSDModifyPointInstancesParamGetProperties "getProperties"
#define kUSDModifyPointInstancesParamGetPropertiesFromGeometry "getPropertiesFromGeometry"
#define kUSDModifyPointInstancesParamProperties "properties"
#define kUSDModifyPointInstancesParamPruneMethod "pruneMethod"
#define kUSDModifyPointInstancesParamPrune "prune"
#define kUSDModifyPointInstancesParamRecordedEdits "recordedEdits"
#define kUSDModifyPointInstancesParamDeleteKeyPrune "deleteKeyPrune"

// The columns of the Properties table, by tag.
#define kUSDModifyPointInstancesPropertyEnable "enable"
#define kUSDModifyPointInstancesPropertyName "name"
#define kUSDModifyPointInstancesPropertyType "type"
#define kUSDModifyPointInstancesPropertyModifyUsing "modifyUsing"
#define kUSDModifyPointInstancesPropertyUseSnippet "useSnippet"
#define kUSDModifyPointInstancesPropertySnippet "snippet"
#define kUSDModifyPointInstancesPropertyValue "value"

NATRON_NAMESPACE_ENTER

class SceneMenuJob;

/**
 * @brief Changes the transforms and per-instance properties of chosen instances of point
 * instancers in place, prunes them or adds copies, in the node's own layer. The changes come from
 * edits recorded on the node, from the points of the External Geometry input, from the node's
 * transform and property values, or from a snippet of the geometry kernel language run once per
 * instance.
 *
 * Per-instance arrays are authored at the times they can change: the instancer's own sample
 * times in the project's frame range, and every frame when an animated control, time-varying
 * geometry or a snippet reading the time makes each frame differ. A sample equal to the one
 * before it is dropped, and a single sample is authored as the default.
 **/
class USDModifyPointInstances
    : public NativeEffectBase {
public:
    enum ModifyUsingEnum {
        eModifyUsingRecordedEdits = 0,
        eModifyUsingExternalGeometry,
        eModifyUsingUniformValues,
        eModifyUsingSnippet
    };

    enum PruneMethodEnum {
        ePruneMethodDoNothing = 0,
        ePruneMethodHide,
        ePruneMethodDelete,
        ePruneMethodRecordedEdits
    };

    enum RecordedPruneEnum {
        eRecordedPruneNone = 0,
        eRecordedPruneHide,
        eRecordedPruneDelete
    };

    /**
     * @brief One edit recorded on one instance. A duplicate row adds a copy of the instance at key
     * and moves the copy by delta; any other row moves the instance itself.
     **/
    struct RecordedEdit {
        std::string instancer;
        // The instance's id when the instancer authors ids, else its index.
        std::int64_t key = 0;
        bool duplicate = false;
        // A row-vector matrix, row by row, applied after the instance's own transform.
        std::array<double, 16> delta = { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1. };
        RecordedPruneEnum prune = eRecordedPruneNone;
    };

    enum InstanceDeltaKindEnum {
        eInstanceDeltaMove = 0,
        eInstanceDeltaDuplicate,
        eInstanceDeltaPrune
    };

    /**
     * @brief One change applyInstanceDeltas() records on one instance, or on one of its copies.
     * Move composes delta after what is already recorded; Duplicate records a new copy moved by
     * delta from where the instance (or the copy) is; Prune records prune on the instance, and
     * removes a copy.
     **/
    struct InstanceDelta {
        // The instance's id when the instancer authors ids, else its index.
        std::int64_t key = 0;
        // Which of the copies recorded of key, counted in the order they were recorded, or -1 for
        // the instance itself.
        int copy = -1;
        InstanceDeltaKindEnum kind = eInstanceDeltaMove;
        // In the instancer's space, as RecordedEdit::delta.
        std::array<double, 16> delta = { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1. };
        RecordedPruneEnum prune = eRecordedPruneHide;
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
        InputSpec { .label = "External Geometry", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDMODIFYPOINTINSTANCES,
        .label = "USDModifyPointInstances",
        .description = "Change the transforms and properties of chosen point instances in place, such as "
                       "/World/inst<0-4>, hide or delete them, or add copies. The changes come from edits "
                       "recorded on the node, from the points of the External Geometry input, from the "
                       "node's transform and property values, or from a snippet run once per instance.",
        .grouping = PLUGIN_GROUP_USD_EDIT,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDModifyPointInstances.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
        .primPathKnob = kUSDModifyPointInstancesParamInstances,
        .primPathKnobTakesPattern = true,
        // External Geometry only supplies values; Scene is the stage that is edited.
        .mainInput = 0,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDModifyPointInstances(node);
    }

    explicit USDModifyPointInstances(NodePtr node);

    virtual ~USDModifyPointInstances();

    // How many times the instances were read from a stage, for tests.
    U64 getReadCount() const;

    /**
     * @brief The text the Recorded Edits knob saves: one row per instance moved or pruned, one per
     * copy, separated by ';'. A row is the instancer path, the key, m (the instance) or c (a copy),
     * - h or x (no prune, hide, delete) and the first three columns of the delta's four rows.
     **/
    static std::string encodeRecordedEdits(const std::vector<RecordedEdit>& edits);

    // The rows of text; what is not a row is left out and counted in unreadable.
    static std::vector<RecordedEdit> decodeRecordedEdits(const std::string& text,
                                                         std::size_t* unreadable = nullptr);

    /**
     * @brief edits with deltas recorded on the instances of instancer. Rows left with no move and
     * no prune are dropped; new copies are added after every other row, in the order of deltas.
     **/
    static std::vector<RecordedEdit> mergeInstanceDeltas(const std::vector<RecordedEdit>& edits,
                                                         const std::string& instancer,
                                                         const std::vector<InstanceDelta>& deltas);

    /**
     * @brief Records deltas on the instances of instancer in one undo step, turning on Add
     * Duplicates when a copy is recorded and setting Prune Method to Recorded Edits when a prune
     * is. Main thread. False when nothing changed.
     **/
    bool applyInstanceDeltas(const std::string& instancer,
                             const std::vector<InstanceDelta>& deltas,
                             const std::string& undoText = std::string());

    // Moves the instances keys of instancer, each by its delta.
    bool applyInstanceDeltas(const std::string& instancer,
                             const std::vector<std::int64_t>& keys,
                             const std::vector<std::array<double, 16>>& deltas,
                             const std::string& undoText = std::string());

    /**
     * @brief Sets the Recorded Edits from before to after in one undo step, with the Add
     * Duplicates and Prune Method changes applyInstanceDeltas() makes. A drag that wrote its moves
     * as it went passes the edits it started from as before. Main thread.
     **/
    void commitRecordedEdits(const std::string& before,
                             const std::string& after,
                             const std::string& undoText = std::string());

    KnobStringPtr getRecordedEditsKnob() const;

    // The edits recorded on the node, applied when a Modify Using or Prune Method is Recorded Edits.
    std::vector<RecordedEdit> getRecordedEdits() const;

    /**
     * @brief The key, and the copy or -1, of the instance at index of instancer in the node's
     * output at the project's first frame, as its last cook made it. False when the cook did not
     * edit instancer, or the instance is a copy placed by the External Geometry.
     **/
    bool resolveOutputInstance(const std::string& instancer,
                               std::int64_t index,
                               std::int64_t* key,
                               int* copy) const;

    // Whether the transforms come from the recorded edits.
    bool recordsTransforms() const;

    PruneMethodEnum getPruneMethod() const;

    /**
     * @brief The prune the 3D view's Delete key records: Hide or Delete as Prune Method names, and
     * with Recorded Edits, the one Prune Method named when a recorded prune switched it there.
     **/
    RecordedPruneEnum getDeleteKeyPrune() const;

    // The buttons that read the selected instances or the External Geometry.
    enum SelectionActionEnum {
        eSelectionActionMoveCentroidToOrigin = 0,
        eSelectionActionMovePivotToCentroid,
        eSelectionActionMatchPivotToInstance,
        eSelectionActionGetProperties,
        eSelectionActionGetPropertiesFromGeometry,
        eSelectionActionCount
    };

    /**
     * @brief Evaluates what action reads on a worker, which a press of the same button again
     * supersedes; when it ends, applySelectionAction() is queued to the main thread with the job.
     * Main thread.
     **/
    std::shared_ptr<SceneMenuJob> startSelectionAction(SelectionActionEnum action);

    /**
     * @brief Sets the knobs action changes from job's result, or warns when it found nothing.
     * False, changing nothing, unless job is the latest of action, done and not applied yet.
     * Main thread.
     **/
    bool applySelectionAction(SelectionActionEnum action,
                              const std::shared_ptr<SceneMenuJob>& job);

    /**
     * @brief Lists, on a worker, the per-instance attributes of the instancers Instances and
     * Instancer select on the Scene input, for the menu of the Properties table's Name cells.
     * Main thread.
     **/
    std::shared_ptr<SceneMenuJob> refreshPropertyMenu();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void refreshEnabledKnobs();

    // Queues refreshPropertyMenu() to the main thread, once for any number of calls before it runs.
    void schedulePropertyMenuRefresh();

    /**
     * @brief Sets the Type of each Properties row whose Name changed since the last call to the
     * type of the attribute the menu lists under that name. Main thread.
     **/
    void syncPickedPropertyTypes();

    // Everything the node keeps between cooks; defined in USDModifyPointInstances.cpp.
    struct Implementation;

    PrimSelector _instances;
    PrimSelector _instancer;
    KnobChoiceWPtr _modifyUsing;
    KnobStringWPtr _group;
    KnobBoolWPtr _useImportFrame;
    KnobDoubleWPtr _importFrame;
    KnobStringWPtr _snippet;
    KnobBoolWPtr _addDuplicates;
    KnobBoolWPtr _skipValidation;
    KnobBoolWPtr _enableTransform;
    KnobChoiceWPtr _transformModifyUsing;
    KnobBoolWPtr _matchByID;
    KnobStringWPtr _transformGroup;
    KnobChoiceWPtr _transformOrder;
    KnobChoiceWPtr _rotateOrder;
    KnobDoubleWPtr _translate;
    KnobDoubleWPtr _rotate;
    KnobDoubleWPtr _scale;
    KnobDoubleWPtr _shear;
    KnobDoubleWPtr _uniformScale;
    KnobDoubleWPtr _pivotTranslate;
    KnobDoubleWPtr _pivotRotate;
    KnobButtonWPtr _moveCentroidToOrigin;
    KnobButtonWPtr _movePivotToCentroid;
    KnobButtonWPtr _matchPivotToInstance;
    KnobButtonWPtr _getProperties;
    KnobButtonWPtr _getPropertiesFromGeometry;
    KnobRowTableWPtr _properties;
    KnobChoiceWPtr _pruneMethod;
    KnobIntWPtr _prune;
    KnobStringWPtr _recordedEdits;
    KnobChoiceWPtr _deleteKeyPrune;
    PrimPatternCache _instanceMatches;
    PrimPatternCache _instancerMatches;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDModifyPointInstances_h
