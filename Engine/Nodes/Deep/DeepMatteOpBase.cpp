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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "DeepMatteOpBase.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/DeepLayers.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/Project.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_ENTER

namespace {
class MatteColorOp
    : public DeepColorOp {
public:
    DeepMatteSourcePtr source;
    DeepMatteOperationEnum operation;
    bool unpremultData;

    MatteColorOp()
        : source()
        , operation(eDeepMatteOperationReplace)
        , unpremultData(true)
    {
    }

    virtual double perSampleAuxiliary(const double* values,
                                      int count,
                                      double alpha) const OVERRIDE FINAL
    {
        double data[3] = { 0., 0., 0. };

        for (int i = 0; i < std::min(count, 3); ++i) {
            data[i] = (unpremultData && (alpha != 0.)) ? quotientOrInfinity(values[i], alpha) : values[i];
        }

        return source->matte(data);
    }

    virtual double perChannel(double value,
                              int colorIndex,
                              double perSampleData) const OVERRIDE FINAL
    {
        return DeepMatteMath::combine(operation, value, source->channelMatte(perSampleData, colorIndex));
    }
};
enum SelectionTransformOrderEnum {
    eSelectionTransformOrderSRT = 0,
    eSelectionTransformOrderSTR,
    eSelectionTransformOrderRST,
    eSelectionTransformOrderRTS,
    eSelectionTransformOrderTSR,
    eSelectionTransformOrderTRS,
};

GeoMatrix4
translationMatrix(double x,
                  double y,
                  double z)
{
    GeoMatrix4 m = geoMatrixIdentity();

    m[3] = x;
    m[7] = y;
    m[11] = z;

    return m;
}

double
knobValue(const KnobDoubleWPtr& weak,
          double time,
          int dimension,
          double fallback)
{
    KnobDoublePtr knob = weak.lock();

    return knob ? knob->getValueAtTime(time, dimension) : fallback;
}

std::array<double, 3>
vectorValue(const KnobDoubleWPtr& weak,
            double time,
            double fallback)
{
    return { knobValue(weak, time, 0, fallback), knobValue(weak, time, 1, fallback), knobValue(weak, time, 2, fallback) };
}

int
choiceValue(const KnobChoiceWPtr& weak,
            double time,
            int fallback,
            int count)
{
    KnobChoicePtr knob = weak.lock();
    const int value = knob ? knob->getValueAtTime(time) : fallback;

    return ((value >= 0) && (value < count)) ? value : fallback;
}

KnobDoublePtr
createSelectionVector(const KnobDoublePtr& knob,
                      const KnobGroupPtr& group,
                      const char* name,
                      const QString& hint,
                      int dimension,
                      double defaultValue,
                      double displayMin,
                      double displayMax)
{
    knob->setName(name);
    knob->setHintToolTip(hint);
    for (int d = 0; d < dimension; ++d) {
        knob->setDefaultValue(defaultValue, d);
        knob->setDisplayMinimum(displayMin, d);
        knob->setDisplayMaximum(displayMax, d);
    }
    group->addKnob(knob);

    return knob;
}
} // anonymous namespace

DeepMatteOpBase::DeepMatteOpBase(NodePtr node)
    : DeepColorOpBase(node)
    , _dataLayer()
    , _dataChannel()
    , _unpremultData()
    , _operation()
    , _sampleArea()
    , _deepPick()
    , _pickReader(new DeepReadWorker)
    , _pickSerial(0)
    , _shownPickSerial(0)
    , _pickEdits(0)
    , _registrySignatureMutex()
    , _registrySignature()
{
}

DeepMatteOpBase::~DeepMatteOpBase()
{
    _pickReader->shutdown();
}

