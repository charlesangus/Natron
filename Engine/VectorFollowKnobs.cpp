/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include "VectorFollowKnobs.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>

#include <QCoreApplication>
#include <QObject>
#include <QTimer>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/PluginActionShortcut.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoCurveInteract.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/RotoKeyframeReduce.h"
#include "Engine/VectorFollowBake.h"
#include "Engine/VectorFollowLayer.h"
#include "Engine/VectorFollowTask.h"

#define kFollowParamSection "follow"
#define kFollowParamSectionLabel "Follow"

#define kFollowParamLayerSection "followLayer"
#define kFollowParamLayerSectionLabel "Follow Layer"

#define kFollowParamReduceSection "reduce"
#define kFollowParamReduceSectionLabel "Reduce"

#define kFollowParamForwardLayer "followForwardLayer"
#define kFollowParamForwardLayerLabel "Follow Forward Layer"
#define kFollowParamForwardLayerHint "The layer of the Vectors input holding the forward vectors, the motion to the next frame, in its first two channels."

#define kFollowParamBackwardLayer "followBackwardLayer"
#define kFollowParamBackwardLayerLabel "Follow Backward Layer"
#define kFollowParamBackwardLayerHint "The layer of the Vectors input holding the backward vectors, the motion to the previous frame, in its first two channels. With None, or a layer the input lacks, the shapes can only follow forward."

#define kFollowParamConfidenceLayer "followConfidenceLayer"
#define kFollowParamConfidenceLayerLabel "Follow Confidence Layer"
#define kFollowParamConfidenceLayerHint "The layer of the Vectors input holding how far each vector can be trusted, from 0 to 1: the forward vector's in its first channel and the backward vector's in its second, or both in a one-channel layer. With None, or a layer the input lacks, every vector is trusted fully."

#define kFollowParamModel "followModel"
#define kFollowParamModelLabel "Follow Model"
#define kFollowParamModelHint "How a shape follows the vectors. A curve of which only some points are selected always moves those points one by one."

#define kFollowParamBackwardToStart "followBackwardToStart"
#define kFollowParamBackwardToStartLabel "Follow Backward To Start"
#define kFollowParamBackwardToStartHint "Follows the selection from the current frame back to the start of the range, starting from the selection as the current frame shows it. Every frame it reaches is keyed, over any key already there; keys on other frames stay as they are. While it runs, a progress window blocks the interface; its Cancel button stops the follow and keeps the frames already followed."

#define kFollowParamBackwardOne "followBackwardOne"
#define kFollowParamBackwardOneLabel "Follow Backward One"
#define kFollowParamBackwardOneHint "Follows the selection one frame back, starting from the selection as the current frame shows it. The current frame and the one before are keyed, over any key already there."

#define kFollowParamForwardOne "followForwardOne"
#define kFollowParamForwardOneLabel "Follow Forward One"
#define kFollowParamForwardOneHint "Follows the selection one frame forward, starting from the selection as the current frame shows it. The current frame and the next are keyed, over any key already there."

#define kFollowParamForwardToEnd "followForwardToEnd"
#define kFollowParamForwardToEndLabel "Follow Forward To End"
#define kFollowParamForwardToEndHint "Follows the selection from the current frame to the end of the range, starting from the selection as the current frame shows it. Every frame it reaches is keyed, over any key already there; keys on other frames stay as they are. While it runs, a progress window blocks the interface; its Cancel button stops the follow and keeps the frames already followed."

#define kFollowParamRangeBackward "followRangeBackward"
#define kFollowParamRangeBackwardLabel "Follow Range Backward"
#define kFollowParamRangeBackwardHint "Follows the selection backward over the whole range, whatever the current frame is, starting from the selection as the last frame of the range shows it. Every frame it reaches is keyed, over any key already there; keys on other frames stay as they are. Follow Range sets the range. While it runs, a progress window blocks the interface; its Cancel button stops the follow and keeps the frames already followed."

#define kFollowParamRangeForward "followRangeForward"
#define kFollowParamRangeForwardLabel "Follow Range Forward"
#define kFollowParamRangeForwardHint "Follows the selection forward over the whole range, whatever the current frame is, starting from the selection as the first frame of the range shows it. Every frame it reaches is keyed, over any key already there; keys on other frames stay as they are. Follow Range sets the range. While it runs, a progress window blocks the interface; its Cancel button stops the follow and keeps the frames already followed."

#define kFollowParamBlendBetweenKeys "blendBetweenKeys"
#define kFollowParamBlendBetweenKeysLabel "Blend Between Keys"
#define kFollowParamBlendBetweenKeysHint "Fills the frames between the keys of the selection within the range. Between each two keys it tracks forward from the earlier and backward from the later, and blends the two so the motion meets both keys exactly. The keys stay as they are, and frames before the first key or after the last are left alone. A shape with fewer than two keys in the range is left alone. Follow Range sets the range. While it runs, a progress window blocks the interface; its Cancel button stops the blend and keeps the frames already blended."

#define kFollowParamRange "followRange"
#define kFollowParamRangeLabel "Follow Range"
#define kFollowParamRangeHint "The frames a follow stays within, and those Blend Between Keys works on: the project's frame range, or Follow In to Follow Out."

#define kFollowParamIn "followIn"
#define kFollowParamInLabel "Follow In"
#define kFollowParamInHint "The first frame of the range when Follow Range is In Out."

