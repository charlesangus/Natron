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

#include "ChannelSampleSet.h"

#include <algorithm>
#include <cmath>
#include <limits>

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const std::size_t kSummaryFanout = 32;

double
saturate(double value)
{
    const double largest = std::numeric_limits<double>::max();
    if (std::isnan(value)) {
        return 0.;
    }

    return std::min(largest, std::max(-largest, value));
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

double
ChannelSampleSet::Channel::endFrame() const
{
    if (_samples.size() < 2) {
        return _startFrame;
    }

    return frameAtIndex(static_cast<double>(_samples.size() - 1));
}

double
ChannelSampleSet::Channel::indexAtFrame(double frame) const
{
    // Multiplying before dividing keeps integer products exact, so the quotient is exact when
    // the true index is an integer; equal rates skip the round trip altogether.
    const double offset = frame - _startFrame;
    const double index = (_sampleRate == _fps) ? offset : offset * _sampleRate / _fps;
    if (!std::isfinite(index)) {
        return index;
    }
    const double nearest = std::nearbyint(index);
    if (std::fabs(index - nearest) <= 1e-9 * std::max(1., std::fabs(nearest))) {
        return nearest;
    }

    return index;
}

double
ChannelSampleSet::Channel::frameAtIndex(double index) const
{
    if (_sampleRate == _fps) {
        return _startFrame + index;
    }

    return _startFrame + index * _fps / _sampleRate;
}

double
ChannelSampleSet::Channel::sample(double frame) const
{
    if (!std::isfinite(frame)) {
        return _defaultValue;
    }

    return sampleAtIndex(indexAtFrame(frame));
}

double
ChannelSampleSet::Channel::interpolateInDomain(double index) const
{
    const std::size_t count = _samples.size();
    const std::size_t last = count - 1;
    if (index >= static_cast<double>(last)) {
        return _samples[last];
    }

    const std::size_t i = static_cast<std::size_t>(index);
    const double t = index - static_cast<double>(i);
    const double p0 = _samples[i];
    if (t == 0.) {
        return p0;
    }

    switch (_interpolation) {
    case ChannelInterpolation::Hold:
        return p0;
    case ChannelInterpolation::Linear:
        return p0 + (_samples[i + 1] - p0) * t;
    case ChannelInterpolation::Cubic: {
        const double p1 = _samples[i + 1];
        const double pBefore = (i > 0) ? _samples[i - 1] : 2. * p0 - p1;
        const double pAfter = (i + 2 < count) ? _samples[i + 2] : 2. * p1 - p0;
        const double t2 = t * t;
        const double t3 = t2 * t;

        return saturate(0.5 * (2. * p0 + (p1 - pBefore) * t + (2. * pBefore - 5. * p0 + 4. * p1 - pAfter) * t2 + (3. * p0 - pBefore - 3. * p1 + pAfter) * t3));
    }
    }

    return p0;
}

double
ChannelSampleSet::Channel::extendedValue(double index,
                                         ChannelExtend mode,
                                         bool left) const
{
    const std::size_t count = _samples.size();
    const double domain = static_cast<double>(count - 1);
    switch (mode) {
    case ChannelExtend::Hold:
        return left ? _samples.front() : _samples.back();
    case ChannelExtend::DefaultValue:
        return _defaultValue;
    case ChannelExtend::Slope: {
        if (count < 2) {
            return _samples.front();
        }
        if (left) {
            return saturate(_samples[0] + (_samples[1] - _samples[0]) * index);
        }

        return saturate(_samples[count - 1] + (_samples[count - 1] - _samples[count - 2]) * (index - domain));
    }
    case ChannelExtend::Cycle: {
        if (count < 2) {
            return _samples.front();
        }
        double wrapped = std::fmod(index, domain);
        if (wrapped < 0.) {
            wrapped += domain;
        }

        return interpolateInDomain(std::min(std::max(wrapped, 0.), domain));
    }
    case ChannelExtend::Mirror: {
        if (count < 2) {
            return _samples.front();
        }
        const double period = 2. * domain;
        double wrapped = std::fmod(index, period);
        if (wrapped < 0.) {
            wrapped += period;
        }
        if (wrapped > domain) {
            wrapped = period - wrapped;
        }

        return interpolateInDomain(std::min(std::max(wrapped, 0.), domain));
    }
    }

    return _defaultValue;
}

double
ChannelSampleSet::Channel::sampleAtIndex(double index) const
{
    const std::size_t count = _samples.size();
    if (count == 0 || !std::isfinite(index)) {
        return _defaultValue;
    }
    if (index < 0.) {
        return extendedValue(index, _extendLeft, true);
    }
    if (index > static_cast<double>(count - 1)) {
        return extendedValue(index, _extendRight, false);
    }

    return interpolateInDomain(index);
}

bool
ChannelSampleSet::Channel::minMax(std::size_t first,
                                  std::size_t last,
                                  double* minValue,
                                  double* maxValue) const
{
    last = std::min(last, _samples.size());
    if (first >= last) {
        return false;
    }

    double lo = std::numeric_limits<double>::infinity();
    double hi = -std::numeric_limits<double>::infinity();
    const std::size_t fanout = kSummaryFanout;

    // Raw samples up to the nearest block boundaries on both sides, then whole blocks one level
    // up, repeated until the aligned middle is empty.
    while (first < last && first % fanout != 0) {
        lo = std::min(lo, _samples[first]);
        hi = std::max(hi, _samples[first]);
        ++first;
    }
    while (first < last && last % fanout != 0) {
        --last;
        lo = std::min(lo, _samples[last]);
        hi = std::max(hi, _samples[last]);
    }
    first /= fanout;
    last /= fanout;
    for (std::size_t level = 0; first < last && level < _summaries.size(); ++level) {
        const std::vector<double>& blocks = _summaries[level];
        while (first < last && first % fanout != 0) {
            lo = std::min(lo, blocks[2 * first]);
            hi = std::max(hi, blocks[2 * first + 1]);
            ++first;
        }
        while (first < last && last % fanout != 0) {
            --last;
            lo = std::min(lo, blocks[2 * last]);
            hi = std::max(hi, blocks[2 * last + 1]);
        }
        first /= fanout;
        last /= fanout;
    }

    *minValue = lo;
    *maxValue = hi;

    return true;
}

std::size_t
ChannelSampleSet::Channel::byteSize() const
{
    std::size_t bytes = sizeof(*this) + _name.capacity() + _samples.capacity() * sizeof(double) + _summaries.capacity() * sizeof(std::vector<double>);
    for (std::size_t i = 0; i < _summaries.size(); ++i) {
        bytes += _summaries[i].capacity() * sizeof(double);
    }

    return bytes;
}

bool
ChannelSampleSet::addChannel(ChannelDescription&& description,
                             std::string* error)
{
    std::string problem;
    if (description.name.empty()) {
        problem = "a channel needs a name";
    } else if (_indexByName.count(description.name) != 0) {
        problem = "duplicate channel name '" + description.name + "'";
    } else if (!std::isfinite(description.startFrame)) {
        problem = "channel '" + description.name + "' has a non-finite start frame";
    } else if (!std::isfinite(description.sampleRate) || description.sampleRate <= 0.) {
        problem = "channel '" + description.name + "' needs a finite sample rate above zero";
    } else if (!std::isfinite(description.fps) || description.fps <= 0.) {
        problem = "channel '" + description.name + "' needs a finite frame rate above zero";
    } else if (!std::isfinite(description.defaultValue)) {
        problem = "channel '" + description.name + "' has a non-finite default value";
    } else {
        for (std::size_t i = 0; i < description.samples.size(); ++i) {
            if (!std::isfinite(description.samples[i])) {
                problem = "channel '" + description.name + "' has a non-finite sample at index " + std::to_string(i);
                break;
            }
        }
    }
    if (!problem.empty()) {
        if (error) {
            *error = problem;
        }

        return false;
    }

    std::unique_ptr<Channel> channel(new Channel);
    channel->_name = std::move(description.name);
    channel->_startFrame = description.startFrame;
    channel->_sampleRate = description.sampleRate;
    channel->_fps = description.fps;
    channel->_interpolation = description.interpolation;
    channel->_extendLeft = description.extendLeft;
    channel->_extendRight = description.extendRight;
    channel->_defaultValue = description.defaultValue;
    channel->_samples = std::move(description.samples);

    const std::vector<double>& samples = channel->_samples;
    if (samples.size() >= kSummaryFanout) {
        std::vector<double> level;
        level.reserve(2 * (samples.size() / kSummaryFanout + 1));
        for (std::size_t begin = 0; begin < samples.size(); begin += kSummaryFanout) {
            const std::size_t end = std::min(begin + kSummaryFanout, samples.size());
            level.push_back(*std::min_element(samples.begin() + begin, samples.begin() + end));
            level.push_back(*std::max_element(samples.begin() + begin, samples.begin() + end));
        }
        channel->_summaries.push_back(std::move(level));
    }
    while (!channel->_summaries.empty() && channel->_summaries.back().size() / 2 >= kSummaryFanout) {
        const std::vector<double>& below = channel->_summaries.back();
        const std::size_t blocks = below.size() / 2;
        std::vector<double> level;
        level.reserve(2 * (blocks / kSummaryFanout + 1));
        for (std::size_t begin = 0; begin < blocks; begin += kSummaryFanout) {
            const std::size_t end = std::min(begin + kSummaryFanout, blocks);
            double lo = below[2 * begin];
            double hi = below[2 * begin + 1];
            for (std::size_t b = begin + 1; b < end; ++b) {
                lo = std::min(lo, below[2 * b]);
                hi = std::max(hi, below[2 * b + 1]);
            }
            level.push_back(lo);
            level.push_back(hi);
        }
        channel->_summaries.push_back(std::move(level));
    }

    _indexByName.emplace(channel->_name, _channels.size());
    _channels.push_back(std::move(channel));

    return true;
}

const ChannelSampleSet::Channel*
ChannelSampleSet::find(const std::string& name) const
{
    const std::unordered_map<std::string, std::size_t>::const_iterator it = _indexByName.find(name);

    return (it == _indexByName.end()) ? nullptr : _channels[it->second].get();
}

bool
ChannelSampleSet::sample(const std::string& name,
                         double frame,
                         double* value) const
{
    const Channel* channel = find(name);
    if (!channel) {
        return false;
    }
    *value = channel->sample(frame);

    return true;
}

std::size_t
ChannelSampleSet::byteSize() const
{
    std::size_t bytes = sizeof(*this) + _channels.capacity() * sizeof(std::unique_ptr<Channel>) + _indexByName.size() * (sizeof(std::string) + sizeof(std::size_t) + 2 * sizeof(void*));
    for (std::size_t i = 0; i < _channels.size(); ++i) {
        bytes += _channels[i]->byteSize();
    }

    return bytes;
}

NATRON_NAMESPACE_EXIT