void
DeepMatteOpBase::initializeLeadingKnobs(const KnobPagePtr& page)
{
    const DeepMatteDataSpec spec = matteDataSpec();
    NodePtr node = getNode();

    if (spec.singleChannel) {
        KnobChannelSelectPtr channel = createKnob<KnobChannelSelect>(spec.label);
        channel->setName(spec.name);
        channel->setAnimationEnabled(false);
        channel->setDefaultValue(channel->encode(std::string()));
        channel->setHintToolTip(spec.hint);
        page->addKnob(channel);
        _dataChannel = channel;
        if (node) {
            node->declareLayerKnob(channel, 0, LayerKnobSpec::eRoleInputBound);
        }
    } else {
        KnobLayerSelectPtr layer = createKnob<KnobLayerSelect>(spec.label);
        layer->setName(spec.name);
        layer->setWithChannelButtons(false);
        layer->setAllowNone(true);
        layer->setAnimationEnabled(false);
        layer->setDefaultValue(layer->encode(spec.defaultLayer, std::vector<std::string>()));
        layer->setHintToolTip(spec.hint);
        page->addKnob(layer);
        _dataLayer = layer;
        if (node) {
            node->declareLayerKnob(layer, 0, LayerKnobSpec::eRoleInputBound);
        }
    }

    KnobBoolPtr unpremultData = createKnob<KnobBool>(spec.unpremultLabel);
    unpremultData->setName(spec.unpremultName);
    unpremultData->setDefaultValue(true);
    unpremultData->setHintToolTip(spec.unpremultHint);
    page->addKnob(unpremultData);
    _unpremultData = unpremultData;
} // DeepMatteOpBase::initializeLeadingKnobs

void
DeepMatteOpBase::onChannelsSelectorRefreshed()
{
    NodePtr node = getNode();
    AppInstancePtr app = getApp();
    KnobChannelSetPtr output = std::dynamic_pointer_cast<KnobChannelSet>(node ? node->getKnobByName(kDeepMatteOpParamOutput) : KnobIPtr());

    if (!output || !app) {
        return;
    }
    std::list<ImageLayerDesc> registryPlanes;
    node->listLayersForKnob(output, app->getTimeLine()->currentFrame(), ViewIdx(0), &registryPlanes);
    std::string signature;
    const std::vector<ResolvedLayer> resolved = output->resolve(registryPlanes);
    for (std::vector<ResolvedLayer>::const_iterator it = resolved.begin(); it != resolved.end(); ++it) {
        signature += it->desc.getLayerID() + ":" + it->channels.to_string() + ":" + it->zeroChannels.to_string() + ";";
    }
    {
        std::lock_guard<std::mutex> lock(_registrySignatureMutex);
        if (signature == _registrySignature) {
            return;
        }
        _registrySignature = signature;
    }
    node->markHashDirty();
}

void
DeepMatteOpBase::appendNodeContentHash(ContentHasher& h) const
{
    std::lock_guard<std::mutex> lock(_registrySignatureMutex);
    h.appendString(_registrySignature);
}

std::string
DeepMatteOpBase::channelsKnobName() const
{
    return kDeepMatteOpParamOutput;
}

QString
DeepMatteOpBase::channelsKnobLabel() const
{
    return tr("Output");
}

QString
DeepMatteOpBase::channelsKnobHint() const
{
    return tr("The layers and channels the matte is written to, deepMatte.alpha by default. A project layer the "
              "Source lacks is added to the output, starting at zero, so the matte can be kept apart from the "
              "colour; New layer... creates a project layer. A, Z and ZBack are never written.");
}

std::string
DeepMatteOpBase::channelsKnobDefaultLayer() const
{
    return kDeepMatteOpDefaultOutputLayer;
}

bool
DeepMatteOpBase::channelsKnobCreatesLayers() const
{
    return true;
}