#define kFollowParamOut "followOut"
#define kFollowParamOutLabel "Follow Out"
#define kFollowParamOutHint "The last frame of the range when Follow Range is In Out."

#define kFollowParamReduceKeyframes "reduceKeyframes"
#define kFollowParamReduceKeyframesLabel "Reduce Keyframes"
#define kFollowParamReduceKeyframesHint "Removes the keys of the selected shapes within the range that the rest of their animation can do without, so no point moves further than Reduce Tolerance on any frame. Reduce Target says which keys: the shapes' own, of their points and own transform both, or those of their follow layers. It needs no vectors and works on any keys, followed or set by hand. Reduce Range sets the range; keys outside it stay."

#define kFollowParamReduceTarget "reduceTarget"
#define kFollowParamReduceTargetLabel "Reduce Target"
#define kFollowParamReduceTargetHint "The keys Reduce Keyframes removes: the shapes' own, or those of their follow layers. On a follow layer the shapes' own keys stay, and Reduce Tolerance holds each shape as it shows with its layer on; a shape without a follow layer has its own keys reduced."

#define kFollowParamLayerEnabled "followLayerEnabled"
#define kFollowParamLayerEnabledLabel "Follow Layer Enabled"
#define kFollowParamLayerEnabledHint "Whether the follow layers of the selected shapes show on them. Off, a shape shows its own keys alone and its follow layer keeps its keys. A follow turns it on again. Follows write into a shape's follow layer, on top of its own keys, rather than into the keys themselves."

#define kFollowParamClearLayer "clearFollowLayer"
#define kFollowParamClearLayerLabel "Clear Follow Layer"
#define kFollowParamClearLayerHint "Removes the follow layers of the selected shapes, which then show their own keys alone."

#define kFollowParamBakeLayer "bakeFollowLayer"
#define kFollowParamBakeLayerLabel "Bake Follow Layer"
#define kFollowParamBakeLayerHint "Moves the follow layers of the selected shapes into their own keys, then clears the layers: each shape is keyed, at every key of its layer and of its own, with what it shows with its layer on."

#define kFollowParamReduceTolerance "reduceTolerance"
#define kFollowParamReduceToleranceLabel "Reduce Tolerance"
#define kFollowParamReduceToleranceHint "How far, in pixels, Reduce Keyframes may move any point of a shape on any frame."

#define kFollowParamReduceRange "reduceRange"
#define kFollowParamReduceRangeLabel "Reduce Range"
#define kFollowParamReduceRangeHint "The keys Reduce Keyframes works on: all of them, or those from Reduce In to Reduce Out."

#define kFollowParamReduceIn "reduceIn"
#define kFollowParamReduceInLabel "Reduce In"
#define kFollowParamReduceInHint "The first frame whose keys Reduce Keyframes may remove when Reduce Range is Frame Range."

#define kFollowParamReduceOut "reduceOut"
#define kFollowParamReduceOutLabel "Reduce Out"
#define kFollowParamReduceOutHint "The last frame whose keys Reduce Keyframes may remove when Reduce Range is Frame Range."

#define kFollowParamConfidenceThreshold "followConfidenceThreshold"
#define kFollowParamConfidenceThresholdLabel "Follow Confidence Threshold"
#define kFollowParamConfidenceThresholdHint "A vector with less confidence than this does not count. A shape with too few vectors left stops at that frame."

#define kFollowMenuActionId "followVectors"
#define kReduceMenuActionId "reduceKeyframes"

NATRON_NAMESPACE_ENTER

namespace {

enum RangeEnum {
    eRangeProject,
    eRangeInOut
};

enum ReduceRangeEnum {
    eReduceRangeAllKeyframes,
    eReduceRangeFrameRange
};

enum ReduceTargetEnum {
    eReduceTargetShapeKeys,
    eReduceTargetFollowLayer
};

enum class FollowSpan {
    eOneFrame,
    eToRangeEnd,
    eWholeRange
};

VectorFollowModel
modelFromIndex(int index)
{
    switch (index) {
    case 1:
        return VectorFollowModel::eTranslate;
    case 2:
        return VectorFollowModel::eAffine;
    case 3:
        return VectorFollowModel::ePerspective;
    default:
        return VectorFollowModel::ePerPoint;
    }
}

} // anonymous namespace

struct VectorFollowControls::Imp {
    Q_DECLARE_TR_FUNCTIONS(VectorFollowControls)

public:
    EffectInstance* host;
    RotoCurveInteract* interact;
    const int vectorsInput;
    KnobLayerSelectPtr forwardLayer;
    KnobLayerSelectPtr backwardLayer;
    KnobLayerSelectPtr confidenceLayer;
    KnobChoicePtr model;
    KnobButtonPtr rangeBackward;
    KnobButtonPtr backwardToStart;
    KnobButtonPtr backwardOne;
    KnobButtonPtr forwardOne;
    KnobButtonPtr forwardToEnd;
    KnobButtonPtr rangeForward;
    KnobButtonPtr blendBetweenKeys;
    KnobChoicePtr range;
    KnobIntPtr in;
    KnobIntPtr out;
    KnobButtonPtr reduceKeyframes;
    KnobDoublePtr reduceTolerance;
    KnobChoicePtr reduceRange;
    KnobIntPtr reduceIn;
    KnobIntPtr reduceOut;
    KnobChoicePtr reduceTarget;
    KnobButtonPtr layerEnabled;
    KnobButtonPtr clearLayer;
    KnobButtonPtr bakeLayer;
    KnobDoublePtr confidenceThreshold;
    std::vector<KnobIWPtr> viewerKnobs;
    std::vector<KnobIWPtr> vectorPanelKnobs;
    std::vector<KnobIWPtr> layerViewerKnobs;
    // Context of the connections and timers that call back into this, so they end with it.
    std::unique_ptr<QObject> callbacks;
    bool refreshPending = false;
    bool syncingLayerKnobs = false;
    QMetaObject::Connection inputConnection;
    std::unique_ptr<VectorFollowTask> task;
    std::function<std::list<VectorFollowPointsPtr>()> selectedPoints;

