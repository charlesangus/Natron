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

#include "DeepSample.h"

#include <algorithm>
#include <cfloat>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <iterator>
#include <list>
#include <mutex>
#include <optional>
#include <thread>

#include <QCoreApplication>
#include <QMetaObject>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/DeepImage.h"
#include "Engine/DeepLayers.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/Nodes/Metadata/PassiveKnobUpdate.h"
#include "Engine/RectD.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_ENTER

namespace {
std::string
formatValue(float value)
{
    char buffer[32];

    std::snprintf(buffer, sizeof(buffer), "%.9g", (double)value);

    return std::string(buffer);
}

int
indexOf(const std::vector<std::string>& names,
        const std::string& name)
{
    const std::vector<std::string>::const_iterator found = std::find(names.begin(), names.end(), name);

    return (found == names.end()) ? -1 : (int)(found - names.begin());
}
} // namespace

struct DeepSampleNode::Sampler {
    std::mutex mutex;
    std::condition_variable wake;
    std::condition_variable idle;
    std::optional<SampleRequest> pending;
    AbortableRenderInfoPtr running;
    bool quit = false;
    std::thread worker;

    void request(const SampleRequest& r)
    {
        std::lock_guard<std::mutex> locker(mutex);
        if (quit) {
            return;
        }
        pending = r;
        if (running) {
            running->setAborted();
        }
        if (!worker.joinable()) {
            worker = std::thread([this]() {
                run();
            });
        }
        wake.notify_one();
    }

    void cancel(bool blocking)
    {
        std::unique_lock<std::mutex> locker(mutex);
        pending.reset();
        if (running) {
            running->setAborted();
        }
        if (blocking && (worker.get_id() != std::this_thread::get_id())) {
            idle.wait(locker, [this]() {
                return !running;
            });
        }
    }

    void run()
    {
        std::unique_lock<std::mutex> locker(mutex);
        for (;;) {
            wake.wait(locker, [this]() {
                return quit || pending.has_value();
            });
            if (quit) {
                return;
            }
            const SampleRequest r = *pending;
            pending.reset();
            running = AbortableRenderInfo::create(true, 0);
            const AbortableRenderInfoPtr abortInfo = running;
            locker.unlock();

            // The references taken here may become the last ones while the read runs. They are
            // handed back to the main thread rather than dropped here, so that the node, and with
            // it this sampler, is never destroyed on this thread; that is what lets shutdown()
            // always join. Without an application there is no main thread to hand them to.
            QCoreApplication* app = QCoreApplication::instance();
            NodePtr node = app ? r.node.lock() : NodePtr();
            EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
            DeepSampleNode* reader = dynamic_cast<DeepSampleNode*>(effect.get());
            std::string text;
            const bool read = reader && reader->readTable(r, abortInfo, &text) && !abortInfo->isAborted();

            locker.lock();
            running.reset();
            idle.notify_all();
            if (node) {
                const U64 serial = r.serial;
                auto deliver = [node = std::move(node), effect = std::move(effect), read, serial, text = std::move(text)]() mutable {
                    DeepSampleNode* self = dynamic_cast<DeepSampleNode*>(effect.get());
                    if (read && self && (node->getEffectInstance() == effect)) {
                        self->onSamplesRead(serial, text);
                    }
                    effect.reset();
                    node.reset();
                };
                QMetaObject::invokeMethod(app, std::move(deliver), Qt::QueuedConnection);
            }
        }
    }

    void shutdown()
    {
        {
            std::lock_guard<std::mutex> locker(mutex);
            quit = true;
            pending.reset();
            if (running) {
                running->setAborted();
            }
            wake.notify_one();
        }
        if (worker.joinable()) {
            worker.join();
        }
    }
};

DeepSampleNode::DeepSampleNode(NodePtr node)
    : NativeEffectBase(node)
    , _position()
    , _accumulate()
    , _channels()
    , _samples()
    , _sampler(std::make_shared<Sampler>())
    , _requestSerial(0)
    , _shownSerial(0)
    , _hashRefreshPending(false)
{
}

DeepSampleNode::~DeepSampleNode()
{
    _sampler->shutdown();
}