bool
DeepMatteOpBase::getAuxiliaryChannels(double /*time*/,
                                      ViewIdx /*view*/,
                                      const std::list<ImageLayerDesc>& present,
                                      std::vector<std::string>* names,
                                      QString* error) const
{
    const DeepMatteDataSpec spec = matteDataSpec();

    if (spec.singleChannel) {
        KnobChannelSelectPtr channel = _dataChannel.lock();
        if (!channel || channel->isNone()) {
            *error = tr("Choose the %1 channel.").arg(spec.label);

            return false;
        }
        ImageLayerDesc layer;
        int index = -1;
        const std::string name = (channel->resolve(present, &layer, &index) && (index >= 0)) ? DeepLayers::channelName(layer, index) : std::string();
        if (name.empty()) {
            *error = tr("The Source has no channel matching %1.").arg(spec.label);

            return false;
        }
        names->push_back(name);

        return true;
    }

    KnobLayerSelectPtr layer = _dataLayer.lock();
    const std::string layerID = layer ? layer->getLayer() : std::string();
    if (layerID.empty() || (layerID == kNatronLayerSelectAll)) {
        *error = tr("Choose the %1 layer.").arg(spec.label);

        return false;
    }
    if (ImageLayerDesc::isColorViewID(layerID)) {
        const ImageLayerDesc& rgba = ImageLayerDesc::getRGBAComponents();
        for (int i = 0; i < 3; ++i) {
            const int bit = ImageLayerDesc::colorViewChannelBit(layerID, i);
            if (bit < 0) {
                break;
            }
            names->push_back(DeepLayers::channelName(rgba, bit));
        }

        return true;
    }
    ResolvedLayer resolved;
    if (!layer->resolve(present, &resolved)) {
        *error = tr("The Source has no layer %1.").arg(QString::fromStdString(layerID));
        if (!spec.missingLayerHint.isEmpty()) {
            *error += QLatin1Char(' ') + spec.missingLayerHint;
        }

        return false;
    }
    for (int i = 0; (i < 3) && (i < resolved.desc.getNumComponents()); ++i) {
        const std::string name = DeepLayers::channelName(resolved.desc, i);
        if (name.empty()) {
            break;
        }
        names->push_back(name);
    }

    return true;
} // DeepMatteOpBase::getAuxiliaryChannels

void
DeepMatteOpBase::initializeColorOpKnobs(const KnobPagePtr& page)
{
    KnobChoicePtr operation = createKnob<KnobChoice>(tr("Operation"));

    operation->setName(kDeepMatteOpParamOperation);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("replace", tr("Replace").toStdString(), tr("The output is the matte.").toStdString()));
        options.push_back(ChoiceOption("union", tr("Union").toStdString(), tr("input + matte - input * matte.").toStdString()));
        options.push_back(ChoiceOption("mask", tr("Mask").toStdString(), tr("input * matte.").toStdString()));
        options.push_back(ChoiceOption("stencil", tr("Stencil").toStdString(), tr("input * (1 - matte).").toStdString()));
        options.push_back(ChoiceOption("out", tr("Out").toStdString(), tr("(1 - input) * matte.").toStdString()));
        options.push_back(ChoiceOption("min", tr("Min").toStdString(), tr("The smaller of input and matte.").toStdString()));
        options.push_back(ChoiceOption("max", tr("Max").toStdString(), tr("The larger of input and matte.").toStdString()));
        operation->populateChoices(options);
    }
    operation->setDefaultValue((int)eDeepMatteOperationReplace);
    operation->setHintToolTip(tr("How the matte is combined with each Output channel's value, taken "
                                 "unpremultiplied when Unpremult is on."));
    page->addKnob(operation);
    _operation = operation;

    initializeMatteKnobs(page);
}

