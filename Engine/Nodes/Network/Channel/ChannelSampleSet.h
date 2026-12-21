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

#ifndef Engine_Nodes_Network_Channel_ChannelSampleSet_h
#define Engine_Nodes_Network_Channel_ChannelSampleSet_h

#include "Global/Macros.h"

#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

NATRON_NAMESPACE_ENTER

/**
 * @brief How a channel is read between two samples. Positions are in sample indices: sample i
 * sits at index i, the domain is [0, n - 1] for n samples.
 *  - Hold: the value of sample floor(index). The last sample is held only at the domain end.
 *  - Linear: straight line between the two neighbouring samples.
 *  - Cubic: Catmull-Rom through the four samples around the index. Beyond either end of the
 *    domain the missing neighbour is the point reflection of the inner one (2 * p0 - p1), so the
 *    end tangent is the one-sided difference and a two-sample channel is exactly linear. It can
 *    overshoot; it never reads past the domain, whatever the extend mode.
 * Every mode returns the stored sample bit for bit at an integer index.
 **/
enum class ChannelInterpolation {
    Hold,
    Linear,
    Cubic,
};

/**
 * @brief What a channel returns outside its domain, set separately for the left (before the first
 * sample) and the right (after the last sample). L = n - 1 is the domain length in sample indices.
 *  - Hold: the nearest end sample.
 *  - DefaultValue: the channel's default value.
 *  - Cycle: the curve repeats with period L, read with the channel's own interpolation. The end
 *    sample is not repeated: it is returned only at the domain end itself, and one period past
 *    the start (index L + L, or -L) returns the first sample. The index just before the start
 *    reads like the index just before the end.
 *  - Mirror: the curve reflects at both ends with period 2 * L. The end sample is not repeated:
 *    index L + 1 returns what index L - 1 returns.
 *  - Slope: a straight line continuing the one-sided difference of the two end samples, in value
 *    per sample index, whatever the interpolation. A single sample has no slope and holds.
 * With one sample (L = 0) Cycle and Mirror hold it. With none, every mode returns the default
 * value.
 **/
enum class ChannelExtend {
    Hold,
    DefaultValue,
    Cycle,
    Mirror,
    Slope,
};

/**
 * @brief Everything one channel is built from. Samples are doubles so a channel that copies a
 * curve reproduces it exactly. The set takes the vector without copying it.
 **/
struct ChannelDescription {
    std::string name;

    /// Frame of sample 0; any finite value, fractional or negative included.
    double startFrame = 1.;

    /// Samples per second.
    double sampleRate = 24.;

    /// Project frames per second, used only to turn frames into sample indices.
    double fps = 24.;
    ChannelInterpolation interpolation = ChannelInterpolation::Linear;
    ChannelExtend extendLeft = ChannelExtend::Hold;
    ChannelExtend extendRight = ChannelExtend::Hold;
    double defaultValue = 0.;

    /// Finite values only; an empty channel is valid.
    std::vector<double> samples;
};

/**
 * @brief An ordered collection of uniquely named sample arrays, each over a frame range at its own
 * sample rate. Build it with addChannel() on a set nobody else sees, then share it as a
 * std::shared_ptr<const ChannelSampleSet>. Everything readable is const and nothing is computed or
 * cached lazily, so any number of threads may read a shared set at once. There is no limit on
 * channel or sample counts.
 *
 * Frame to index: index = (frame - startFrame) * sampleRate / fps. Equal rate and fps give
 * frame - startFrame exactly, and an index within 1e-9 of an integer snaps to it, so integer
 * frames hit stored samples exactly whenever the rate and fps make them sample positions
 * (48000 at 24 fps puts frame f on sample (f - start) * 2000).
 *
 * Reading never fails and never returns a non-finite number: a NaN or infinite frame, an index
 * that overflows, and an empty channel all return the channel's default value; a Slope extension
 * too large for a double saturates at the largest finite double.
 **/
class ChannelSampleSet {
public:
    class Channel {
    public:
        const std::string& name() const { return _name; }
        double startFrame() const { return _startFrame; }
        double sampleRate() const { return _sampleRate; }
        double fps() const { return _fps; }
        ChannelInterpolation interpolation() const { return _interpolation; }
        ChannelExtend extendLeft() const { return _extendLeft; }
        ChannelExtend extendRight() const { return _extendRight; }
        double defaultValue() const { return _defaultValue; }
        std::size_t sampleCount() const { return _samples.size(); }
        const std::vector<double>& samples() const { return _samples; }

        /// Frame of the last sample; startFrame() when there are fewer than two samples.
        double endFrame() const;

        /// Sample index (possibly fractional or outside the domain) of a finite frame. Non-finite
        /// results are returned as is.
        double indexAtFrame(double frame) const;
        double frameAtIndex(double index) const;

        /// The channel read at any frame, per the interpolation and extend modes.
        double sample(double frame) const;

        /// The same read at a sample index.
        double sampleAtIndex(double index) const;

        /**
         * @brief Minimum and maximum of the stored samples with index in [first, last), clamped to
         * the sample count. False, leaving the outputs untouched, when that range is empty. Costs
         * O(log n) plus a bounded scan, not the range length, so it stays cheap for millions of
         * samples.
         **/
        bool minMax(std::size_t first,
                    std::size_t last,
                    double* minValue,
                    double* maxValue) const;

        /// Heap and inline bytes held, including the min/max summaries.
        std::size_t byteSize() const;

    private:
        friend class ChannelSampleSet;

        double interpolateInDomain(double index) const;
        double extendedValue(double index, ChannelExtend mode, bool left) const;

        std::string _name;
        double _startFrame = 1.;
        double _sampleRate = 24.;
        double _fps = 24.;
        ChannelInterpolation _interpolation = ChannelInterpolation::Linear;
        ChannelExtend _extendLeft = ChannelExtend::Hold;
        ChannelExtend _extendRight = ChannelExtend::Hold;
        double _defaultValue = 0.;
        std::vector<double> _samples;

        /// Level k holds a (min, max) pair per block of 32^(k+1) samples, the last block possibly
        /// partial; a query only ever reads full blocks.
        std::vector<std::vector<double>> _summaries;
    };

    ChannelSampleSet() { }

    /// Sets are large: move, never copy.
    ChannelSampleSet(const ChannelSampleSet&) = delete;
    ChannelSampleSet& operator=(const ChannelSampleSet&) = delete;
    ChannelSampleSet(ChannelSampleSet&&) = default;
    ChannelSampleSet& operator=(ChannelSampleSet&&) = default;

    /**
     * @brief Appends a channel. Refused, leaving the set unchanged and describing why in *error
     * (may be null), for an empty or already used name, a non-finite start frame, default value
     * or sample, or a rate or fps that is not finite and positive. Not for use once the set is
     * shared.
     **/
    bool addChannel(ChannelDescription&& description,
                    std::string* error);

    std::size_t channelCount() const { return _channels.size(); }

    /// Channels in the order they were added; index must be below channelCount().
    const Channel& channel(std::size_t index) const { return *_channels[index]; }

    /// The channel of that name, or null.
    const Channel* find(const std::string& name) const;

    /// Reads a named channel; false, leaving *value untouched, when there is none.
    bool sample(const std::string& name,
                double frame,
                double* value) const;

    std::size_t byteSize() const;

private:
    std::vector<std::unique_ptr<Channel>> _channels;
    std::unordered_map<std::string, std::size_t> _indexByName;
};

typedef std::shared_ptr<const ChannelSampleSet> ChannelSampleSetConstPtr;

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_Channel_ChannelSampleSet_h