    Imp(EffectInstance* host_,
        RotoCurveInteract* interact_,
        int vectorsInput_)
        : host(host_)
        , interact(interact_)
        , vectorsInput(vectorsInput_)
    {
    }

    NodePtr vectorsSource() const
    {
        const NodePtr node = host->getNode();

        return node ? node->getGuiInput(vectorsInput) : NodePtr();
    }

    // Hidden rather than disabled: without vectors the row and the section would only take up room.
    void refreshVisibility()
    {
        const bool connected = bool(vectorsSource());
        for (const KnobIWPtr& weak : viewerKnobs) {
            if (const KnobIPtr knob = weak.lock()) {
                knob->setInViewerContextSecret(!connected);
            }
        }
        // Moving the default along with the state keeps it out of saved projects, as the input
        // connection decides it, and keeps a reset to defaults from showing it without vectors.
        for (const KnobIWPtr& weak : vectorPanelKnobs) {
            if (const KnobIPtr knob = weak.lock()) {
                knob->setSecretByDefault(!connected);
            }
        }
        // A layer outlives the vectors that wrote it, so its tools stay while there is one.
        const bool layerTools = connected || bool(VectorFollowLayer::networkOf(host->getNode()));
        for (const KnobIWPtr& weak : layerViewerKnobs) {
            if (const KnobIPtr knob = weak.lock()) {
                knob->setInViewerContextSecret(!layerTools);
            }
        }
    }

    // Many edits in a row ask for one refresh, once they are done.
    void scheduleLayerRefresh()
    {
        if (refreshPending || !callbacks) {
            return;
        }
        refreshPending = true;
        QTimer::singleShot(0, callbacks.get(), [this]() {
            refreshPending = false;
            refreshLayerKnobs();
        });
    }

    // Whether any selected shape's follow layer is on, as the Layer Enabled button shows it.
    bool selectedLayersEnabled(bool* anyLayer = nullptr) const
    {
        bool hasLayer = false;
        bool anyEnabled = false;
        for (const RotoDrawableItemPtr& item : selection().items) {
            if (VectorFollowLayer::hasCurves(item)) {
                hasLayer = true;
                anyEnabled = anyEnabled || VectorFollowLayer::isEnabled(item);
            }
        }
        if (anyLayer) {
            *anyLayer = hasLayer;
        }

        return anyEnabled;
    }

    void refreshLayerKnobs()
    {
        if (!layerEnabled) {
            return;
        }
        bool anyLayer = false;
        const bool anyEnabled = selectedLayersEnabled(&anyLayer);
        syncingLayerKnobs = true;
        if (layerEnabled->getValue() != anyEnabled) {
            (void)layerEnabled->setValue(anyEnabled);
        }
        syncingLayerKnobs = false;
        layerEnabled->setAllDimensionsEnabled(anyLayer);
        clearLayer->setAllDimensionsEnabled(anyLayer);
        bakeLayer->setAllDimensionsEnabled(anyLayer);
        refreshVisibility();
    }

    enum class LayerEdit {
        eClear,
        eBake,
        eEnable,
        eDisable,
    };

    void editLayers(LayerEdit edit);

    VectorFollowLayers layers() const
    {
        VectorFollowLayers chosen;
        chosen.forward = forwardLayer->getLayer();
        chosen.backward = backwardLayer->getLayer();
        chosen.confidence = confidenceLayer->getLayer();

        return chosen;
    }

    void warn(const std::string& message) const
    {
        host->getNode()->setPersistentMessage(eMessageTypeWarning, message);
    }

    void rangeBounds(int* first, int* last) const
    {
        if (range->getValue() == eRangeInOut) {
            *first = in->getValue();
            *last = out->getValue();

            return;
        }
        double projectFirst = 1.;
        double projectLast = 1.;
        host->getApp()->getFrameRange(&projectFirst, &projectLast);
        *first = (int)projectFirst;
        *last = (int)projectLast;
    }

    void refreshRangeKnobs()
    {
        const bool inOut = range->getValue() == eRangeInOut;
        in->setAllDimensionsEnabled(inOut);
        out->setAllDimensionsEnabled(inOut);
        const bool frameRange = reduceRange->getValue() == eReduceRangeFrameRange;
        reduceIn->setSecret(!frameRange);
        reduceOut->setSecret(!frameRange);
    }

    void reduceBounds(int* first,
                      int* last) const
    {
        if (reduceRange->getValue() == eReduceRangeFrameRange) {
            *first = reduceIn->getValue();
            *last = reduceOut->getValue();

            return;
        }
        *first = std::numeric_limits<int>::min();
        *last = std::numeric_limits<int>::max();
    }