KnobGroupPtr
DeepMatteOpBase::createSelectionKnobs(const KnobPagePtr& page,
                                      SelectionKnobs* knobs)
{
    KnobGroupPtr group = createKnob<KnobGroup>(tr("Selection"));

    group->setName(kDeepMatteOpParamSelection);
    group->setDefaultValue(true);
    group->setHintToolTip(tr("The 3D transform placing the selection in the space of the input data."));
    page->addKnob(group);

    KnobChoicePtr transformOrder = createKnob<KnobChoice>(tr("Transform Order"));
    transformOrder->setName(kDeepMatteOpParamTransformOrder);
    {
        std::vector<ChoiceOption> options;
        for (const char* order : { "SRT", "STR", "RST", "RTS", "TSR", "TRS" }) {
            options.push_back(ChoiceOption(order, order, ""));
        }
        transformOrder->populateChoices(options);
    }
    transformOrder->setDefaultValue((int)eSelectionTransformOrderSRT);
    transformOrder->setAddNewLine(false);
    transformOrder->setHintToolTip(tr("The order scale (with skew), rotate and translate are applied in, about the "
                                      "pivot: SRT scales first and translates last."));
    group->addKnob(transformOrder);
    knobs->transformOrder = transformOrder;

    KnobChoicePtr rotateOrder = createKnob<KnobChoice>(tr("Rotate Order"));
    rotateOrder->setName(kDeepMatteOpParamRotateOrder);
    {
        std::vector<ChoiceOption> options;
        for (const char* order : { "XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX" }) {
            options.push_back(ChoiceOption(order, order, ""));
        }
        rotateOrder->populateChoices(options);
    }
    rotateOrder->setDefaultValue((int)eGeoRotateOrderZXY);
    rotateOrder->setHintToolTip(tr("The order the three rotations are applied in: ZXY turns about Z first, then X, then Y."));
    group->addKnob(rotateOrder);
    knobs->rotateOrder = rotateOrder;

    knobs->translate = createSelectionVector(createKnob<KnobDouble>(tr("Translate"), 3), group, kDeepMatteOpParamTranslate,
                                             tr("The move along X, Y and Z."), 3, 0., -10., 10.);
    knobs->rotate = createSelectionVector(createKnob<KnobDouble>(tr("Rotate"), 3), group, kDeepMatteOpParamRotate,
                                          tr("Rotations about X, Y and Z, in degrees, applied in the rotate order."),
                                          3, 0., -180., 180.);
    knobs->scale = createSelectionVector(createKnob<KnobDouble>(tr("Scale"), 3), group, kDeepMatteOpParamScale,
                                         tr("Scale along X, Y and Z, multiplied by the uniform scale."), 3, 1., 0., 10.);
    knobs->uniformScale = createSelectionVector(createKnob<KnobDouble>(tr("Uniform Scale")), group, kDeepMatteOpParamUniformScale,
                                                tr("Scale along every axis, multiplied into the scale."), 1, 1., 0., 10.);
    knobs->skew = createSelectionVector(createKnob<KnobDouble>(tr("Skew"), 3), group, kDeepMatteOpParamSkew,
                                        tr("Shears applied before the scale: x gains Skew X times y and Skew Z times z, "
                                           "and y gains Skew Y times z."),
                                        3, 0., -1., 1.);
    knobs->pivot = createSelectionVector(createKnob<KnobDouble>(tr("Pivot"), 3), group, kDeepMatteOpParamPivot,
                                         tr("The point the scale, skew and rotation are about."), 3, 0., -10., 10.);

    return group;
} // DeepMatteOpBase::createSelectionKnobs