void
DeepSampleNode::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobDoublePtr position = createKnob<KnobDouble>(tr("Position"), 2);
    position->setName(kDeepSampleParamPosition);
    for (int d = 0; d < 2; ++d) {
        position->setMinimum(-DBL_MAX, d);
        position->setMaximum(DBL_MAX, d);
        position->setDisplayMinimum(-10000., d);
        position->setDisplayMaximum(10000., d);
        position->setDefaultValue(0., d);
    }
    position->disableSlider();
    position->setPositionPicker(true);
    position->setEvaluateOnChange(false);
    position->setHashExempt(true);
    position->setHintToolTip(tr("The point whose pixel of the Source is listed, in canonical coordinates. Drag its "
                                "handle in the viewer, or turn on the picker button and Ctrl+click a pixel in the "
                                "viewer."));
    page->addKnob(position);
    position->setHasHostOverlayHandle(true);
    _position = position;

    KnobBoolPtr accumulate = createKnob<KnobBool>(tr("Accumulate"));
    accumulate->setName(kDeepSampleParamAccumulate);
    accumulate->setDefaultValue(false);
    accumulate->setAnimationEnabled(false);
    accumulate->setEvaluateOnChange(false);
    accumulate->setHashExempt(true);
    accumulate->setHintToolTip(tr("When on, the samples are sorted front to back and each row shows the composite of "
                                  "the samples up to it, each channel laid over the ones in front through A. The last "
                                  "row is the pixel's flattened value, except where samples overlap in depth, which are "
                                  "not split. When off, each row shows one sample as the Source stores it."));
    page->addKnob(accumulate);
    _accumulate = accumulate;

    KnobChannelSetPtr channels = createKnob<KnobChannelSet>(tr("Channels"));
    channels->setName(kDeepSampleParamChannels);
    channels->setAnimationEnabled(false);
    channels->setEvaluateOnChange(false);
    channels->setHashExempt(true);
    {
        std::vector<ChannelSetRow> all(1);
        all[0].mode = ChannelSetRow::eModeAll;
        channels->setDefaultValue(channels->encodeRows(all));
    }
    channels->setHintToolTip(tr("The layers and channels listed for each sample. Z and ZBack are always listed."));
    page->addKnob(channels);
    _channels = channels;

    NodePtr node = getNode();
    if (node) {
        node->declareLayerKnob(channels, 0, LayerKnobSpec::eRoleInputBound);
    }

    KnobStringPtr samples = createKnob<KnobString>(tr("Samples"));
    samples->setName(kDeepSampleParamSamples);
    samples->setAnimationEnabled(false);
    samples->setIsPersistent(false);
    samples->setEvaluateOnChange(false);
    samples->setHashExempt(true);
    samples->setDefaultValue(std::string());
    samples->setHintToolTip(tr("The samples of the pixel under Position at the current frame: a status line, then a "
                               "tab-separated header and one row per sample. Read only while the settings panel is "
                               "open. Right-click the table to copy the selected cells or all of it."));
    page->addKnob(samples);
    _samples = samples;
} // DeepSampleNode::initializeKnobs

StatusEnum
DeepSampleNode::getRegionOfDefinition(U64 /*hash*/,
                                      double time,
                                      const RenderScale& scale,
                                      ViewIdx view,
                                      RectD* rod)
{
    EffectInstancePtr input = getInput(0);

    if (!input) {
        return eStatusReplyDefault;
    }
    bool isProjectFormat = false;

    return input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, rod, &isProjectFormat);
}

Route
DeepSampleNode::route(double time,
                      ViewIdx /*view*/)
{
    if (!getInput(0)) {
        return Route::none();
    }

    return Route::input(0, time);
}

StatusEnum
DeepSampleNode::renderDeep(const DeepRenderActionArgs& args)
{
    const DeepImagePtr input = getInput(0) ? args.getInputDeepImage(0) : DeepImagePtr();

    // An unconnected Source renders as no samples and no channels, which the output starts as.
    if (!input) {
        return eStatusOK;
    }

    return renderDeepReshapingChannels(args, input, std::vector<std::string>(), std::vector<std::string>());
}

