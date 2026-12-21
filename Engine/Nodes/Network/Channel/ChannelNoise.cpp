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

#include "ChannelNoise.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include "Engine/Nodes/Network/Channel/ChannelGenerator.h"
#include "Engine/Nodes/Network/Channel/ChannelPortTypes.h"
#include "Engine/Noise.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kNoisePage = "Controls";

const std::uint64_t kGolden = 0x9E3779B97F4A7C15ULL;

NetworkAttribute
integerAttribute(const std::string& name,
                 const std::string& page,
                 int defaultValue,
                 int minimum,
                 int displayMaximum,
                 const std::string& hint)
{
    NetworkAttribute attribute = ChannelGenerator::numberAttribute(name, page, defaultValue, minimum, displayMaximum, hint);

    attribute.knob = NetworkKnobKind::Int;
    attribute.hasMinimum = true;
    attribute.minimum = minimum;

    return attribute;
}

NetworkAttribute
switchAttribute(const std::string& name,
                const std::string& page,
                const std::string& hint)
{
    NetworkAttribute attribute = ChannelGenerator::numberAttribute(name, page, 0., 0., 1., hint);

    attribute.knob = NetworkKnobKind::Bool;
    attribute.hasDisplayMinimum = false;
    attribute.hasDisplayMaximum = false;

    return attribute;
}

NetworkNodeLayout
noiseLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CHANNEL_NOISE;
    layout.label = "Noise";
    layout.description = "Makes channels of noise: smooth gradient or Hermite noise, a sum of harmonics, a random walk or "
                         "white noise. Each channel's noise depends on the seed and its name only, so adding a channel "
                         "leaves the others as they were. A connected input is added to the channels of the same name.";
    layout.grouping = "Channels";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/ChannelNoise.png";
    layout.category = "Generators";
    layout.targets = { kChannelTarget };
    layout.pages = { kNoisePage };
    layout.searchAliases = { "random", "perlin", "brownian", "wiggle", "jitter", "shake" };
    layout.buildEffect = &ChannelNoise::BuildEffect;

    const std::string page = kNoisePage;
    layout.attributes = {
        ChannelGenerator::channelNameAttribute(kChannelNoiseParamChannelName, page, "noise",
                                               "The names of the channels to make: a list separated by spaces, where [1-3] counts and "
                                               "[xyz] lists letters, so t[xyz] makes tx ty tz. Each channel has its own noise."),
        ChannelGenerator::choiceAttribute(kChannelNoiseParamNoiseType, page,
                                          { "sparse", "hermite", "harmonicSummation", "brownian", "random" },
                                          (int)ChannelNoiseType::Sparse,
                                          "Sparse is smooth gradient noise. Hermite is a cubic through a random value and slope at every "
                                          "whole period. Harmonic Summation adds gradient noise at "
                                          "growing frequencies. Brownian is a random walk. Random is a new random value at every "
                                          "sample. Brownian, Integrals, Normalize and a Constraint other than None depend on the "
                                          "range, so changing the range changes the values at the frames it shares; the other "
                                          "types keep them."),
        integerAttribute(kChannelNoiseParamSeed, page, 1, -1000000, 1000,
                         "Another seed gives other noise. A channel's noise depends on the seed and the channel's name only."),
        ChannelGenerator::numberAttribute(kChannelNoiseParamPeriod, page, 1., 0.1, 10.,
                                          "The length of one cell of the noise in seconds, converted to frames with the project's frame "
                                          "rate. For Brownian, the time in which the walk's variance reaches 1. It must be above 0."),
        integerAttribute(kChannelNoiseParamHarmonics, page, 3, 1, 10,
                         "How many layers of Harmonic Summation are added. Used by that type only. It must be at least 1."),
        ChannelGenerator::numberAttribute(kChannelNoiseParamHarmonicSpread, page, 2., 1., 4.,
                                          "How much faster each layer of Harmonic Summation varies than the one before. Used by that "
                                          "type only. It must be above 0."),
        ChannelGenerator::numberAttribute(kChannelNoiseParamRoughness, page, 0.5, 0., 1.,
                                          "How much of the one before each layer of Harmonic Summation keeps. Used by that type only."),
        ChannelGenerator::numberAttribute(kChannelNoiseParamExponent, page, 1., 0.1, 4.,
                                          "Raises the size of the noise to this power, keeping its sign, which makes the peaks sharper "
                                          "above 1 and the noise more even below. It must be above 0."),
        integerAttribute(kChannelNoiseParamIntegrals, page, 0, 0, 3,
                         "How many times the noise is integrated, after the exponent. The result depends on the range."),
        ChannelGenerator::numberAttribute(kChannelNoiseParamAmplitude, page, 1., 0., 10.,
                                          "Multiplies the noise, after Normalize."),
        switchAttribute(kChannelNoiseParamNormalize,
                        page, "Scales each channel so that it spans -1 to 1 before the amplitude is applied. The result depends on the range."),
        ChannelGenerator::choiceAttribute(kChannelNoiseParamConstraint, page,
                                          { "none", "start", "startAndEnd", "mean" },
                                          (int)ChannelNoiseConstraint::None,
                                          "Moves each channel, last of all: Start gives its first sample Start Value, Start And End also "
                                          "gives its last sample End Value, and Mean gives it the mean Mean Value. The result depends on "
                                          "the range."),
        ChannelGenerator::numberAttribute(kChannelNoiseParamStartValue, page, 0., -1., 1.,
                                          "The first sample, when the constraint is Start or Start And End."),
        ChannelGenerator::numberAttribute(kChannelNoiseParamEndValue, page, 0., -1., 1.,
                                          "The last sample, when the constraint is Start And End."),
        ChannelGenerator::numberAttribute(kChannelNoiseParamMeanValue, page, 0., -1., 1.,
                                          "The mean of the samples, when the constraint is Mean."),
        ChannelGenerator::inputAttribute(kChannelNoiseParamIn, page),
    };
    layout.defaultPorts = { kChannelNoiseParamIn };
    layout.outputs = { ChannelGenerator::outputPort("out") };
    ChannelNode::addChannelPage(&layout);

    return layout;
}

