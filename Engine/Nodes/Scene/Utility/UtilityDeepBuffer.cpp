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

#include "UtilityDeepBuffer.h"

#include <algorithm>

#include <pxr/base/gf/vec3i.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/imaging/hd/types.h>

#include "Engine/Nodes/Scene/AovLayers.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
// The channels of an AOV's layer, named "<layer>.<channel>".
std::vector<std::string>
channelNamesOf(const std::string& aovName,
               std::size_t components)
{
    std::string warning;
    const ImageLayerDesc desc = AovLayers::layer(kRenderDelegateUtilityId, aovName, std::string(), std::string(), static_cast<int>(components), &warning);
    const std::vector<std::string>& channels = desc.getChannels();
    std::vector<std::string> names;

    for (std::size_t c = 0; c < components; ++c) {
        names.push_back(desc.getLayerID() + "." + ((c < channels.size()) ? channels[c] : std::to_string(c)));
    }

    return names;
}

// The depths every sample has before its alpha, colour and AOVs.
const std::size_t kDepthChannels = 2;
// Below this, what the samples in front leave uncovered shows nothing of the samples behind them.
const float kMinUncovered = 1e-6f;
} // anon namespace

std::vector<UtilityDeepAovChannels>
utilityDeepAovChannels(const WavefrontAovs& aovs,
                       const std::string& primvarName)
{
    std::vector<UtilityDeepAovChannels> out;
    const std::uint32_t deepAovs = wavefrontDeepAovs(aovs);
    const std::uint32_t closest = wavefrontDeepClosestAovs(aovs);

    for (std::uint32_t index = 0; index < 32 && index < kUtilityAovCount; ++index) {
        if (!((deepAovs >> index) & 1u)) {
            continue;
        }
        const UtilityAov aov = static_cast<UtilityAov>(index);
        UtilityDeepAovChannels channels;
        const std::string name = (aov == UtilityAov::Primvar && !primvarName.empty()) ? primvarName : utilityAovInfo(aov).name;

        channels.names = channelNamesOf(name, kernelDataAovComponents(index));
        channels.firstFloat = kernelDataAovStart(deepAovs, index);
        if (index == kKernelAovPrimId || index == kKernelAovInstanceId) {
            channels.kind = UtilityDeepAovChannels::eId;
        } else if ((kKernelLightingAovs >> index) & 1u) {
            channels.kind = UtilityDeepAovChannels::eColour;
        } else {
            channels.kind = ((closest >> index) & 1u) ? UtilityDeepAovChannels::eClosest : UtilityDeepAovChannels::eMean;
        }
        out.push_back(std::move(channels));
    }

    const std::size_t dataFloats = kernelDataAovFloats(deepAovs);

    for (std::size_t group = 0; group < wavefrontLightGroupCount(aovs); ++group) {
        UtilityDeepAovChannels channels;

        channels.names = channelNamesOf("lightgroup:" + aovs.lightGroups[group].GetString(), 3);
        channels.firstFloat = dataFloats + 3 * group;
        channels.kind = UtilityDeepAovChannels::eColour;
        out.push_back(std::move(channels));
    }

    return out;
}

void
utilityDeepBindingSettings(const HdAovSettingsMap& aovSettings,
                           UtilityDeepSettings* settings)
{
    settings->opacityOnly = false;
    settings->flatUnread = false;

    const HdAovSettingsMap::const_iterator content = aovSettings.find(TfToken(kHydraDeepAovSettingContent));

    if (content != aovSettings.end()) {
        const VtValue& value = content->second;

        settings->opacityOnly = (value.IsHolding<std::string>() && value.UncheckedGet<std::string>() == kHydraDeepAovContentOpacity)
            || (value.IsHolding<TfToken>() && value.UncheckedGet<TfToken>() == TfToken(kHydraDeepAovContentOpacity));
    }

    const HdAovSettingsMap::const_iterator flatUnread = aovSettings.find(TfToken(kHydraDeepAovSettingFlatUnread));

    if (flatUnread != aovSettings.end() && flatUnread->second.IsHolding<bool>()) {
        settings->flatUnread = flatUnread->second.UncheckedGet<bool>();
    }
}