std::string
DeepSampleNode::formatSamples(const std::vector<std::string>& channelNames,
                              const std::vector<DeepSample>& samples,
                              const std::set<std::string>& selected,
                              bool accumulate)
{
    const std::size_t count = samples.size();
    std::string text = (count == 1) ? tr("1 sample").toStdString() : tr("%1 samples").arg((qulonglong)count).toStdString();

    if (count == 0) {
        return text;
    }

    static const char* const kLeading[] = { "A", "R", "G", "B" };
    std::vector<int> columns;
    std::string header = "Z\tZBack";
    for (const char* name : kLeading) {
        const int index = indexOf(channelNames, name);
        if ((index >= 0) && (selected.count(name) > 0)) {
            columns.push_back(index);
            header += '\t';
            header += name;
        }
    }
    for (std::size_t i = 0; i < channelNames.size(); ++i) {
        const std::string& name = channelNames[i];
        const bool leading = std::find_if(std::begin(kLeading), std::end(kLeading), [&name](const char* lead) {
                                 return name == lead;
                             })
            != std::end(kLeading);
        if (leading || (selected.count(name) == 0)) {
            continue;
        }
        columns.push_back((int)i);
        header += '\t';
        header += name;
    }
    text += '\n';
    text += header;

    std::vector<std::size_t> order(count);
    for (std::size_t i = 0; i < count; ++i) {
        order[i] = i;
    }
    if (accumulate) {
        std::stable_sort(order.begin(), order.end(), [&samples](std::size_t a, std::size_t b) {
            if (samples[a].z != samples[b].z) {
                return samples[a].z < samples[b].z;
            }

            return samples[a].zback < samples[b].zback;
        });
    }

    const int alphaIndex = indexOf(channelNames, "A");
    std::vector<float> running(channelNames.size(), 0.f);
    for (std::size_t i = 0; i < count; ++i) {
        const DeepSample& sample = samples[order[i]];
        if (accumulate) {
            // Every channel goes over through the alpha in front of this sample, so a Source
            // without A is never occluded and its rows are plain running sums.
            const float transmitted = 1.f - ((alphaIndex >= 0) ? running[alphaIndex] : 0.f);
            for (std::size_t c = 0; (c < running.size()) && (c < sample.channels.size()); ++c) {
                running[c] += transmitted * sample.channels[c];
            }
        }
        text += '\n';
        text += formatValue(sample.z);
        text += '\t';
        text += formatValue(sample.zback);
        for (std::size_t c = 0; c < columns.size(); ++c) {
            const std::size_t index = (std::size_t)columns[c];
            float value = 0.f;
            if (accumulate) {
                value = running[index];
            } else if (index < sample.channels.size()) {
                value = sample.channels[index];
            }
            text += '\t';
            text += formatValue(value);
        }
    }

    return text;
} // DeepSampleNode::formatSamples

bool
DeepSampleNode::makeRequest(double time,
                            ViewIdx view,
                            SampleRequest* request,
                            std::string* status)
{
    if (!getInput(0)) {
        *status = tr("No Source is connected.").toStdString();

        return false;
    }

    KnobDoublePtr position = _position.lock();
    KnobBoolPtr accumulate = _accumulate.lock();
    request->node = getNode();
    request->time = time;
    request->view = view;
    request->x = position ? position->getValueAtTime(time, 0, view) : 0.;
    request->y = position ? position->getValueAtTime(time, 1, view) : 0.;
    request->accumulate = accumulate ? accumulate->getValueAtTime(time, 0, view) : false;

    return true;
}

bool
DeepSampleNode::readTable(const SampleRequest& request,
                          const AbortableRenderInfoPtr& abortInfo,
                          std::string* text)
{
    const EffectInstancePtr input = getInput(0);

    if (!input) {
        *text = tr("No Source is connected.").toStdString();

        return true;
    }
    const EffectInstancePtr effect = input->getNearestNonDisabled(request.time);
    const NodePtr effectNode = effect ? effect->getNode() : NodePtr();
    if (!effectNode || (effectNode->getEffectiveOutputDataKind() != eDataKindDeep)) {
        *text = tr("The Source is not a deep image.").toStdString();

        return true;
    }

    std::set<std::string> selected;
    KnobChannelSetPtr channels = _channels.lock();
    if (channels) {
        std::list<ImageLayerDesc> present;
        getPresentLayers(request.time, request.view, 0, &present);
        const std::vector<ResolvedLayer> resolved = channels->resolve(present);
        for (std::vector<ResolvedLayer>::const_iterator it = resolved.begin(); it != resolved.end(); ++it) {
            const bool colour = it->desc.isColorLayer();
            for (int c = 0; c < it->desc.getNumComponents(); ++c) {
                const bool chosen = (c >= 4) ? !colour : it->isChannelSelected(c);
                if (chosen) {
                    selected.insert(DeepLayers::channelName(it->desc, c));
                }
            }
        }
    }
    if (abortInfo && abortInfo->isAborted()) {
        return false;
    }

    const NodePtr node = getNode();
    if (!node) {
        return false;
    }
    std::vector<std::string> channelNames;
    std::vector<DeepSample> samples;
    const bool found = sampleNodeDeepInputAt(node, 0, request.time, request.view, request.x, request.y, &channelNames, &samples, abortInfo);
    if (abortInfo && abortInfo->isAborted()) {
        return false;
    }
    if (!found) {
        *text = tr("No deep data at this position.").toStdString();

        return true;
    }
    *text = formatSamples(channelNames, samples, selected, request.accumulate);

    return true;
} // DeepSampleNode::readTable

