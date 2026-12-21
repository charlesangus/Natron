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

#ifndef Engine_Nodes_Network_Channel_ChannelCookContext_h
#define Engine_Nodes_Network_Channel_ChannelCookContext_h

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Nodes/Network/Channel/ChannelSampleSet.h"

NATRON_NAMESPACE_ENTER

// A cook polls ChannelCookContext::isCancelled() at least once per this many samples.
#define kChannelCookCancelInterval 1024

/**
 * @brief What a channel node's Channel page and the project come to, resolved once before the cook
 * by ChannelNode::resolveCookSettings().
 *
 * Sample 0 sits at startFrame and the samples are fps / sampleRate frames apart. When the range is
 * no whole number of samples long there is one more sample, after endFrame by less than one
 * sample: sampleCount = ceil((endFrame - startFrame) * sampleRate / fps) + 1. Every frame of the
 * range is thus inside the channel's domain, and the extend modes only show outside the range.
 * Frames 1 to 10 at 10 samples per second and 24 fps are 5 samples, the last at frame 10.6.
 **/
struct ChannelCookSettings {
    double startFrame = 1.;
    double endFrame = 1.;

    /// Samples per second.
    double sampleRate = 24.;

    /// Project frames per second.
    double fps = 24.;

    /// At least 1.
    std::size_t sampleCount = 1;
    ChannelInterpolation interpolation = ChannelInterpolation::Linear;
    ChannelExtend extendLeft = ChannelExtend::Hold;
    ChannelExtend extendRight = ChannelExtend::Hold;
    double defaultValue = 0.;
};

/**
 * @brief Everything ChannelNode::cook() is given. Immutable apart from the cancel flag, which the
 * owner of the cook sets, so the threads of a parallel cook may share it.
 *
 * Inputs are indexed by input number, with a null set for an unconnected input; an index past the
 * last input is null too. Each is the upstream node's own set at its own range and rate, not
 * resampled, and the channels of one set may differ in range and rate as well. The node's range
 * and rate never come from an input. A node reads an input channel at its own sample frames,
 * input.sample(context.sampleFrame(i)), which interpolates between the input's samples and applies
 * the input channel's extend modes outside its range.
 **/
class ChannelCookContext {
public:
    /**
     * @brief cancelled is polled, null meaning never cancelled. progress receives fractions from 0
     * to 1 on whichever thread the cook reports from, and may be empty.
     **/
    explicit ChannelCookContext(const ChannelCookSettings& settings,
                                std::vector<ChannelSampleSetConstPtr> inputs = std::vector<ChannelSampleSetConstPtr>(),
                                std::shared_ptr<const std::atomic<bool>> cancelled = nullptr,
                                std::function<void(double)> progress = nullptr)
        : _settings(settings)
        , _inputs(std::move(inputs))
        , _cancelled(std::move(cancelled))
        , _progress(std::move(progress))
    {
    }

    const ChannelCookSettings& settings() const { return _settings; }
    double startFrame() const { return _settings.startFrame; }
    double endFrame() const { return _settings.endFrame; }
    double sampleRate() const { return _settings.sampleRate; }
    double fps() const { return _settings.fps; }
    std::size_t sampleCount() const { return _settings.sampleCount; }

    /// The frame of a sample, the same as Channel::frameAtIndex() of the channel it goes in.
    double sampleFrame(std::size_t index) const
    {
        if (_settings.sampleRate == _settings.fps) {
            return _settings.startFrame + (double)index;
        }

        return _settings.startFrame + (double)index * _settings.fps / _settings.sampleRate;
    }

    std::size_t inputCount() const { return _inputs.size(); }

    ChannelSampleSetConstPtr input(std::size_t index) const
    {
        return (index < _inputs.size()) ? _inputs[index] : ChannelSampleSetConstPtr();
    }

    /// A channel over the context's range with the Channel page's settings; only samples is left
    /// to fill, with sampleCount() values.
    ChannelDescription describeChannel(const std::string& name) const
    {
        ChannelDescription description;
        description.name = name;
        description.startFrame = _settings.startFrame;
        description.sampleRate = _settings.sampleRate;
        description.fps = _settings.fps;
        description.interpolation = _settings.interpolation;
        description.extendLeft = _settings.extendLeft;
        description.extendRight = _settings.extendRight;
        description.defaultValue = _settings.defaultValue;

        return description;
    }

    bool isCancelled() const
    {
        return _cancelled && _cancelled->load(std::memory_order_relaxed);
    }

    void setProgress(double fraction) const
    {
        if (_progress) {
            _progress(std::clamp(fraction, 0., 1.));
        }
    }

private:
    ChannelCookSettings _settings;
    std::vector<ChannelSampleSetConstPtr> _inputs;
    std::shared_ptr<const std::atomic<bool>> _cancelled;
    std::function<void(double)> _progress;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Channel_ChannelCookContext_h