    void follow(const VectorFollowParams& shapes,
                VectorFollowMode mode,
                VectorFollowDirection direction,
                FollowSpan span);
    VectorFollowParams selection() const;
    void reduce(const std::list<RotoDrawableItemPtr>& items);
};

void
VectorFollowControls::Imp::follow(const VectorFollowParams& shapes,
                                  VectorFollowMode mode,
                                  VectorFollowDirection direction,
                                  FollowSpan span)
{
    const NodePtr node = host->getNode();
    if (task && task->isFollowing()) {
        task->abortFollow(false);

        return;
    }
    // A refused press must not leave the previous follow's report looking like its own.
    if (task) {
        task->forgetLastReport();
    }

    VectorFollowParams params = shapes;
    if (params.items.empty() && params.points.empty()) {
        warn((mode == VectorFollowMode::eBlendBetweenKeys ? tr("Select the shapes or points to blend between their keys.") : tr("Select the shapes or points to follow.")).toStdString());

        return;
    }
    params.source = vectorsSource();
    if (!params.source) {
        warn(tr("Connect the %1 input first.").arg(QString::fromUtf8(kVectorFollowInputLabel)).toStdString());

        return;
    }

    const RotoCurveContextPtr context = node->getCurveContext();
    const int current = (int)std::lround(context->getTimelineCurrentTime());
    int rangeFirst;
    int rangeLast;
    rangeBounds(&rangeFirst, &rangeLast);
    params.mode = mode;
    params.direction = direction;
    if (span == FollowSpan::eWholeRange) {
        params.first = rangeFirst;
        params.last = rangeLast;
    } else if (direction == VectorFollowDirection::eForward) {
        params.first = current;
        params.last = (span == FollowSpan::eToRangeEnd) ? rangeLast : current + 1;
    } else {
        params.first = (span == FollowSpan::eToRangeEnd) ? rangeFirst : current - 1;
        params.last = current;
    }
    params.layers = layers();
    params.model = modelFromIndex(model->getValue());
    params.confidenceThreshold = confidenceThreshold->getValue();

    if (!task) {
        task.reset(new VectorFollowTask(node));
    }
    std::string error;
    if (!task->startFollow(params, &error)) {
        warn(error);
    }
}

VectorFollowParams
VectorFollowControls::Imp::selection() const
{
    VectorFollowParams params;
    params.items = interact->selectedItems;

    for (const SelectedCP& selected : interact->selectedCps) {
        const BezierCPPtr point = selected.first->isFeatherPoint() ? selected.second : selected.first;
        if (!point) {
            continue;
        }
        BezierPtr bezier = point->getBezier();
        if (!bezier) {
            continue;
        }
        if (std::find(params.items.begin(), params.items.end(), bezier) == params.items.end()) {
            params.items.push_back(bezier);
        }
        const int index = bezier->getControlPointIndex(point);
        if (index >= 0) {
            params.selectedPoints[bezier.get()].insert(index);
        }
    }
    if (selectedPoints) {
        params.points = selectedPoints();
    }

    return params;
}

void
VectorFollowControls::Imp::reduce(const std::list<RotoDrawableItemPtr>& items)
{
    const NodePtr node = host->getNode();
    if (task && task->isFollowing()) {
        warn(tr("Wait for the follow to end before reducing keyframes.").toStdString());

        return;
    }
    if (items.empty()) {
        warn(tr("Select the shapes whose keyframes to reduce.").toStdString());

        return;
    }
    int first;
    int last;
    reduceBounds(&first, &last);
    if (first > last) {
        warn(tr("Reduce In must not be after Reduce Out.").toStdString());

        return;
    }
    const RotoReduceTarget target = (reduceTarget->getValue() == eReduceTargetFollowLayer) ? RotoReduceTarget::eFollowLayer : RotoReduceTarget::eShapeKeys;
    const std::vector<RotoReducedItem> reduced = reduceRotoKeyframes(node->getCurveContext(), items, first, last, reduceTolerance->getValue(), target);
    std::size_t keys = 0;
    for (const RotoReducedItem& item : reduced) {
        keys += item.removed.size();
    }
    node->clearPersistentMessage(false);
    node->setQuietInfoMessage(tr("Reduce Keyframes removed %1 key(s) from %2 shape(s).").arg(keys).arg(reduced.size()).toStdString());
}

void
VectorFollowControls::Imp::editLayers(LayerEdit edit)
{
    const NodePtr node = host->getNode();
    if (task && task->isFollowing()) {
        warn(tr("Wait for the follow to end before editing follow layers.").toStdString());
        refreshLayerKnobs();

        return;
    }
    std::list<RotoDrawableItemPtr> items;
    for (const RotoDrawableItemPtr& item : selection().items) {
        if (VectorFollowLayer::hasCurves(item)) {
            items.push_back(item);
        }
    }
    if (items.empty()) {
        warn(tr("Select the shapes whose follow layers to edit.").toStdString());
        refreshLayerKnobs();

        return;
    }
    const RotoCurveContextPtr context = node->getCurveContext();
    switch (edit) {
    case LayerEdit::eClear:
        (void)VectorFollowLayer::clearLayers(context, items);
        break;
    case LayerEdit::eBake:
        (void)VectorFollowLayer::bakeLayers(context, items);
        break;
    case LayerEdit::eEnable:
    case LayerEdit::eDisable:
        (void)VectorFollowLayer::setLayersEnabled(context, items, edit == LayerEdit::eEnable);
        break;
    }
    node->clearPersistentMessage(false);
    refreshLayerKnobs();
}

