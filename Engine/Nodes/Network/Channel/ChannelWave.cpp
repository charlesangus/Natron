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

#include "ChannelWave.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <mutex>
#include <utility>
#include <vector>

#include "Engine/Nodes/Network/Channel/ChannelGenerator.h"
#include "Engine/Nodes/Network/Channel/ChannelPortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kWavePage = "Controls";

const double kPi = 3.14159265358979323846;

NetworkNodeLayout
waveLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CHANNEL_WAVE;
    layout.label = "Wave";
    layout.description = "Makes channels that follow a wave of time: constant, sine, gaussian, triangle, square or pulse, "
                         "with an offset, an amplitude, a decay and a ramp. A connected input is added to the channels of "
                         "the same name.";
    layout.grouping = "Channels";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/ChannelWave.png";
    layout.category = "Generators";
    layout.targets = { kChannelTarget };
    layout.pages = { kWavePage };
    layout.searchAliases = { "sine", "square", "triangle", "oscillator", "lfo", "gaussian", "pulse" };
    layout.buildEffect = &ChannelWave::BuildEffect;

    const std::string page = kWavePage;
    layout.attributes = {
        ChannelGenerator::channelNameAttribute(kChannelWaveParamChannelName, page, "wave",
                                               "The names of the channels to make: a list separated by spaces, where [1-3] counts and "
                                               "[xyz] lists letters, so t[xyz] makes tx ty tz. Each channel holds the same wave."),
        ChannelGenerator::choiceAttribute(kChannelWaveParamWaveType, page,
                                          { "constant", "sine", "gaussian", "triangle", "square", "pulse" },
                                          (int)ChannelWaveType::Sine,
                                          "The shape of one cycle. Constant is 1, Sine starts at 0 and rises, Gaussian is a bell "
                                          "peaking in the middle of the cycle, Triangle starts at 0 and rises, Square is +1 then -1, "
                                          "and Pulse is 1 then 0."),
        ChannelGenerator::numberAttribute(kChannelWaveParamPeriod, page, 1., 0.1, 10.,
                                          "The length of one cycle in seconds, converted to frames with the project's frame rate. "
                                          "It must be above 0."),
        ChannelGenerator::numberAttribute(kChannelWaveParamPhase, page, 0., 0., 1.,
                                          "Where in the cycle time 0 falls, as a fraction of it: 0.25 shifts a sine a quarter cycle "
                                          "earlier."),
        ChannelGenerator::numberAttribute(kChannelWaveParamBias, page, 0., -1., 1.,
                                          "Moves the middle of the cycle. At 0 both halves of the shape last half the cycle; at 0.5 "
                                          "the first half lasts three quarters of it, which makes a square or pulse high for that "
                                          "long. It must lie between -1 and 1, both excluded."),
        ChannelGenerator::numberAttribute(kChannelWaveParamOffset, page, 0., -1., 1.,
                                          "Added to the shape first, before the amplitude scales it."),
        ChannelGenerator::numberAttribute(kChannelWaveParamAmplitude, page, 1., 0., 10.,
                                          "Multiplies the shape plus the offset."),
        ChannelGenerator::numberAttribute(kChannelWaveParamDecayRate, page, 0., 0., 10.,
                                          "How fast the wave dies away: it is multiplied by exp(-Decay Rate * seconds), seconds "
                                          "counting from frame 0. A negative rate makes it grow."),
        ChannelGenerator::numberAttribute(kChannelWaveParamRampSlope, page, 0., -1., 1.,
                                          "A straight line added last, after the decay, in value per second and from frame 0."),
        ChannelGenerator::inputAttribute(kChannelWaveParamIn, page),
    };
    layout.defaultPorts = { kChannelWaveParamIn };
    layout.outputs = { ChannelGenerator::outputPort("out") };
    ChannelNode::addChannelPage(&layout);

    return layout;
}

struct WaveSettings {
    ChannelWaveType type = ChannelWaveType::Sine;
    ChannelKnobValues period;
    ChannelKnobValues phase;
    ChannelKnobValues bias;
    ChannelKnobValues offset;
    ChannelKnobValues amplitude;
    ChannelKnobValues decayRate;
    ChannelKnobValues rampSlope;
};

