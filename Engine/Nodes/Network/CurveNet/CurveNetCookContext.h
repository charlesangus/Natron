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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetCookContext_h
#define Engine_Nodes_Network_CurveNet_CurveNetCookContext_h

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

NATRON_NAMESPACE_ENTER

// A cook polls CurveNetCookContext::isCancelled() at least once per this many samples.
#define kCurveNetCookCancelInterval 1024

/**
 * @brief A closed range of frames a cook is asked for: a curve must hold the values of every frame
 * from startFrame to endFrame. Empty when endFrame is less than startFrame, which asks for nothing.
 *
 * A step above 1 asks for samples at most step frames apart rather than for every frame, as a view
 * too wide to show single frames does: an unbounded curve then holds every so many of its samples,
 * exact at their own frames (CurveNetNode::applyDemand()).
 **/
struct CurveNetDemand {
    double startFrame = 0.;
    double endFrame = -1.;

    /// Frames per sample asked for; 1 asks for every frame.
    double step = 1.;

    static CurveNetDemand frames(double start,
                                 double end)
    {
        CurveNetDemand ret;
        ret.startFrame = start;
        ret.endFrame = end;

        return ret;
    }

    bool isEmpty() const { return !(endFrame >= startFrame); }

    bool isStrided() const { return step > 1.; }

    /// The same frames at another step; a step below 1, or not a number, is taken as 1.
    CurveNetDemand strided(double newStep) const
    {
        CurveNetDemand ret = *this;
        ret.step = (newStep > 1.) ? newStep : 1.;

        return ret;
    }

    /// The smallest range holding both, at the finer of their steps; an empty range adds nothing.
    CurveNetDemand united(const CurveNetDemand& other) const
    {
        if (other.isEmpty()) {
            return *this;
        }
        if (isEmpty()) {
            return other;
        }

        return frames(std::min(startFrame, other.startFrame), std::max(endFrame, other.endFrame)).strided(std::min(step, other.step));
    }

    CurveNetDemand shifted(double offset) const
    {
        return isEmpty() ? *this : frames(startFrame + offset, endFrame + offset).strided(step);
    }

    /// before frames more at the start and after more at the end; negative amounts are taken as 0.
    CurveNetDemand widened(double before,
                           double after) const
    {
        return isEmpty() ? *this : frames(startFrame - std::max(0., before), endFrame + std::max(0., after)).strided(step);
    }

    /**
     * @brief The range grown out to whole blocks of blockFrames frames counted from frame 0, so
     * that a view scrolled by less than a block asks for the same frames and reuses the cook.
     * blockFrames of 0 or less leaves the range as it is.
     **/
    CurveNetDemand roundedToBlocks(double blockFrames) const
    {
        if (isEmpty() || !(blockFrames > 0.)) {
            return *this;
        }

        return frames(std::floor(startFrame / blockFrames) * blockFrames, std::ceil(endFrame / blockFrames) * blockFrames).strided(step);
    }

    bool operator==(const CurveNetDemand& other) const
    {
        return (isEmpty() && other.isEmpty()) || (startFrame == other.startFrame && endFrame == other.endFrame && step == other.step);
    }

    bool operator!=(const CurveNetDemand& other) const { return !(*this == other); }
};

/**
 * @brief What a curve node's Curve page and the project come to, resolved once before the cook
 * by CurveNetNode::resolveCookSettings().
 *
 * Sample 0 sits at startFrame and the samples are fps / sampleRate frames apart. When the range is
 * no whole number of samples long there is one more sample, after endFrame by less than one
 * sample: sampleCount = ceil((endFrame - startFrame) * sampleRate / fps) + 1. Every frame of the
 * range is thus inside the curve's domain, and the extend modes only show outside the range.
 * Frames 1 to 10 at 10 samples per second and 24 fps are 5 samples, the last at frame 10.6.
 **/
struct CurveNetCookSettings {
    double startFrame = 1.;
    double endFrame = 1.;

    /// Samples per second.
    double sampleRate = 24.;

    /// How many samples of the node's own rate each sample stands for, 1 but for a strided
    /// demand (CurveNetDemand::step): the samples are those of sampleRate * sampleStride, every
    /// sampleStride-th of them kept.
    double sampleStride = 1.;

    /// Project frames per second.
    double fps = 24.;

    /// At least 1.
    std::size_t sampleCount = 1;
    CurveNetInterpolation interpolation = CurveNetInterpolation::Linear;
    CurveNetExtend extendLeft = CurveNetExtend::Hold;
    CurveNetExtend extendRight = CurveNetExtend::Hold;
    double defaultValue = 0.;