UtilityDeepBuffer::UtilityDeepBuffer(const SdfPath& id)
    : HdRenderBuffer(id)
{
}

UtilityDeepBuffer::~UtilityDeepBuffer()
{
}

void
UtilityDeepBuffer::Sync(HdSceneDelegate* sceneDelegate,
                        HdRenderParam* renderParam,
                        HdDirtyBits* dirtyBits)
{
    if (*dirtyBits & DirtyDescription) {
        static_cast<UtilityRenderParam*>(renderParam)->cancelFrameAndWait();
    }
    HdRenderBuffer::Sync(sceneDelegate, renderParam, dirtyBits);
}

void
UtilityDeepBuffer::Finalize(HdRenderParam* renderParam)
{
    static_cast<UtilityRenderParam*>(renderParam)->cancelFrameAndWait();
    HdRenderBuffer::Finalize(renderParam);
}

void
UtilityDeepBuffer::_Deallocate()
{
    const std::lock_guard<std::mutex> l(_mutex);

    _width = 0;
    _height = 0;
    _format = HdFormatInvalid;
    _converged = false;
    _ready = false;
    _resolveCancelled = false;
    _resolved.reset();
    _bins = WavefrontDeepBins();
    std::vector<float>().swap(_storage);
}

bool
UtilityDeepBuffer::Allocate(const GfVec3i& dimensions,
                            HdFormat format,
                            bool /*multiSampled*/)
{
    if (dimensions[0] < 0 || dimensions[1] < 0 || dimensions[2] != 1) {
        TF_WARN("A render buffer must be a 2D image, not %dx%dx%d", dimensions[0], dimensions[1], dimensions[2]);

        return false;
    }

    const std::lock_guard<std::mutex> l(_mutex);

    _width = static_cast<unsigned int>(dimensions[0]);
    _height = static_cast<unsigned int>(dimensions[1]);
    _format = format;
    _converged = false;
    _ready = false;
    _resolveCancelled = false;
    _resolved.reset();
    _bins = WavefrontDeepBins();
    std::vector<float>().swap(_storage);

    return true;
}

unsigned int
UtilityDeepBuffer::GetWidth() const
{
    const std::lock_guard<std::mutex> l(_mutex);

    return _width;
}

unsigned int
UtilityDeepBuffer::GetHeight() const
{
    const std::lock_guard<std::mutex> l(_mutex);

    return _height;
}

unsigned int
UtilityDeepBuffer::GetDepth() const
{
    return 1;
}

HdFormat
UtilityDeepBuffer::GetFormat() const
{
    const std::lock_guard<std::mutex> l(_mutex);

    return _format;
}

bool
UtilityDeepBuffer::IsMultiSampled() const
{
    return false;
}

void*
UtilityDeepBuffer::Map()
{
    return nullptr;
}

void
UtilityDeepBuffer::Unmap()
{
}

bool
UtilityDeepBuffer::IsMapped() const
{
    return false;
}

void
UtilityDeepBuffer::Resolve()
{
}

bool
UtilityDeepBuffer::IsConverged() const
{
    const std::lock_guard<std::mutex> l(_mutex);

    return _converged;
}

VtValue
UtilityDeepBuffer::GetResource(bool /*multiSampled*/) const
{
    const std::lock_guard<std::mutex> l(_mutex);

    if (!_resolved) {
        return VtValue(describeStateLocked());
    }

    return VtValue(*_resolved);
}

void
UtilityDeepBuffer::setConverged(bool converged)
{
    const std::lock_guard<std::mutex> l(_mutex);

    _converged = converged;
}

void
UtilityDeepBuffer::clear()
{
    const std::lock_guard<std::mutex> l(_mutex);

    _ready = false;
    _resolveCancelled = false;
    _converged = false;
    _resolved.reset();
}