double
shapeAt(ChannelWaveType type,
        double p,
        double q,
        double d)
{
    switch (type) {
    case ChannelWaveType::Constant:

        return 1.;
    case ChannelWaveType::Sine:

        return std::sin(2. * kPi * p);
    case ChannelWaveType::Gaussian:

        return std::exp(-32. * (p - 0.5) * (p - 0.5));
    case ChannelWaveType::Triangle:
        if (p < 0.25) {
            return 4. * p;
        }

        return (p < 0.75) ? 2. - 4. * p : 4. * p - 4.;
    case ChannelWaveType::Square:

        return (q < d) ? 1. : -1.;
    case ChannelWaveType::Pulse:

        return (q < d) ? 1. : 0.;
    }

    return 0.;
}

double
waveAt(const WaveSettings& s,
       std::size_t i,
       double t)
{
    const double x = t / s.period[i] + s.phase[i];
    const double q = x - std::floor(x);
    const double d = (1. + s.bias[i]) / 2.;
    const double p = (q < d) ? 0.5 * q / d : 0.5 + 0.5 * (q - d) / (1. - d);
    const double shape = shapeAt(s.type, p, q, d);

    return (shape + s.offset[i]) * s.amplitude[i] * std::exp(-s.decayRate[i] * t) + s.rampSlope[i] * t;
}

bool
isValid(const WaveSettings& s,
        std::size_t sampleCount,
        std::string* error)
{
    const std::size_t count = std::max<std::size_t>(1, std::min(sampleCount, std::max({ s.period.values.size(), s.bias.values.size() })));
    for (std::size_t i = 0; i < count; ++i) {
        if (!std::isfinite(s.period[i]) || (s.period[i] <= 0.)) {
            *error = "The period must be above 0 seconds";

            return false;
        }
        if (!std::isfinite(s.bias[i]) || (s.bias[i] <= -1.) || (s.bias[i] >= 1.)) {
            *error = "The bias must lie between -1 and 1";

            return false;
        }
    }

    return true;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
ChannelWave::BuildEffect(NodePtr node)
{
    return new ChannelWave(node);
}

ChannelWave::ChannelWave(NodePtr node)
    : ChannelNode(node)
{
}

ChannelWave::~ChannelWave()
{
}

void
ChannelWave::initializeKnobs()
{
    ChannelNode::initializeKnobs();
    disableAnimation(kChannelWaveParamChannelName);
    disableAnimation(kChannelWaveParamWaveType);
}

bool
ChannelWave::cook(const ChannelCookContext& context,
                  ChannelSampleSet* out,
                  std::string* error)
{
    std::string pattern;
    double type = 0.;
    if (!readText(kChannelWaveParamChannelName, &pattern, error) || !readValue(kChannelWaveParamWaveType, &type, error)) {
        return false;
    }
    std::vector<std::string> names;
    if (!ChannelGenerator::expandNames(pattern, &names, error)) {
        return false;
    }

    WaveSettings settings;
    settings.type = (ChannelWaveType)std::clamp((int)type, 0, (int)ChannelWaveType::Pulse);
    const std::pair<const char*, ChannelKnobValues*> reads[] = {
        { kChannelWaveParamPeriod, &settings.period },
        { kChannelWaveParamPhase, &settings.phase },
        { kChannelWaveParamBias, &settings.bias },
        { kChannelWaveParamOffset, &settings.offset },
        { kChannelWaveParamAmplitude, &settings.amplitude },
        { kChannelWaveParamDecayRate, &settings.decayRate },
        { kChannelWaveParamRampSlope, &settings.rampSlope },
    };
    for (const std::pair<const char*, ChannelKnobValues*>& read : reads) {
        if (!sampleKnob(context, getAttributeKnob(read.first), 0, read.second, error)) {
            return false;
        }
    }
    if (!isValid(settings, context.sampleCount(), error)) {
        return false;
    }

    const ChannelGenerator::FillChannel fill = [&](std::size_t /*channel*/, std::vector<double>* samples, std::string* /*error*/) {
        for (std::size_t i = 0; i < samples->size(); ++i) {
            if ((i % kChannelCookCancelInterval == 0) && context.isCancelled()) {
                return false;
            }
            (*samples)[i] = waveAt(settings, i, ChannelGenerator::sampleSeconds(context, i));
        }

        return true;
    };

    return ChannelGenerator::cookChannels(context, names, fill, out, error);
}

void
registerChannelWavePlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(waveLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