std::optional<GeoMatrix4>
DeepMatteOpBase::selectionInverseAt(const SelectionKnobs& knobs,
                                    double time)
{
    const std::array<double, 3> translate = vectorValue(knobs.translate, time, 0.);
    const std::array<double, 3> rotate = vectorValue(knobs.rotate, time, 0.);
    const std::array<double, 3> scale = vectorValue(knobs.scale, time, 1.);
    const double uniformScale = knobValue(knobs.uniformScale, time, 0, 1.);
    const std::array<double, 3> skew = vectorValue(knobs.skew, time, 0.);
    const std::array<double, 3> pivot = vectorValue(knobs.pivot, time, 0.);
    const GeoRotateOrderEnum rotateOrder = (GeoRotateOrderEnum)choiceValue(knobs.rotateOrder, time, (int)eGeoRotateOrderZXY, 6);
    const int transformOrder = choiceValue(knobs.transformOrder, time, (int)eSelectionTransformOrderSRT, 6);

    GeoMatrix4 scaling = geoMatrixIdentity();
    scaling[0] = productOrInfinity(scale[0], uniformScale);
    scaling[5] = productOrInfinity(scale[1], uniformScale);
    scaling[10] = productOrInfinity(scale[2], uniformScale);
    GeoMatrix4 shear = geoMatrixIdentity();
    shear[1] = skew[0];
    shear[6] = skew[1];
    shear[2] = skew[2];
    const GeoMatrix4 s = geoMatrixMultiply(scaling, shear);
    const GeoMatrix4 r = geoComposeTransform({ 0., 0., 0. }, rotate, { 1., 1., 1. }, { 0., 0., 0. }, rotateOrder);
    const GeoMatrix4 t = translationMatrix(translate[0], translate[1], translate[2]);

    // Column vectors: the operation applied first is the rightmost factor.
    const GeoMatrix4* ordered[3] = { &t, &r, &s };
    switch (transformOrder) {
    case eSelectionTransformOrderSTR:
        ordered[0] = &r;
        ordered[1] = &t;
        ordered[2] = &s;
        break;
    case eSelectionTransformOrderRST:
        ordered[0] = &t;
        ordered[1] = &s;
        ordered[2] = &r;
        break;
    case eSelectionTransformOrderRTS:
        ordered[0] = &s;
        ordered[1] = &t;
        ordered[2] = &r;
        break;
    case eSelectionTransformOrderTSR:
        ordered[0] = &r;
        ordered[1] = &s;
        ordered[2] = &t;
        break;
    case eSelectionTransformOrderTRS:
        ordered[0] = &s;
        ordered[1] = &r;
        ordered[2] = &t;
        break;
    case eSelectionTransformOrderSRT:
    default:
        break;
    }
    GeoMatrix4 m = translationMatrix(pivot[0], pivot[1], pivot[2]);
    for (int i = 0; i < 3; ++i) {
        m = geoMatrixMultiply(m, *ordered[i]);
    }
    m = geoMatrixMultiply(m, translationMatrix(-pivot[0], -pivot[1], -pivot[2]));

    return geoMatrixInverse(m);
} // DeepMatteOpBase::selectionInverseAt

bool
DeepMatteOpBase::isColourPickChange(ValueChangedReasonEnum reason) const
{
    AppInstancePtr app = getApp();
    const bool loading = app && app->getProject() && app->getProject()->isLoadingProject();
    UndoRecorderPtr recorder = app ? app->getUndoRecorder() : UndoRecorderPtr();
    const bool replaying = app && (app->isReplayingUndo() || (recorder && recorder->isReplaying()));

    return !loading && !replaying && (reason != eValueChangedReasonTimeChanged) && (reason != eValueChangedReasonSlaveRefresh) && (reason != eValueChangedReasonRestoreDefault);
}

void
DeepMatteOpBase::createDeepPickKnobs(const KnobPagePtr& page,
                                     const QString& pickHint)
{
    KnobChoicePtr sampleArea = createKnob<KnobChoice>(tr("Sample Area"));

    sampleArea->setName(kDeepMatteOpParamSampleArea);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("closest", tr("Closest").toStdString(), tr("The sample nearest the camera.").toStdString()));
        options.push_back(ChoiceOption("furthest", tr("Furthest").toStdString(), tr("The sample furthest from the camera.").toStdString()));
        sampleArea->populateChoices(options);
    }
    sampleArea->setDefaultValue((int)eDeepMatteSampleAreaClosest);
    sampleArea->setAnimationEnabled(false);
    sampleArea->setEvaluateOnChange(false);
    sampleArea->setHashExempt(true);
    sampleArea->setHintToolTip(tr("Which of the picked pixel's deep samples Deep Pick reads."));
    page->addKnob(sampleArea);
    _sampleArea = sampleArea;

    KnobDoublePtr deepPick = createKnob<KnobDouble>(tr("Deep Pick"), 2);
    deepPick->setName(kDeepMatteOpParamDeepPick);
    for (int d = 0; d < 2; ++d) {
        deepPick->setMinimum(-DBL_MAX, d);
        deepPick->setMaximum(DBL_MAX, d);
    }
    deepPick->setPositionPicker(true);
    deepPick->setAnimationEnabled(false);
    deepPick->setEvaluateOnChange(false);
    deepPick->setIsPersistent(false);
    deepPick->setHashExempt(true);
    deepPick->setHintToolTip(pickHint);
    page->addKnob(deepPick);
    _deepPick = deepPick;
}