const WavefrontDeepBins*
UtilityDeepBuffer::beginFrame(const WavefrontAovs& aovs,
                              const std::string& primvarName,
                              const UtilityDeepSettings& settings)
{
    const std::lock_guard<std::mutex> l(_mutex);

    _ready = false;
    _resolveCancelled = false;
    _resolved.reset();
    _settings = settings;
    _aovChannels = utilityDeepAovChannels(aovs, primvarName);
    _bins = WavefrontDeepBins();
    std::vector<float>().swap(_storage);
    if (_width == 0 || _height == 0) {
        return nullptr;
    }
    _bins.width = _width;
    _bins.height = _height;
    _bins.slotCount = std::max<std::uint32_t>(1, settings.workingSamples);
    _bins.aovFloats = wavefrontDeepAovFloats(aovs);
    _bins.mergeDistance = settings.compaction.mergeDistance;
    _bins.colorFloats = settings.opacityOnly ? 0u : kKernelDeepColorFloats;
    _bins.spanFloats = settings.volumes ? kKernelDeepSpanFloats : 0u;
    _storage.assign(std::size_t(_width) * _height * _bins.pixelFloats(), 0.f);
    _bins.data = _storage.data();

    return &_bins;
}

void
UtilityDeepBuffer::restartFrame()
{
    const std::lock_guard<std::mutex> l(_mutex);

    _ready = false;
    _resolveCancelled = false;
    _resolved.reset();
    std::fill(_storage.begin(), _storage.end(), 0.f);
}

void
UtilityDeepBuffer::frameDrawn(const std::atomic<bool>* cancel)
{
    const std::lock_guard<std::mutex> l(_mutex);

    _ready = !_storage.empty();
    _resolved.reset();
    _resolveCancelled = !resolveLocked(cancel);
}

std::string
UtilityDeepBuffer::describeState() const
{
    const std::lock_guard<std::mutex> l(_mutex);

    return describeStateLocked();
}

std::string
UtilityDeepBuffer::describeStateLocked() const
{
    if (_resolved) {
        return std::string();
    }
    const std::string size = std::to_string(_width) + "x" + std::to_string(_height);
    if (!_bins.data) {
        return "the deep buffer (" + size + ") was never given a frame to draw into";
    }
    if (!_ready) {
        return "the deep buffer (" + size + ") was never marked drawn, or was cleared or restarted after the draw";
    }
    if (_resolveCancelled) {
        return "the deep frame (" + size + ") was cancelled while its samples were built";
    }

    return "the deep buffer (" + size + ") was drawn but resolved to no samples";
}

std::size_t
UtilityDeepBuffer::binFloatsPerPixel() const
{
    const std::lock_guard<std::mutex> l(_mutex);

    return _bins.data ? _bins.pixelFloats() : 0;
}