VectorFollowControls::VectorFollowControls(EffectInstance* host,
                                           RotoCurveInteract* interact,
                                           int vectorsInput)
    : _imp(new Imp(host, interact, vectorsInput))
{
}

VectorFollowControls::~VectorFollowControls()
{
    QObject::disconnect(_imp->inputConnection);
}

void
VectorFollowControls::setSelectedPointsProvider(const std::function<std::list<VectorFollowPointsPtr>()>& provider)
{
    _imp->selectedPoints = provider;
}

void
VectorFollowControls::createKnobs(const KnobPagePtr& page,
                                  const KnobPagePtr& reducePage)
{
    EffectInstance* host = _imp->host;

    const auto makeSection = [&](const KnobPagePtr& onPage,
                                 const char* name,
                                 const char* label) {
        // A label knob shows its value as the row title, drawn like any knob's label.
        KnobStringPtr section = AppManager::createKnob<KnobString>(host, std::string(label));
        section->setName(name);
        section->setAsLabel();
        section->setDefaultValue(std::string(label));
        section->setIsPersistent(false);
        section->setEvaluateOnChange(false);
        section->setHashExempt(true);
        onPage->addKnob(section);

        return section;
    };
    _imp->vectorPanelKnobs.push_back(makeSection(page, kFollowParamSection, kFollowParamSectionLabel));

    const auto setUp = [&](const KnobIPtr& knob,
                           const char* name,
                           const char* hint) {
        knob->setName(name);
        knob->setHintToolTip(std::string(hint));
        knob->setEvaluateOnChange(false);
        knob->setAnimationEnabled(false);
        knob->setHashExempt(true);
    };
    const auto addToSection = [&](const KnobIPtr& knob,
                                  const char* name,
                                  const char* viewerLabel,
                                  const char* hint,
                                  bool inViewer) {
        setUp(knob, name, hint);
        if (viewerLabel) {
            knob->setInViewerContextLabel(QString::fromUtf8(viewerLabel));
        }
        page->addKnob(knob);
        _imp->vectorPanelKnobs.push_back(knob);
        if (inViewer) {
            knob->setInViewerContextSecret(true);
            host->addKnobToViewerUI(knob);
            _imp->viewerKnobs.push_back(knob);
        }
    };
    // Icon only in the viewer: the tool tip names the action.
    const auto makeButton = [&](const char* name,
                                const char* label,
                                const char* hint,
                                const char* icon,
                                bool lastOnLine) {
        KnobButtonPtr button = AppManager::createKnob<KnobButton>(host, std::string(label));
        button->setIconLabel(icon);
        button->setIsPersistent(false);
        button->setInViewerContextCanHaveShortcut(true);
        button->setAddNewLine(lastOnLine);
        addToSection(button, name, nullptr, hint, true);

        return button;
    };
    const NodePtr node = host->getNode();
    const auto makeLayer = [&](const char* name,
                               const char* label,
                               const char* hint,
                               const std::string& defaultLayer,
                               bool allowNone) {
        KnobLayerSelectPtr layer = AppManager::createKnob<KnobLayerSelect>(host, std::string(label));
        layer->setWithChannelButtons(false);
        layer->setAllowNone(allowNone);
        layer->setAllowAll(false);
        layer->setDefaultValue(layer->encode(defaultLayer, std::vector<std::string>()));
        addToSection(layer, name, nullptr, hint, false);
        if (node) {
            node->declareLayerKnob(layer, _imp->vectorsInput, LayerKnobSpec::eRoleInputBound);
        }

        return layer;
    };

    const VectorFollowLayers defaults;
    _imp->forwardLayer = makeLayer(kFollowParamForwardLayer, kFollowParamForwardLayerLabel, kFollowParamForwardLayerHint, defaults.forward, false);
    _imp->backwardLayer = makeLayer(kFollowParamBackwardLayer, kFollowParamBackwardLayerLabel, kFollowParamBackwardLayerHint, defaults.backward, true);
    _imp->confidenceLayer = makeLayer(kFollowParamConfidenceLayer, kFollowParamConfidenceLayerLabel, kFollowParamConfidenceLayerHint, defaults.confidence, true);

    KnobChoicePtr model = AppManager::createKnob<KnobChoice>(host, std::string(kFollowParamModelLabel));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("perPoint", "Per Point", "Every point follows on its own, and is keyed on the curve."));
        options.push_back(ChoiceOption("translate", "Translate", "The shape's translation follows the mean motion inside it."));
        options.push_back(ChoiceOption("affine", "Affine", "The shape's extra matrix follows an affine fit of the motion inside it."));
        options.push_back(ChoiceOption("perspective", "Perspective", "The shape's extra matrix follows a perspective fit of the motion inside it."));
        model->populateChoices(options);
    }
    addToSection(model, kFollowParamModel, kFollowParamModelLabel, kFollowParamModelHint, true);
    _imp->model = model;

    _imp->rangeBackward = makeButton(kFollowParamRangeBackward, kFollowParamRangeBackwardLabel, kFollowParamRangeBackwardHint, NATRON_ICONS_PATH "lucide/arrow-left-from-line.svg", false);
    _imp->backwardToStart = makeButton(kFollowParamBackwardToStart, kFollowParamBackwardToStartLabel, kFollowParamBackwardToStartHint, NATRON_ICONS_PATH "lucide/skip-back.svg", false);
    _imp->backwardOne = makeButton(kFollowParamBackwardOne, kFollowParamBackwardOneLabel, kFollowParamBackwardOneHint, NATRON_ICONS_PATH "lucide/step-back.svg", false);
    _imp->forwardOne = makeButton(kFollowParamForwardOne, kFollowParamForwardOneLabel, kFollowParamForwardOneHint, NATRON_ICONS_PATH "lucide/step-forward.svg", false);
    _imp->forwardToEnd = makeButton(kFollowParamForwardToEnd, kFollowParamForwardToEndLabel, kFollowParamForwardToEndHint, NATRON_ICONS_PATH "lucide/skip-forward.svg", false);
    _imp->rangeForward = makeButton(kFollowParamRangeForward, kFollowParamRangeForwardLabel, kFollowParamRangeForwardHint, NATRON_ICONS_PATH "lucide/arrow-right-from-line.svg", false);
    _imp->blendBetweenKeys = makeButton(kFollowParamBlendBetweenKeys, kFollowParamBlendBetweenKeysLabel, kFollowParamBlendBetweenKeysHint, NATRON_ICONS_PATH "lucide/blend.svg", true);

    // In a section of their own, as the layer stays once the vectors are gone; on the follow row in the viewer.
    // They join the panel after Follow Out, since the two sections share a page on some hosts.
    const auto makeLayerButton = [&](const char* name,
                                     const char* label,
                                     const char* hint,
                                     const char* icon,
                                     bool checkable,
                                     bool lastOnLine) {
        KnobButtonPtr button = AppManager::createKnob<KnobButton>(host, std::string(label));
        button->setIconLabel(icon);
        button->setCheckable(checkable);
        button->setIsPersistent(false);
        button->setInViewerContextCanHaveShortcut(true);
        button->setAddNewLine(lastOnLine);
        button->setDefaultAllDimensionsEnabled(false);
        setUp(button, name, hint);
        button->setInViewerContextSecret(true);
        host->addKnobToViewerUI(button);
        _imp->layerViewerKnobs.push_back(button);

        return button;
    };
    _imp->layerEnabled = makeLayerButton(kFollowParamLayerEnabled, kFollowParamLayerEnabledLabel, kFollowParamLayerEnabledHint, NATRON_ICONS_PATH "lucide/layers.svg", true, false);
    _imp->clearLayer = makeLayerButton(kFollowParamClearLayer, kFollowParamClearLayerLabel, kFollowParamClearLayerHint, NATRON_ICONS_PATH "lucide/trash.svg", false, false);
    _imp->bakeLayer = makeLayerButton(kFollowParamBakeLayer, kFollowParamBakeLayerLabel, kFollowParamBakeLayerHint, NATRON_ICONS_PATH "lucide/snowflake.svg", false, true);

    KnobDoublePtr confidence = AppManager::createKnob<KnobDouble>(host, std::string(kFollowParamConfidenceThresholdLabel));
    confidence->setDefaultValue(kVectorFollowDefaultConfidenceThreshold);
    confidence->setMinimum(0.);
    confidence->setMaximum(1.);
    confidence->setDisplayMinimum(0.);
    confidence->setDisplayMaximum(1.);
    confidence->setInViewerContextNewLineActivated(true);
    addToSection(confidence, kFollowParamConfidenceThreshold, kFollowParamConfidenceThresholdLabel, kFollowParamConfidenceThresholdHint, true);
    _imp->confidenceThreshold = confidence;

    KnobChoicePtr range = AppManager::createKnob<KnobChoice>(host, std::string(kFollowParamRangeLabel));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("project", "Project", "The project's frame range."));
        options.push_back(ChoiceOption("inOut", "In Out", "From Follow In to Follow Out."));
        range->populateChoices(options);
    }
    range->setAddNewLine(false);
    addToSection(range, kFollowParamRange, kFollowParamRangeLabel, kFollowParamRangeHint, false);
    _imp->range = range;

    KnobIntPtr in = AppManager::createKnob<KnobInt>(host, std::string(kFollowParamInLabel));
    in->setDefaultValue(1);
    in->setAddNewLine(false);
    addToSection(in, kFollowParamIn, kFollowParamInLabel, kFollowParamInHint, false);
    in->setDefaultAllDimensionsEnabled(false);
    _imp->in = in;

    KnobIntPtr out = AppManager::createKnob<KnobInt>(host, std::string(kFollowParamOutLabel));
    out->setDefaultValue(100);
    addToSection(out, kFollowParamOut, kFollowParamOutLabel, kFollowParamOutHint, false);
    out->setDefaultAllDimensionsEnabled(false);
    _imp->out = out;

    makeSection(reducePage, kFollowParamLayerSection, kFollowParamLayerSectionLabel);
    for (const KnobButtonPtr& button : { _imp->layerEnabled, _imp->clearLayer, _imp->bakeLayer }) {
        reducePage->addKnob(button);
    }

    // Outside the Follow section: reduction needs no vectors, so it stays while that section hides.
    makeSection(reducePage, kFollowParamReduceSection, kFollowParamReduceSectionLabel);
    KnobButtonPtr reduceKeyframes = AppManager::createKnob<KnobButton>(host, std::string(kFollowParamReduceKeyframesLabel));
    reduceKeyframes->setIsPersistent(false);
    reduceKeyframes->setAddNewLine(false);
    setUp(reduceKeyframes, kFollowParamReduceKeyframes, kFollowParamReduceKeyframesHint);
    reducePage->addKnob(reduceKeyframes);
    _imp->reduceKeyframes = reduceKeyframes;

    KnobDoublePtr reduceTolerance = AppManager::createKnob<KnobDouble>(host, std::string(kFollowParamReduceToleranceLabel));
    reduceTolerance->setDefaultValue(kVectorFollowDefaultTolerance);
    reduceTolerance->setMinimum(0.);
    reduceTolerance->setDisplayMinimum(0.);
    reduceTolerance->setDisplayMaximum(5.);
    setUp(reduceTolerance, kFollowParamReduceTolerance, kFollowParamReduceToleranceHint);
    reducePage->addKnob(reduceTolerance);
    _imp->reduceTolerance = reduceTolerance;

    KnobChoicePtr reduceTarget = AppManager::createKnob<KnobChoice>(host, std::string(kFollowParamReduceTargetLabel));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("shapeKeys", "Shape Keys", "The keys of the shapes themselves."));
        options.push_back(ChoiceOption("followLayer", "Follow Layer", "The keys of the shapes' follow layers, or their own keys for shapes without one."));
        reduceTarget->populateChoices(options);
    }
    reduceTarget->setDefaultValue(eReduceTargetFollowLayer);
    setUp(reduceTarget, kFollowParamReduceTarget, kFollowParamReduceTargetHint);
    reducePage->addKnob(reduceTarget);
    _imp->reduceTarget = reduceTarget;

    KnobChoicePtr reduceRange = AppManager::createKnob<KnobChoice>(host, std::string(kFollowParamReduceRangeLabel));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("allKeyframes", "All Keyframes", "Every key of the selected shapes."));
        options.push_back(ChoiceOption("frameRange", "Frame Range", "The keys from Reduce In to Reduce Out."));
        reduceRange->populateChoices(options);
    }
    reduceRange->setAddNewLine(false);
    setUp(reduceRange, kFollowParamReduceRange, kFollowParamReduceRangeHint);
    reducePage->addKnob(reduceRange);
    _imp->reduceRange = reduceRange;

    KnobIntPtr reduceIn = AppManager::createKnob<KnobInt>(host, std::string(kFollowParamReduceInLabel));
    reduceIn->setDefaultValue(1);
    reduceIn->setAddNewLine(false);
    reduceIn->setSecretByDefault(true);
    setUp(reduceIn, kFollowParamReduceIn, kFollowParamReduceInHint);
    reducePage->addKnob(reduceIn);
    _imp->reduceIn = reduceIn;

    KnobIntPtr reduceOut = AppManager::createKnob<KnobInt>(host, std::string(kFollowParamReduceOutLabel));
    reduceOut->setDefaultValue(100);
    reduceOut->setSecretByDefault(true);
    setUp(reduceOut, kFollowParamReduceOut, kFollowParamReduceOutHint);
    reducePage->addKnob(reduceOut);
    _imp->reduceOut = reduceOut;

    if (node) {
        Imp* imp = _imp.get();
        _imp->inputConnection = QObject::connect(node.get(), &Node::inputChanged, host, [imp](int inputNb) {
            if (inputNb == imp->vectorsInput) {
                imp->refreshVisibility();
            }
        });
        _imp->callbacks.reset(new QObject());
        if (const RotoCurveContextPtr context = node->getCurveContext()) {
            QObject::connect(context.get(), &RotoCurveContext::selectionChanged, _imp->callbacks.get(), [imp](int) {
                imp->scheduleLayerRefresh();
            });
            // Undo, redo and follows change layers without changing the selection.
            QObject::connect(context.get(), &RotoCurveContext::refreshViewerOverlays, _imp->callbacks.get(), [imp]() {
                imp->scheduleLayerRefresh();
            });
        }
        _imp->scheduleLayerRefresh();
    }
    _imp->refreshVisibility();
}