void
DeepSampleNode::buildTable(double time,
                           ViewIdx view)
{
    // Supersedes whatever the worker is still reading.
    _shownSerial = ++_requestSerial;

    SampleRequest request;
    std::string text;
    if (!makeRequest(time, view, &request, &text)) {
        applySamplesText(text);

        return;
    }
    if (readTable(request, AbortableRenderInfoPtr(), &text)) {
        applySamplesText(text);
    }
}

void
DeepSampleNode::requestRefresh()
{
    AppInstancePtr app = getApp();

    if (!app) {
        return;
    }
    requestRefreshAt(app->getTimeLine()->currentFrame());
}

void
DeepSampleNode::requestRefreshAt(double time)
{
    SampleRequest request;
    std::string status;
    const bool readable = makeRequest(time, ViewIdx(0), &request, &status);

    request.serial = ++_requestSerial;
    if (!readable) {
        _sampler->cancel(false);
        onSamplesRead(request.serial, status);

        return;
    }
    _sampler->request(request);
}

void
DeepSampleNode::cancelRefresh()
{
    _sampler->cancel(false);
    _shownSerial = _requestSerial;
}

bool
DeepSampleNode::isRefreshPending() const
{
    return _shownSerial < _requestSerial;
}

void
DeepSampleNode::onSamplesRead(U64 serial,
                              const std::string& text)
{
    if (serial < _shownSerial) {
        return;
    }
    _shownSerial = serial;
    applySamplesText(text);
}

void
DeepSampleNode::applySamplesText(const std::string& text)
{
    KnobStringPtr samples = _samples.lock();

    if (!samples || (samples->getValue() == text)) {
        return;
    }
    PassiveKnobUpdate passive(this, samples);
    samples->setValue(text);
}

void
DeepSampleNode::requestSamplingIfShown(double time)
{
    NodePtr node = getNode();

    if (!node || !node->isActivated() || !node->isSettingsPanelVisible()) {
        return;
    }
    requestRefreshAt(time);
}

void
DeepSampleNode::scheduleSamplingIfShown()
{
    if (_hashRefreshPending.exchange(true)) {
        return;
    }
    QMetaObject::invokeMethod(this, [this]() {
        _hashRefreshPending = false;
        AppInstancePtr app = getApp();
        if (app) {
            requestSamplingIfShown(app->getTimeLine()->currentFrame());
        } }, Qt::QueuedConnection);
}

bool
DeepSampleNode::knobChanged(KnobI* k,
                            ValueChangedReasonEnum reason,
                            ViewSpec view,
                            double time,
                            bool originatedFromMainThread)
{
    const bool tableKnob = (k == _position.lock().get()) || (k == _accumulate.lock().get()) || (k == _channels.lock().get());

    if (!tableKnob) {
        return NativeEffectBase::knobChanged(k, reason, view, time, originatedFromMainThread);
    }
    // A time change re-reads through refreshExtraStateAfterTimeChanged().
    if (originatedFromMainThread && (reason != eValueChangedReasonTimeChanged)) {
        AppInstancePtr app = getApp();
        if (app) {
            requestSamplingIfShown(app->getTimeLine()->currentFrame());
        }
    }

    return true;
}

void
DeepSampleNode::refreshExtraStateAfterTimeChanged(bool isPlayback,
                                                  double time)
{
    NativeEffectBase::refreshExtraStateAfterTimeChanged(isPlayback, time);
    requestSamplingIfShown(time);
}

void
DeepSampleNode::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);
    scheduleSamplingIfShown();
}

void
DeepSampleNode::quitBackgroundWork(bool blocking)
{
    NativeEffectBase::quitBackgroundWork(blocking);
    _sampler->cancel(blocking);
}

NATRON_NAMESPACE_EXIT