bool
UtilityDeepBuffer::resolveLocked(const std::atomic<bool>* cancel)
{
    const std::uint32_t kRowsPerCancelCheck = 16;

    if (!_ready || !_bins.data) {
        return true;
    }

    const std::size_t colourChannels = _settings.opacityOnly ? 0 : 3;
    std::vector<std::string> names = HydraDeepBuffer::opacityChannelNames();

    if (!_settings.opacityOnly) {
        names.insert(names.end(), { "R", "G", "B" });
    }
    for (const UtilityDeepAovChannels& aov : _aovChannels) {
        names.insert(names.end(), aov.names.begin(), aov.names.end());
    }

    const std::size_t numChannels = names.size() - kDepthChannels;
    // The compaction's channels, alpha first, as the samples' channels after the two depths.
    std::unique_ptr<bool[]> isId(new bool[numChannels]);

    for (std::size_t c = 0; c < numChannels; ++c) {
        isId[c] = DeepCompaction::isIdChannelName(names[kDepthChannels + c]);
    }

    const std::size_t slots = _bins.slotCount;
    std::vector<float> z(slots), zback(slots);
    std::vector<std::vector<float>> scratch(numChannels, std::vector<float>(slots));
    std::vector<float*> pointers(numChannels);

    for (std::size_t c = 0; c < numChannels; ++c) {
        pointers[c] = scratch[c].data();
    }

    std::shared_ptr<HydraDeepBuffer> out(new HydraDeepBuffer);
    std::shared_ptr<HydraDeepSamples> samples(new HydraDeepSamples);

    out->width = _width;
    out->height = _height;
    out->channelNames = names;
    samples->sampleCounts.assign(std::size_t(_width) * _height, 0);
    samples->offsets.assign(std::size_t(_width) * _height, 0);
    samples->channels.assign(names.size(), std::vector<float>());

    const bool compact = !_settings.compaction.isNoOp();
    std::uint64_t total = 0;

    for (std::uint32_t y = 0; y < _height; ++y) {
        if (cancel && ((y % kRowsPerCancelCheck) == 0) && cancel->load()) {
            return false;
        }
        for (std::uint32_t x = 0; x < _width; ++x) {
            const std::size_t pixelIndex = std::size_t(y) * _width + x;
            const float* pixel = _bins.pixel(x, y);
            const float pixelWeight = pixel[kKernelDeepPixelWeight];
            const std::uint32_t used = std::min<std::uint32_t>(static_cast<std::uint32_t>(pixel[kKernelDeepBinsUsed]), _bins.slotCount);
            int count = 0;

            samples->offsets[pixelIndex] = total;
            if (pixelWeight <= 0.f) {
                continue;
            }

            // The bins hold shares of the pixel, which add; a sample holds its share over what the samples in front
            // leave uncovered, so that compositing them front to back adds the shares up again.
            float uncovered = 1.f;

            for (std::uint32_t i = 0; i < used; ++i) {
                const float* bin = _bins.bin(x, y, i);
                const float weight = bin[kKernelDeepWeightSum];

                if (weight <= 0.f) {
                    continue;
                }

                const float* aovData = bin + _bins.baseFloats();
                const float share = bin[kKernelDeepAlpha] / pixelWeight;
                const float toSample = (uncovered > kMinUncovered) ? 1.f / (pixelWeight * uncovered) : 0.f;
                const float alpha = std::min(1.f, bin[kKernelDeepAlpha] * toSample);
                const std::size_t k = static_cast<std::size_t>(count);

                uncovered = std::max(0.f, uncovered - share);
                z[k] = bin[kKernelDeepZSum] / weight;
                zback[k] = z[k];
                if (_bins.spanFloats != 0 && bin[_bins.spanFloat() + 1] > bin[_bins.spanFloat()]) {
                    z[k] = std::min(z[k], bin[_bins.spanFloat()]);
                    zback[k] = std::max(zback[k], bin[_bins.spanFloat() + 1]);
                }
                scratch[0][k] = alpha;
                for (std::size_t c = 0; c < colourChannels; ++c) {
                    scratch[1 + c][k] = bin[kKernelDeepColor + c] * toSample;
                }

                std::size_t channel = 1 + colourChannels;

                for (const UtilityDeepAovChannels& aov : _aovChannels) {
                    for (std::size_t c = 0; c < aov.names.size(); ++c, ++channel) {
                        const float raw = aovData[aov.firstFloat + c];
                        float value = 0.f;

                        switch (aov.kind) {
                        case UtilityDeepAovChannels::eMean:
                            value = raw * toSample;
                            break;
                        case UtilityDeepAovChannels::eClosest:
                            value = raw * alpha;
                            break;
                        case UtilityDeepAovChannels::eColour:
                            value = raw * toSample;
                            break;
                        case UtilityDeepAovChannels::eId:
                            // Kept as the bins' int32 bits: a float value would name a neighbouring index past 2^24.
                            value = raw;
                            break;
                        }
                        scratch[channel][k] = value;
                    }
                }
                ++count;
            }
            if (compact && count > 0) {
                MutableDeepPixelView view;

                view.z = z.data();
                view.zback = zback.data();
                view.channels = pointers.data();
                view.numChannels = static_cast<int>(numChannels);
                view.alphaChannelIndex = 0;
                view.numSamples = count;
                count = DeepCompaction::compactSamples(_settings.compaction, view, isId.get());
            }
            samples->sampleCounts[pixelIndex] = static_cast<std::uint32_t>(count);
            samples->channels[0].insert(samples->channels[0].end(), z.begin(), z.begin() + count);
            samples->channels[1].insert(samples->channels[1].end(), zback.begin(), zback.begin() + count);
            for (std::size_t c = 0; c < numChannels; ++c) {
                samples->channels[kDepthChannels + c].insert(samples->channels[kDepthChannels + c].end(), scratch[c].begin(), scratch[c].begin() + count);
            }
            total += static_cast<std::uint64_t>(count);
        }
    }
    out->samples = samples;
    _resolved = out;

    return true;
}

NATRON_NAMESPACE_EXIT