bool
VectorFollowControls::onKnobChanged(KnobI* k)
{
    Imp& imp = *_imp;
    if ((k == imp.range.get()) || (k == imp.reduceRange.get())) {
        imp.refreshRangeKnobs();

        return true;
    }

    if (k == imp.reduceKeyframes.get()) {
        imp.reduce(imp.selection().items);

        return true;
    }

    if (k == imp.layerEnabled.get()) {
        // A write of refreshLayerKnobs() held back by a render comes back here once the render
        // ends, outside syncingLayerKnobs: it shows the layers as they are, and is no edit.
        if (!imp.syncingLayerKnobs && (imp.layerEnabled->getValue() != imp.selectedLayersEnabled())) {
            imp.editLayers(imp.layerEnabled->getValue() ? Imp::LayerEdit::eEnable : Imp::LayerEdit::eDisable);
        }

        return true;
    }
    if (k == imp.clearLayer.get()) {
        imp.editLayers(Imp::LayerEdit::eClear);

        return true;
    }
    if (k == imp.bakeLayer.get()) {
        imp.editLayers(Imp::LayerEdit::eBake);

        return true;
    }

    VectorFollowMode mode = VectorFollowMode::eFollow;
    VectorFollowDirection direction = VectorFollowDirection::eForward;
    FollowSpan span = FollowSpan::eOneFrame;
    if (k == imp.blendBetweenKeys.get()) {
        mode = VectorFollowMode::eBlendBetweenKeys;
        span = FollowSpan::eWholeRange;
    } else if (k == imp.rangeBackward.get()) {
        direction = VectorFollowDirection::eBackward;
        span = FollowSpan::eWholeRange;
    } else if (k == imp.backwardToStart.get()) {
        direction = VectorFollowDirection::eBackward;
        span = FollowSpan::eToRangeEnd;
    } else if (k == imp.backwardOne.get()) {
        direction = VectorFollowDirection::eBackward;
    } else if (k == imp.forwardToEnd.get()) {
        span = FollowSpan::eToRangeEnd;
    } else if (k == imp.rangeForward.get()) {
        span = FollowSpan::eWholeRange;
    } else if (k != imp.forwardOne.get()) {
        return k == imp.forwardLayer.get() || k == imp.backwardLayer.get() || k == imp.confidenceLayer.get() || k == imp.model.get() || k == imp.reduceTolerance.get() || k == imp.reduceTarget.get() || k == imp.reduceIn.get() || k == imp.reduceOut.get() || k == imp.confidenceThreshold.get() || k == imp.in.get() || k == imp.out.get();
    }

    imp.follow(imp.selection(), mode, direction, span);

    return true;
}