void
DeepMatteOpBase::applyDeepPick(const std::array<double, 3>& /*data*/,
                               double /*time*/)
{
}

bool
DeepMatteOpBase::pickedSampleData(const std::vector<std::string>& channelNames,
                                  const std::vector<DeepSample>& samples,
                                  const std::vector<std::string>& dataNames,
                                  DeepMatteSampleAreaEnum area,
                                  bool unpremult,
                                  std::array<double, 3>* data)
{
    const DeepSample* picked = NULL;

    for (std::size_t i = 0; i < samples.size(); ++i) {
        const DeepSample& sample = samples[i];
        if (std::isnan(sample.z)) {
            continue;
        }
        if (!picked) {
            picked = &sample;
            continue;
        }
        const bool sameFront = (sample.z == picked->z);
        const bool better = (area == eDeepMatteSampleAreaFurthest) ? ((sample.z > picked->z) || (sameFront && std::isgreater(sample.zback, picked->zback))) : ((sample.z < picked->z) || (sameFront && std::isless(sample.zback, picked->zback)));
        if (better) {
            picked = &sample;
        }
    }
    if (!picked) {
        return false;
    }

    std::vector<std::string>::const_iterator alphaIt = std::find(channelNames.begin(), channelNames.end(), std::string("A"));
    const std::size_t alphaIndex = (std::size_t)(alphaIt - channelNames.begin());
    const double alpha = (alphaIt != channelNames.end()) && (alphaIndex < picked->channels.size()) ? picked->channels[alphaIndex] : 1.;
    std::array<double, 3> values = { 0., 0., 0. };
    for (std::size_t i = 0; (i < dataNames.size()) && (i < 3); ++i) {
        std::vector<std::string>::const_iterator found = std::find(channelNames.begin(), channelNames.end(), dataNames[i]);
        const std::size_t index = (std::size_t)(found - channelNames.begin());
        if ((found == channelNames.end()) || (index >= picked->channels.size())) {
            continue;
        }
        const double value = picked->channels[index];
        values[i] = (unpremult && (alpha != 0.)) ? quotientOrInfinity(value, alpha) : value;
    }
    *data = values;

    return true;
} // DeepMatteOpBase::pickedSampleData

void
DeepMatteOpBase::requestDeepPick(double x,
                                 double y,
                                 double time,
                                 ViewIdx view)
{
    if (!_deepPick.lock()) {
        return;
    }
    PickRequest request;
    request.serial = ++_pickSerial;
    request.edits = _pickEdits;
    request.hash = getHash();
    request.x = x;
    request.y = y;
    request.time = time;
    request.view = view;
    KnobChoicePtr sampleArea = _sampleArea.lock();
    request.area = (sampleArea && (sampleArea->getValue() == (int)eDeepMatteSampleAreaFurthest)) ? eDeepMatteSampleAreaFurthest : eDeepMatteSampleAreaClosest;
    request.unpremult = readBoolKnob(_unpremultData, time, true);

    _pickReader->request(getNode(), [request](EffectInstance* effect, const AbortableRenderInfoPtr& abortInfo, DeepReadWorker::Delivery* deliver) {
        DeepMatteOpBase* self = dynamic_cast<DeepMatteOpBase*>(effect);
        if (!self) {
            return false;
        }
        std::array<double, 3> data = { 0., 0., 0. };
        const bool found = self->readDeepPick(request, abortInfo, &data);
        if (abortInfo->isAborted()) {
            return false;
        }
        *deliver = [self, request, found, data]() {
            self->onDeepPickRead(request, found, data);
        };

        return true;
    });
} // DeepMatteOpBase::requestDeepPick