struct NoiseSettings {
    ChannelNoiseType type = ChannelNoiseType::Sparse;
    std::int64_t seed = 1;
    std::size_t harmonics = 3;
    std::size_t integrals = 0;
    bool normalize = false;
    ChannelNoiseConstraint constraint = ChannelNoiseConstraint::None;
    double startValue = 0.;
    double endValue = 0.;
    double meanValue = 0.;
    ChannelKnobValues period;
    ChannelKnobValues harmonicSpread;
    ChannelKnobValues roughness;
    ChannelKnobValues exponent;
    ChannelKnobValues amplitude;
};

std::uint64_t
splitmix64(std::uint64_t x)
{
    std::uint64_t z = x + kGolden;

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;

    return z ^ (z >> 31);
}

std::uint64_t
fnv1a64(const std::string& text)
{
    std::uint64_t hash = 0xCBF29CE484222325ULL;

    for (const char c : text) {
        hash ^= (std::uint64_t)(unsigned char)c;
        hash *= 0x100000001B3ULL;
    }

    return hash;
}

double
unitValue(std::uint64_t hash,
          std::int64_t n)
{
    return (double)(splitmix64(hash ^ splitmix64((std::uint64_t)n)) >> 11) * (1. / 4503599627370496.) - 1.;
}

double
hashOffset(std::uint64_t hash)
{
    return (double)(hash & 0xFFFFF) + (double)((hash >> 20) & 0xFFFFF) / 1048576.;
}

double
gradientNoise(double x)
{
    double result = 0.;

    Noise<1, 1, double>(&x, &result);

    return result;
}

double
hermite(std::uint64_t hash,
        double u)
{
    const double cell = std::floor(u);
    const double p = u - cell;
    const std::int64_t j = (std::int64_t)cell;
    const double v0 = unitValue(hash, 2 * j);
    const double m0 = unitValue(hash, 2 * j + 1);
    const double v1 = unitValue(hash, 2 * (j + 1));
    const double m1 = unitValue(hash, 2 * (j + 1) + 1);
    const double p2 = p * p;
    const double p3 = p2 * p;

    return (2. * p3 - 3. * p2 + 1.) * v0 + (p3 - 2. * p2 + p) * m0 + (-2. * p3 + 3. * p2) * v1 + (p3 - p2) * m1;
}