    /// For an operator's Curve page: true keeps each input curve's own setting, false sets the
    /// one above. The settings of nodes that make their curves (describeCurve()) ignore them.
    bool interpolationFromInput = true;
    bool extendLeftFromInput = true;
    bool extendRightFromInput = true;
    bool defaultValueFromInput = true;

    /// The curves the node makes have no ends of their own (CurveNetDescription::unbounded): the
    /// range above is the nominal one, the project range, until the scheduler narrows or widens it
    /// to the frames asked of the node (CurveNetNode::applyDemand()).
    bool unbounded = false;

    /// The node makes its curves over a range of its own that no demand changes: a generator
    /// whose range is not Unbounded.
    bool ownRange = false;

    /// The project frame range, where a curve with no ends is taken to start and end when a rule
    /// needs its interval.
    double projectStartFrame = 1.;
    double projectEndFrame = 1.;
};

/**
 * @brief Everything CurveNetNode::cook() is given. Immutable apart from the cancel flag, which the
 * owner of the cook sets, so the threads of a parallel cook may share it.
 *
 * Inputs are indexed by input number, with a null set for an unconnected input; an index past the
 * last input is null too. Each is the upstream node's own set at its own range and rate, not
 * resampled, and the curves of one set may differ in range and rate as well. The node's range
 * and rate never come from an input. A node reads an input curve at its own sample frames,
 * input.sample(context.sampleFrame(i)), which interpolates between the input's samples and applies
 * the input curve's extend modes outside its range.
 **/
class CurveNetCookContext {
public:
    /**
     * @brief cancelled is polled, null meaning never cancelled. progress receives fractions from 0
     * to 1 on whichever thread the cook reports from, and may be empty. warning receives the
     * messages of a cook that succeeds with something the user should know, such as a value
     * clamped into range; it may be empty, and may be called from any of the cook's threads at
     * once.
     **/
    explicit CurveNetCookContext(const CurveNetCookSettings& settings,
                                 std::vector<CurveNetSampleSetConstPtr> inputs = std::vector<CurveNetSampleSetConstPtr>(),
                                 std::shared_ptr<const std::atomic<bool>> cancelled = nullptr,
                                 std::function<void(double)> progress = nullptr,
                                 std::function<void(const std::string&)> warning = nullptr)
        : _settings(settings)
        , _inputs(std::move(inputs))
        , _cancelled(std::move(cancelled))
        , _progress(std::move(progress))
        , _warning(std::move(warning))
    {
    }

    const CurveNetCookSettings& settings() const { return _settings; }
    double startFrame() const { return _settings.startFrame; }
    double endFrame() const { return _settings.endFrame; }
    double sampleRate() const { return _settings.sampleRate; }
    double fps() const { return _settings.fps; }
    std::size_t sampleCount() const { return _settings.sampleCount; }

    /// The frame of a sample, the same as SampledCurve::frameAtIndex() of the curve it goes in.
    double sampleFrame(std::size_t index) const
    {
        if (_settings.sampleRate == _settings.fps) {
            return _settings.startFrame + (double)index;
        }

        return _settings.startFrame + (double)index * _settings.fps / _settings.sampleRate;
    }

    /// The same inputs, cancel flag and warnings over other settings, reporting no progress.
    CurveNetCookContext withSettings(const CurveNetCookSettings& settings) const
    {
        return CurveNetCookContext(settings, _inputs, _cancelled, nullptr, _warning);
    }

    std::size_t inputCount() const { return _inputs.size(); }

    CurveNetSampleSetConstPtr input(std::size_t index) const
    {
        return (index < _inputs.size()) ? _inputs[index] : CurveNetSampleSetConstPtr();
    }

    /// A curve over the context's range with the Curve page's settings; only samples is left
    /// to fill, with sampleCount() values.
    CurveNetDescription describeCurve(const std::string& name) const
    {
        CurveNetDescription description;
        description.name = name;
        description.startFrame = _settings.startFrame;
        description.sampleRate = _settings.sampleRate;
        description.fps = _settings.fps;
        description.interpolation = _settings.interpolation;
        description.extendLeft = _settings.extendLeft;
        description.extendRight = _settings.extendRight;
        description.defaultValue = _settings.defaultValue;
        description.unbounded = _settings.unbounded;
        description.sampleStride = _settings.sampleStride;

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

    /// Reports a warning about the cook; a cook that fails reports through its error instead.
    void addWarning(const std::string& text) const
    {
        if (_warning) {
            _warning(text);
        }
    }

private:
    CurveNetCookSettings _settings;
    std::vector<CurveNetSampleSetConstPtr> _inputs;
    std::shared_ptr<const std::atomic<bool>> _cancelled;
    std::function<void(double)> _progress;
    std::function<void(const std::string&)> _warning;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetCookContext_h