bool
DeepMatteOpBase::isDeepPickPending() const
{
    return _shownPickSerial < _pickSerial;
}

bool
DeepMatteOpBase::readDeepPick(const PickRequest& request,
                              const AbortableRenderInfoPtr& abortInfo,
                              std::array<double, 3>* data)
{
    std::list<ImageLayerDesc> present;
    getPresentLayers(request.time, request.view, 0, &present);
    std::vector<std::string> dataNames;
    QString error;
    if (!getAuxiliaryChannels(request.time, request.view, present, &dataNames, &error)) {
        return false;
    }
    if (abortInfo && abortInfo->isAborted()) {
        return false;
    }
    std::vector<std::string> channelNames;
    std::vector<DeepSample> samples;
    if (!sampleNodeDeepInputAt(getNode(), 0, request.time, request.view, request.x, request.y, &channelNames, &samples, abortInfo)) {
        return false;
    }
    if (abortInfo && abortInfo->isAborted()) {
        return false;
    }

    return pickedSampleData(channelNames, samples, dataNames, request.area, request.unpremult, data);
} // DeepMatteOpBase::readDeepPick

void
DeepMatteOpBase::onDeepPickRead(const PickRequest& request,
                                bool found,
                                const std::array<double, 3>& data)
{
    if (request.serial != _pickSerial) {
        return;
    }
    _shownPickSerial = request.serial;
    // The hash covers the node's rendered knobs and everything upstream; the edit count covers its
    // knobs outside the hash, such as Sample Area.
    if (!found || (request.edits != _pickEdits) || (getHash() != request.hash)) {
        return;
    }
    UndoStepGuard step(getApp(), tr("Deep Pick").toStdString());
    applyDeepPick(data, request.time);
} // DeepMatteOpBase::onDeepPickRead

void
DeepMatteOpBase::quitBackgroundWork(bool blocking)
{
    DeepColorOpBase::quitBackgroundWork(blocking);
    _pickReader->cancel(blocking);
    _shownPickSerial = _pickSerial;
}

bool
DeepMatteOpBase::knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread)
{
    KnobDoublePtr deepPick = _deepPick.lock();

    if (!deepPick || (k != deepPick.get())) {
        if (originatedFromMainThread && ((reason == eValueChangedReasonNatronGuiEdited) || (reason == eValueChangedReasonUserEdited))) {
            ++_pickEdits;
        }

        return DeepColorOpBase::knobChanged(k, reason, view, time, originatedFromMainThread);
    }
    // Only a pick or a typed position reads the samples. An undo or redo restores the knobs the pick
    // set from its own record, so it must not pick again.
    const bool picked = (reason == eValueChangedReasonNatronGuiEdited) || (reason == eValueChangedReasonUserEdited);
    if (originatedFromMainThread && picked && isColourPickChange(reason)) {
        requestDeepPick(deepPick->getValueAtTime(time, 0), deepPick->getValueAtTime(time, 1), time, ViewIdx(0));
    }

    return true;
} // DeepMatteOpBase::knobChanged

DeepColorOpPtr
DeepMatteOpBase::makeColorOp(double time,
                             ViewIdx view) const
{
    DeepMatteSourcePtr source = makeMatteSource(time, view);

    if (!source) {
        return DeepColorOpPtr();
    }
    std::unique_ptr<MatteColorOp> op(new MatteColorOp);
    op->source = std::move(source);
    op->unpremultData = readBoolKnob(_unpremultData, time, true);
    KnobChoicePtr operation = _operation.lock();
    const int index = operation ? operation->getValueAtTime(time) : (int)eDeepMatteOperationReplace;
    op->operation = ((index >= (int)eDeepMatteOperationReplace) && (index <= (int)eDeepMatteOperationMax)) ? (DeepMatteOperationEnum)index : eDeepMatteOperationReplace;

    return DeepColorOpPtr(op.release());
}

NATRON_NAMESPACE_EXIT