double
harmonicSum(std::uint64_t hash,
            double u,
            std::size_t harmonics,
            double spread,
            double roughness)
{
    const double offset = hashOffset(hash);
    double sum = 0.;
    double frequency = 1.;
    double weight = 1.;

    for (std::size_t i = 0; i < harmonics; ++i) {
        sum += weight * gradientNoise(u * frequency + offset + 1000. * (double)i);
        frequency *= spread;
        weight *= roughness;
    }

    return sum;
}

bool
isValid(const NoiseSettings& s,
        std::string* error)
{
    for (std::size_t i = 0; i < s.period.values.size(); ++i) {
        if (!std::isfinite(s.period.values[i]) || (s.period.values[i] <= 0.)) {
            *error = "The period must be above 0 seconds";

            return false;
        }
    }
    for (std::size_t i = 0; i < s.harmonicSpread.values.size(); ++i) {
        if (!std::isfinite(s.harmonicSpread.values[i]) || (s.harmonicSpread.values[i] <= 0.)) {
            *error = "The harmonic spread must be above 0";

            return false;
        }
    }
    for (std::size_t i = 0; i < s.exponent.values.size(); ++i) {
        if (!std::isfinite(s.exponent.values[i]) || (s.exponent.values[i] <= 0.)) {
            *error = "The exponent must be above 0";

            return false;
        }
    }
    for (std::size_t i = 0; i < s.roughness.values.size(); ++i) {
        if (!std::isfinite(s.roughness.values[i])) {
            *error = "The roughness must be a number";

            return false;
        }
    }

    return true;
}