void
VectorFollowControls::onKnobsLoaded()
{
    _imp->refreshRangeKnobs();
}

NodePtr
VectorFollowControls::getVectorsSource() const
{
    return _imp->vectorsSource();
}

VectorFollowLayers
VectorFollowControls::getLayers() const
{
    return _imp->layers();
}

void
VectorFollowControls::getShortcuts(std::list<PluginActionShortcut>* shortcuts)
{
    shortcuts->push_back(PluginActionShortcut(kFollowParamRangeBackward, kFollowParamRangeBackwardLabel));
    shortcuts->push_back(PluginActionShortcut(kFollowParamBackwardToStart, kFollowParamBackwardToStartLabel));
    shortcuts->push_back(PluginActionShortcut(kFollowParamBackwardOne, kFollowParamBackwardOneLabel));
    shortcuts->push_back(PluginActionShortcut(kFollowParamForwardOne, kFollowParamForwardOneLabel));
    shortcuts->push_back(PluginActionShortcut(kFollowParamForwardToEnd, kFollowParamForwardToEndLabel));
    shortcuts->push_back(PluginActionShortcut(kFollowParamRangeForward, kFollowParamRangeForwardLabel));
    shortcuts->push_back(PluginActionShortcut(kFollowParamBlendBetweenKeys, kFollowParamBlendBetweenKeysLabel));
    shortcuts->push_back(PluginActionShortcut(kFollowParamLayerEnabled, kFollowParamLayerEnabledLabel));
    shortcuts->push_back(PluginActionShortcut(kFollowParamClearLayer, kFollowParamClearLayerLabel));
    shortcuts->push_back(PluginActionShortcut(kFollowParamBakeLayer, kFollowParamBakeLayerLabel));
}

