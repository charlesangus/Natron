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

#include "CurveNetSampleSet.h"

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
CurveNetSampleSet::SampledCurve::endFrame() const
{
    if (_samples.size() < 2) {
        return _startFrame;
    }

    return frameAtIndex(static_cast<double>(_samples.size() - 1));
}

double
CurveNetSampleSet::SampledCurve::indexAtFrame(double frame) const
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
CurveNetSampleSet::SampledCurve::frameAtIndex(double index) const
{
    if (_sampleRate == _fps) {
        return _startFrame + index;
    }

    return _startFrame + index * _fps / _sampleRate;
}

double
CurveNetSampleSet::SampledCurve::sample(double frame) const
{
    if (!std::isfinite(frame)) {
        return _defaultValue;
    }

    return sampleAtIndex(indexAtFrame(frame));
}

double
CurveNetSampleSet::SampledCurve::interpolateInDomain(double index) const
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
    case CurveNetInterpolation::Hold:
        return p0;
    case CurveNetInterpolation::Linear:
        return p0 + (_samples[i + 1] - p0) * t;
    case CurveNetInterpolation::Cubic: {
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
CurveNetSampleSet::SampledCurve::extendedValue(double index,
                                               CurveNetExtend mode,
                                               bool left) const
{
    const std::size_t count = _samples.size();
    const double domain = static_cast<double>(count - 1);
    switch (mode) {
    case CurveNetExtend::Hold:
        return left ? _samples.front() : _samples.back();
    case CurveNetExtend::DefaultValue:
        return _defaultValue;
    case CurveNetExtend::Slope: {
        if (count < 2) {
            return _samples.front();
        }
        if (left) {
            return saturate(_samples[0] + (_samples[1] - _samples[0]) * index);
        }

        return saturate(_samples[count - 1] + (_samples[count - 1] - _samples[count - 2]) * (index - domain));
    }
    case CurveNetExtend::Cycle: {
        if (count < 2) {
            return _samples.front();
        }
        double wrapped = std::fmod(index, domain);
        if (wrapped < 0.) {
            wrapped += domain;
        }

        return interpolateInDomain(std::min(std::max(wrapped, 0.), domain));
    }
    case CurveNetExtend::Mirror: {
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
CurveNetSampleSet::SampledCurve::sampleAtIndex(double index) const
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
CurveNetSampleSet::SampledCurve::isConstant() const
{
    if (_samples.empty()) {
        return true;
    }
    double lo = 0.;
    double hi = 0.;
    if (!minMax(0, _samples.size(), &lo, &hi) || (lo != hi)) {
        return false;
    }
    // Equal samples interpolate, slope, cycle and mirror to themselves; only the default value
    // can differ, outside the samples.
    const bool usesDefault = (_extendLeft == CurveNetExtend::DefaultValue) || (_extendRight == CurveNetExtend::DefaultValue);

    return !usesDefault || (_defaultValue == lo);
}

bool
CurveNetSampleSet::SampledCurve::minMax(std::size_t first,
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
CurveNetSampleSet::SampledCurve::byteSize() const
{
    std::size_t bytes = sizeof(*this) + _name.capacity() + _samples.capacity() * sizeof(double) + _summaries.capacity() * sizeof(std::vector<double>);
    for (std::size_t i = 0; i < _summaries.size(); ++i) {
        bytes += _summaries[i].capacity() * sizeof(double);
    }

    return bytes;
}

bool
CurveNetSampleSet::addCurve(CurveNetDescription&& description,
                            std::string* error)
{
    std::string problem;
    if (description.name.empty()) {
        problem = "a curve needs a name";
    } else if (_indexByName.count(description.name) != 0) {
        problem = "duplicate curve name '" + description.name + "'";
    } else if (!std::isfinite(description.startFrame)) {
        problem = "curve '" + description.name + "' has a non-finite start frame";
    } else if (!std::isfinite(description.sampleRate) || description.sampleRate <= 0.) {
        problem = "curve '" + description.name + "' needs a finite sample rate above zero";
    } else if (!std::isfinite(description.fps) || description.fps <= 0.) {
        problem = "curve '" + description.name + "' needs a finite frame rate above zero";
    } else if (!std::isfinite(description.defaultValue)) {
        problem = "curve '" + description.name + "' has a non-finite default value";
    } else if (!std::isfinite(description.sampleStride) || (description.sampleStride < 1.) || (description.sampleStride != std::floor(description.sampleStride))) {
        problem = "curve '" + description.name + "' needs a whole sample stride of at least 1";
    } else {
        for (std::size_t i = 0; i < description.samples.size(); ++i) {
            if (!std::isfinite(description.samples[i])) {
                problem = "curve '" + description.name + "' has a non-finite sample at index " + std::to_string(i);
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

    std::unique_ptr<SampledCurve> curve(new SampledCurve);
    curve->_name = std::move(description.name);
    curve->_startFrame = description.startFrame;
    curve->_sampleRate = description.sampleRate;
    curve->_fps = description.fps;
    curve->_interpolation = description.interpolation;
    curve->_extendLeft = description.extendLeft;
    curve->_extendRight = description.extendRight;
    curve->_defaultValue = description.defaultValue;
    curve->_unbounded = description.unbounded;
    curve->_sampleStride = description.sampleStride;
    curve->_samples = std::move(description.samples);

    const std::vector<double>& samples = curve->_samples;
    if (samples.size() >= kSummaryFanout) {
        std::vector<double> level;
        level.reserve(2 * (samples.size() / kSummaryFanout + 1));
        for (std::size_t begin = 0; begin < samples.size(); begin += kSummaryFanout) {
            const std::size_t end = std::min(begin + kSummaryFanout, samples.size());
            level.push_back(*std::min_element(samples.begin() + begin, samples.begin() + end));
            level.push_back(*std::max_element(samples.begin() + begin, samples.begin() + end));
        }
        curve->_summaries.push_back(std::move(level));
    }
    while (!curve->_summaries.empty() && curve->_summaries.back().size() / 2 >= kSummaryFanout) {
        const std::vector<double>& below = curve->_summaries.back();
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
        curve->_summaries.push_back(std::move(level));
    }

    _indexByName.emplace(curve->_name, _curves.size());
    _curves.push_back(std::move(curve));

    return true;
}

const CurveNetSampleSet::SampledCurve*
CurveNetSampleSet::find(const std::string& name) const
{
    const std::unordered_map<std::string, std::size_t>::const_iterator it = _indexByName.find(name);

    return (it == _indexByName.end()) ? nullptr : _curves[it->second].get();
}

bool
CurveNetSampleSet::sample(const std::string& name,
                          double frame,
                          double* value) const
{
    const SampledCurve* curve = find(name);
    if (!curve) {
        return false;
    }
    *value = curve->sample(frame);

    return true;
}

std::size_t
CurveNetSampleSet::byteSize() const
{
    std::size_t bytes = sizeof(*this) + _curves.capacity() * sizeof(std::unique_ptr<SampledCurve>) + _indexByName.size() * (sizeof(std::string) + sizeof(std::size_t) + 2 * sizeof(void*));
    for (std::size_t i = 0; i < _curves.size(); ++i) {
        bytes += _curves[i]->byteSize();
    }

    return bytes;
}

NATRON_NAMESPACE_EXIT