// False when cancelled.
bool
generate(const NoiseSettings& s,
         const ChannelCookContext& context,
         const std::string& name,
         std::vector<double>* samples)
{
    std::vector<double>& y = *samples;
    const std::size_t count = y.size();
    const std::uint64_t hash = splitmix64(fnv1a64(name) ^ splitmix64((std::uint64_t)s.seed));
    const double offset = hashOffset(hash);
    const double dt = 1. / context.sampleRate();
    const std::size_t interval = (s.type == ChannelNoiseType::HarmonicSummation) ? std::max<std::size_t>(1, kChannelCookCancelInterval / std::max<std::size_t>(1, s.harmonics)) : (std::size_t)kChannelCookCancelInterval;
    double walk = 0.;

    for (std::size_t i = 0; i < count; ++i) {
        if ((i % interval == 0) && context.isCancelled()) {
            return false;
        }
        const double frame = context.sampleFrame(i);
        const double u = frame / context.fps() / s.period[i];
        double value = 0.;
        switch (s.type) {
        case ChannelNoiseType::Sparse:
            value = gradientNoise(u + offset);
            break;
        case ChannelNoiseType::Hermite:
            value = hermite(hash, u);
            break;
        case ChannelNoiseType::HarmonicSummation:
            value = harmonicSum(hash, u, s.harmonics, s.harmonicSpread[i], s.roughness[i]);
            break;
        case ChannelNoiseType::Random:
            value = unitValue(hash, std::llround(frame * context.sampleRate() / context.fps()));
            break;
        case ChannelNoiseType::Brownian:
            if (i > 0) {
                const std::int64_t k = std::llround(frame * context.sampleRate() / context.fps());
                walk += std::sqrt(3.) * unitValue(hash, k) * std::sqrt(dt / s.period[i]);
            }
            value = walk;
            break;
        }
        const double exponent = s.exponent[i];
        if (exponent != 1.) {
            value = std::copysign(std::pow(std::fabs(value), exponent), value);
        }
        y[i] = value;
    }

    for (std::size_t pass = 0; pass < s.integrals; ++pass) {
        double previous = y[0];
        y[0] = 0.;
        for (std::size_t i = 1; i < count; ++i) {
            if ((i % kChannelCookCancelInterval == 0) && context.isCancelled()) {
                return false;
            }
            const double current = y[i];
            y[i] = y[i - 1] + (previous + current) / 2. * dt / s.period[i];
            previous = current;
        }
    }

    if (s.normalize) {
        const double low = *std::min_element(y.begin(), y.end());
        const double high = *std::max_element(y.begin(), y.end());
        for (std::size_t i = 0; i < count; ++i) {
            y[i] = (high > low) ? 2. * (y[i] - low) / (high - low) - 1. : 0.;
        }
    }

    for (std::size_t i = 0; i < count; ++i) {
        y[i] *= s.amplitude[i];
    }

    switch (s.constraint) {
    case ChannelNoiseConstraint::None:
        break;
    case ChannelNoiseConstraint::Start: {
        const double shift = s.startValue - y[0];
        for (std::size_t i = 0; i < count; ++i) {
            y[i] += shift;
        }
        break;
    }
    case ChannelNoiseConstraint::StartAndEnd: {
        const double first = y[0];
        const double last = y[count - 1];
        const double slope = (count > 1) ? (s.endValue - s.startValue) - (last - first) : 0.;
        for (std::size_t i = 0; i < count; ++i) {
            const double along = (count > 1) ? (double)i / (double)(count - 1) : 0.;
            y[i] += (s.startValue - first) + slope * along;
        }
        break;
    }
    case ChannelNoiseConstraint::Mean: {
        double sum = 0.;
        for (std::size_t i = 0; i < count; ++i) {
            sum += y[i];
        }
        const double shift = s.meanValue - sum / (double)count;
        for (std::size_t i = 0; i < count; ++i) {
            y[i] += shift;
        }
        break;
    }
    }

    return true;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
ChannelNoise::BuildEffect(NodePtr node)
{
    return new ChannelNoise(node);
}

ChannelNoise::ChannelNoise(NodePtr node)
    : ChannelNode(node)
{
}

ChannelNoise::~ChannelNoise()
{
}

void
ChannelNoise::initializeKnobs()
{
    ChannelNode::initializeKnobs();
    const char* const wholeCook[] = {
        kChannelNoiseParamChannelName,
        kChannelNoiseParamNoiseType,
        kChannelNoiseParamSeed,
        kChannelNoiseParamHarmonics,
        kChannelNoiseParamIntegrals,
        kChannelNoiseParamNormalize,
        kChannelNoiseParamConstraint,
        kChannelNoiseParamStartValue,
        kChannelNoiseParamEndValue,
        kChannelNoiseParamMeanValue,
    };
    for (const char* attribute : wholeCook) {
        disableAnimation(attribute);
    }
    refreshNoiseEnabled();
}

void
ChannelNoise::onKnobsLoaded()
{
    ChannelNode::onKnobsLoaded();
    refreshNoiseEnabled();
}

bool
ChannelNoise::knobChanged(KnobI* k,
                          ValueChangedReasonEnum reason,
                          ViewSpec view,
                          double time,
                          bool originatedFromMainThread)
{
    const bool handled = ChannelNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (QThread::currentThread() != qApp->thread()) {
        return handled;
    }
    if ((k == getAttributeKnob(kChannelNoiseParamNoiseType).get()) || (k == getAttributeKnob(kChannelNoiseParamIntegrals).get())
        || (k == getAttributeKnob(kChannelNoiseParamConstraint).get())) {
        refreshNoiseEnabled();

        return true;
    }

    return handled;
}

void
ChannelNoise::refreshNoiseEnabled()
{
    double value = 0.;

    if (readValue(kChannelNoiseParamNoiseType, &value, nullptr)) {
        const bool harmonic = (int)value == (int)ChannelNoiseType::HarmonicSummation;
        // Random ignores the period unless integrals divide by it.
        const bool randomWithoutIntegrals = ((int)value == (int)ChannelNoiseType::Random)
            && readValue(kChannelNoiseParamIntegrals, &value, nullptr) && (value < 1.);
        setAttributeEnabled(kChannelNoiseParamHarmonics, harmonic);
        setAttributeEnabled(kChannelNoiseParamHarmonicSpread, harmonic);
        setAttributeEnabled(kChannelNoiseParamRoughness, harmonic);
        setAttributeEnabled(kChannelNoiseParamPeriod, !randomWithoutIntegrals);
    }
    if (readValue(kChannelNoiseParamConstraint, &value, nullptr)) {
        const int constraint = (int)value;
        setAttributeEnabled(kChannelNoiseParamStartValue, (constraint == (int)ChannelNoiseConstraint::Start) || (constraint == (int)ChannelNoiseConstraint::StartAndEnd));
        setAttributeEnabled(kChannelNoiseParamEndValue, constraint == (int)ChannelNoiseConstraint::StartAndEnd);
        setAttributeEnabled(kChannelNoiseParamMeanValue, constraint == (int)ChannelNoiseConstraint::Mean);
    }
}

bool
ChannelNoise::cook(const ChannelCookContext& context,
                   ChannelSampleSet* out,
                   std::string* error)
{
    std::string pattern;
    if (!readText(kChannelNoiseParamChannelName, &pattern, error)) {
        return false;
    }
    std::vector<std::string> names;
    if (!ChannelGenerator::expandNames(pattern, &names, error)) {
        return false;
    }

    NoiseSettings settings;
    double type = 0., seed = 0., harmonics = 0., integrals = 0., normalize = 0., constraint = 0.;
    const std::pair<const char*, double*> wholeCook[] = {
        { kChannelNoiseParamNoiseType, &type },
        { kChannelNoiseParamSeed, &seed },
        { kChannelNoiseParamHarmonics, &harmonics },
        { kChannelNoiseParamIntegrals, &integrals },
        { kChannelNoiseParamNormalize, &normalize },
        { kChannelNoiseParamConstraint, &constraint },
        { kChannelNoiseParamStartValue, &settings.startValue },
        { kChannelNoiseParamEndValue, &settings.endValue },
        { kChannelNoiseParamMeanValue, &settings.meanValue },
    };
    for (const std::pair<const char*, double*>& read : wholeCook) {
        if (!readValue(read.first, read.second, error)) {
            return false;
        }
    }
    if (!std::isfinite(harmonics) || (harmonics < 1.)) {
        *error = "The harmonics must be at least 1";

        return false;
    }
    if (!std::isfinite(integrals) || (integrals < 0.)) {
        *error = "The integrals must be at least 0";

        return false;
    }
    if (!std::isfinite(seed) || !std::isfinite(settings.startValue) || !std::isfinite(settings.endValue) || !std::isfinite(settings.meanValue)) {
        *error = "The seed and the constraint values must be numbers";

        return false;
    }
    settings.type = (ChannelNoiseType)std::clamp((int)type, 0, (int)ChannelNoiseType::Random);
    settings.constraint = (ChannelNoiseConstraint)std::clamp((int)constraint, 0, (int)ChannelNoiseConstraint::Mean);
    settings.seed = (std::int64_t)seed;
    settings.harmonics = (std::size_t)harmonics;
    settings.integrals = (std::size_t)integrals;
    settings.normalize = normalize != 0.;

    const std::pair<const char*, ChannelKnobValues*> reads[] = {
        { kChannelNoiseParamPeriod, &settings.period },
        { kChannelNoiseParamHarmonicSpread, &settings.harmonicSpread },
        { kChannelNoiseParamRoughness, &settings.roughness },
        { kChannelNoiseParamExponent, &settings.exponent },
        { kChannelNoiseParamAmplitude, &settings.amplitude },
    };
    for (const std::pair<const char*, ChannelKnobValues*>& read : reads) {
        if (!sampleKnob(context, getAttributeKnob(read.first), 0, read.second, error)) {
            return false;
        }
    }
    if (!isValid(settings, error)) {
        return false;
    }

    const ChannelGenerator::FillChannel fill = [&](std::size_t channel, std::vector<double>* samples, std::string* /*error*/) {
        return generate(settings, context, names[channel], samples);
    };

    return ChannelGenerator::cookChannels(context, names, fill, out, error);
}

void
registerChannelNoisePlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(noiseLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