bool
VectorFollowControls::isFollowing() const
{
    return _imp->task && _imp->task->isFollowing();
}

void
VectorFollowControls::abortFollow(bool wait)
{
    if (_imp->task) {
        _imp->task->abortFollow(wait);
    }
}

bool
VectorFollowControls::getLastReport(VectorFollowReport* report) const
{
    return _imp->task && _imp->task->getLastReport(report);
}

std::vector<RotoCurvePanelHook::Column>
VectorFollowControls::getColumns() const
{
    return std::vector<Column>();
}

std::string
VectorFollowControls::getItemText(const RotoItemPtr& /*item*/,
                                  int /*column*/) const
{
    return std::string();
}

std::vector<RotoCurvePanelHook::MenuAction>
VectorFollowControls::getItemMenuActions(const std::list<RotoItemPtr>& items) const
{
    bool anyDrawable = false;
    for (const RotoItemPtr& item : items) {
        anyDrawable = anyDrawable || bool(std::dynamic_pointer_cast<RotoDrawableItem>(item));
    }
    std::vector<MenuAction> actions;
    MenuAction action;
    action.id = kFollowMenuActionId;
    action.label = QCoreApplication::translate("VectorFollowControls", "Follow Vectors...").toStdString();
    action.enabled = anyDrawable;
    actions.push_back(action);
    action.id = kReduceMenuActionId;
    action.label = QCoreApplication::translate("VectorFollowControls", "Reduce Keyframes").toStdString();
    actions.push_back(action);

    return actions;
}

void
VectorFollowControls::onItemMenuActionTriggered(const std::string& actionId,
                                                const std::list<RotoItemPtr>& items)
{
    if ((actionId != kFollowMenuActionId) && (actionId != kReduceMenuActionId)) {
        return;
    }
    VectorFollowParams params;
    for (const RotoItemPtr& item : items) {
        RotoDrawableItemPtr drawable = std::dynamic_pointer_cast<RotoDrawableItem>(item);
        if (drawable) {
            params.items.push_back(drawable);
        }
    }
    if (actionId == kReduceMenuActionId) {
        _imp->reduce(params.items);

        return;
    }
    _imp->follow(params, VectorFollowMode::eFollow, VectorFollowDirection::eForward, FollowSpan::eToRangeEnd);
}

NATRON_NAMESPACE_EXIT
