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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetSampleSet_h
#define Engine_Nodes_Network_CurveNet_CurveNetSampleSet_h

#include "Global/Macros.h"

#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

NATRON_NAMESPACE_ENTER

/**
 * @brief How a curve is read between two samples. Positions are in sample indices: sample i
 * sits at index i, the domain is [0, n - 1] for n samples.
 *  - Hold: the value of sample floor(index). The last sample is held only at the domain end.
 *  - Linear: straight line between the two neighbouring samples.
 *  - Cubic: Catmull-Rom through the four samples around the index. Beyond either end of the
 *    domain the missing neighbour is the point reflection of the inner one (2 * p0 - p1), so the
 *    end tangent is the one-sided difference and a two-sample curve is exactly linear. It can
 *    overshoot; it never reads past the domain, whatever the extend mode.
 * Every mode returns the stored sample bit for bit at an integer index.
 **/
enum class CurveNetInterpolation {
    Hold,
    Linear,
    Cubic,
};

/**
 * @brief What a curve returns outside its domain, set separately for the left (before the first
 * sample) and the right (after the last sample). L = n - 1 is the domain length in sample indices.
 *  - Hold: the nearest end sample.
 *  - DefaultValue: the curve's default value.
 *  - Cycle: the curve repeats with period L, read with the curve's own interpolation. The end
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
enum class CurveNetExtend {
    Hold,
    DefaultValue,
    Cycle,
    Mirror,
    Slope,
};

/**
 * @brief Everything one curve is built from. Samples are doubles so a curve that copies a
 * curve reproduces it exactly. The set takes the vector without copying it.
 **/
struct CurveNetDescription {
    std::string name;

    /// Frame of sample 0; any finite value, fractional or negative included.
    double startFrame = 1.;

    /// Samples per second.
    double sampleRate = 24.;

    /// Project frames per second, used only to turn frames into sample indices.
    double fps = 24.;
    CurveNetInterpolation interpolation = CurveNetInterpolation::Linear;
    CurveNetExtend extendLeft = CurveNetExtend::Hold;
    CurveNetExtend extendRight = CurveNetExtend::Hold;
    double defaultValue = 0.;
    /// The curve has no ends of its own: it holds the frames a cook asked for, and where a rule
    /// needs the curve's interval it takes its nominal range, the project range.
    bool unbounded = false;

    /// How many samples of the curve's own rate each sample stands for: above 1 for the strided
    /// cook of a wide view (CurveNetCookSettings::sampleStride). A whole number, at least 1.
    double sampleStride = 1.;

    /// Finite values only; an empty curve is valid.
    std::vector<double> samples;
};

/**
 * @brief An ordered collection of uniquely named sample arrays, each over a frame range at its own
 * sample rate. Build it with addCurve() on a set nobody else sees, then share it as a
 * std::shared_ptr<const CurveNetSampleSet>. Everything readable is const and nothing is computed or
 * cached lazily, so any number of threads may read a shared set at once. There is no limit on
 * curve or sample counts.
 *
 * Frame to index: index = (frame - startFrame) * sampleRate / fps. Equal rate and fps give
 * frame - startFrame exactly, and an index within 1e-9 of an integer snaps to it, so integer
 * frames hit stored samples exactly whenever the rate and fps make them sample positions
 * (48000 at 24 fps puts frame f on sample (f - start) * 2000).
 *
 * Reading never fails and never returns a non-finite number: a NaN or infinite frame, an index
 * that overflows, and an empty curve all return the curve's default value; a Slope extension
 * too large for a double saturates at the largest finite double.
 **/
class CurveNetSampleSet {
public:
    class SampledCurve {
    public:
        const std::string& name() const { return _name; }
        double startFrame() const { return _startFrame; }
        double sampleRate() const { return _sampleRate; }
        double fps() const { return _fps; }
        CurveNetInterpolation interpolation() const { return _interpolation; }
        CurveNetExtend extendLeft() const { return _extendLeft; }
        CurveNetExtend extendRight() const { return _extendRight; }
        double defaultValue() const { return _defaultValue; }
        bool isUnbounded() const { return _unbounded; }
        double sampleStride() const { return _sampleStride; }

        /// The rate the curve's samples were taken from, which a count of samples a user gives
        /// is in: sampleRate() for any curve but a strided one.
        double nativeSampleRate() const { return _sampleRate * _sampleStride; }
        std::size_t sampleCount() const { return _samples.size(); }
        const std::vector<double>& samples() const { return _samples; }

        /// Frame of the last sample; startFrame() when there are fewer than two samples.
        double endFrame() const;

        /// Sample index (possibly fractional or outside the domain) of a finite frame. Non-finite
        /// results are returned as is.
        double indexAtFrame(double frame) const;
        double frameAtIndex(double index) const;

        /// The curve read at any frame, per the interpolation and extend modes.
        double sample(double frame) const;

        /// The same read at a sample index.
        double sampleAtIndex(double index) const;

        /// True when sample() gives the same value at every finite frame. O(log n).
        bool isConstant() const;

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
        friend class CurveNetSampleSet;

        double interpolateInDomain(double index) const;
        double extendedValue(double index, CurveNetExtend mode, bool left) const;

        std::string _name;
        double _startFrame = 1.;
        double _sampleRate = 24.;
        double _fps = 24.;
        CurveNetInterpolation _interpolation = CurveNetInterpolation::Linear;
        CurveNetExtend _extendLeft = CurveNetExtend::Hold;
        CurveNetExtend _extendRight = CurveNetExtend::Hold;
        double _defaultValue = 0.;
        bool _unbounded = false;
        double _sampleStride = 1.;
        std::vector<double> _samples;

        /// Level k holds a (min, max) pair per block of 32^(k+1) samples, the last block possibly
        /// partial; a query only ever reads full blocks.
        std::vector<std::vector<double>> _summaries;
    };

    CurveNetSampleSet() { }

    /// Sets are large: move, never copy.
    CurveNetSampleSet(const CurveNetSampleSet&) = delete;
    CurveNetSampleSet& operator=(const CurveNetSampleSet&) = delete;
    CurveNetSampleSet(CurveNetSampleSet&&) = default;
    CurveNetSampleSet& operator=(CurveNetSampleSet&&) = default;

    /**
     * @brief Appends a curve. Refused, leaving the set unchanged and describing why in *error
     * (may be null), for an empty or already used name, a non-finite start frame, default value
     * or sample, or a rate or fps that is not finite and positive. Not for use once the set is
     * shared.
     **/
    bool addCurve(CurveNetDescription&& description,
                  std::string* error);

    std::size_t curveCount() const { return _curves.size(); }

    /// Curves in the order they were added; index must be below curveCount().
    const SampledCurve& curve(std::size_t index) const { return *_curves[index]; }

    /// The curve of that name, or null.
    const SampledCurve* find(const std::string& name) const;

    /// Reads a named curve; false, leaving *value untouched, when there is none.
    bool sample(const std::string& name,
                double frame,
                double* value) const;

    std::size_t byteSize() const;

private:
    std::vector<std::unique_ptr<SampledCurve>> _curves;
    std::unordered_map<std::string, std::size_t> _indexByName;
};

typedef std::shared_ptr<const CurveNetSampleSet> CurveNetSampleSetConstPtr;

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetSampleSet_h
