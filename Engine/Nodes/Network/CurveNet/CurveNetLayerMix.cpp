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

#include "CurveNetLayerMix.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/Nodes/Network/NetworkNode.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kLayerMixPage = "Controls";

NetworkNodeLayout
layerMixLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_LAYERMIX;
    layout.label = "Layer Mix";
    layout.description = "Mixes layers of curves onto a base curve by weight, each layer replacing or adding to what "
                         "is below it, with mute and solo per layer.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetLayerMix.png";
    layout.category = "Combine";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kLayerMixPage };
    layout.searchAliases = { "layer", "mix", "layermix", "override", "additive", "weight" };
    layout.buildEffect = &CurveNetLayerMix::BuildEffect;

    const std::string page = kLayerMixPage;
    NetworkAttribute activeLayer = CurveNetGenerator::numberAttribute(kCurveNetLayerMixParamActiveLayer, page, 1., 1., kCurveNetLayerMixInputCount - 1,
                                                                      "The layer being worked on, kept with the node. It does not "
                                                                      "change the result.");
    activeLayer.knob = NetworkKnobKind::Int;
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        activeLayer,
    };
    const std::size_t firstInput = layout.attributes.size();
    CurveNetOperator::addInputAttributes(&layout, page, kCurveNetLayerMixInputCount, 2);
    for (std::size_t a = firstInput; a < layout.attributes.size(); ++a) {
        layout.attributes[a].hint = (a == firstInput) ? "The base curves the layers are mixed onto." : "A layer, mixed on top of the layers of lower numbers.";
    }
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

// A layer taking part in the mix.
struct MixLayer {
    std::string port;
    CurveNetLayerMixMode mode = CurveNetLayerMixMode::Override;
    std::map<std::string, const CurveNetSampleSet::SampledCurve*> curves;
    CurveNetOperator::CurveKnobValues weights;
};

// The value of a knob that is one value for the whole cook, read at the frame whole-cook values are read at.
bool
readWholeCook(const CurveNetCookContext& context,
              const KnobIPtr& knob,
              double* value,
              std::string* error)
{
    CurveNetCookSettings settings = context.settings();
    settings.startFrame = 1.;
    settings.endFrame = 1.;
    settings.sampleCount = 1;
    CurveNetKnobValues values;
    if (!CurveNetNode::sampleKnob(context.withSettings(settings), knob, 0, &values, error)) {
        return false;
    }
    *value = values.values.empty() ? 0. : values[0];

    return true;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetLayerMix::BuildEffect(NodePtr node)
{
    return new CurveNetLayerMix(node);
}

CurveNetLayerMix::CurveNetLayerMix(NodePtr node)
    : CurveNetNode(node)
    , _layers(layerSpec())
{
}

CurveNetLayerMix::~CurveNetLayerMix()
{
}

RepeatedBlockSpec
CurveNetLayerMix::layerSpec()
{
    RepeatedBlockSpec spec;

    spec.countName = kCurveNetLayerMixParamLayerCount;
    spec.countLabel = "Layer Count";
    spec.countHint = "How many layers have controls. Layer n mixes the in<n> input; a connected layer input past the "
                     "count takes no part.";
    spec.countDefault = 1;
    spec.countMinimum = 0;
    spec.countMaximum = kCurveNetLayerMixInputCount - 1;
    spec.groupStem = kCurveNetLayerMixLayerGroup;
    spec.groupLabel = "Layer";
    spec.groupLabelShowsIndex = true;
    spec.knobNamesCarryGroup = true;

    RepeatedKnobSpec name;
    name.type = RepeatedKnobSpec::Type::String;
    name.stem = kCurveNetLayerMixLayerName;
    name.label = "Name";
    name.hint = "A name for the layer, to tell the layers apart. It does not change the result.";
    name.animates = false;
    name.configure = [](const KnobIPtr& knob, int block) {
        if (const KnobStringPtr k = std::dynamic_pointer_cast<KnobString>(knob)) {
            k->setDefaultValue("layer" + std::to_string(block));
        }
    };
    spec.knobs.push_back(name);

    RepeatedKnobSpec weight;
    weight.type = RepeatedKnobSpec::Type::Double;
    weight.stem = kCurveNetLayerMixLayerWeight;
    weight.label = "Weight";
    weight.hint = "How much of the layer is mixed in: 0 leaves the curves below as they are and 1, in Override, "
                  "replaces them. With keyframes or an expression it is read at the frame of each sample.";
    weight.defaults = { 1. };
    weight.displayMinimum = 0.;
    weight.displayMaximum = 1.;
    spec.knobs.push_back(weight);

    RepeatedKnobSpec mode;
    mode.type = RepeatedKnobSpec::Type::Choice;
    mode.stem = kCurveNetLayerMixLayerMode;
    mode.label = "Mode";
    mode.hint = "How the layer is mixed with what is below it.";
    mode.choices = { ChoiceOption("override", "Override", "(1 - Weight) times the value below plus Weight times the layer."),
                     ChoiceOption("add", "Add", "The value below plus Weight times the layer.") };
    mode.defaults = { (double)(int)CurveNetLayerMixMode::Override };
    mode.animates = false;
    spec.knobs.push_back(mode);

    RepeatedKnobSpec mute;
    mute.type = RepeatedKnobSpec::Type::Bool;
    mute.stem = kCurveNetLayerMixLayerMute;
    mute.label = "Mute";
    mute.hint = "Leaves the layer out of the mix, even when it is soloed.";
    mute.defaults = { 0. };
    mute.animates = false;
    mute.newLine = false;
    spec.knobs.push_back(mute);

    RepeatedKnobSpec solo;
    solo.type = RepeatedKnobSpec::Type::Bool;
    solo.stem = kCurveNetLayerMixLayerSolo;
    solo.label = "Solo";
    solo.hint = "When any layer that is not muted is soloed, only the soloed layers are mixed.";
    solo.defaults = { 0. };
    solo.animates = false;
    spec.knobs.push_back(solo);

    return spec;
}

void
CurveNetLayerMix::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    disableAnimation(kCurveNetOperatorParamScope);
    disableAnimation(kCurveNetLayerMixParamActiveLayer);
    const KnobPagePtr page = std::dynamic_pointer_cast<KnobPage>(getKnobByName(std::string(kLayerMixPage) + "Page"));
    if (page) {
        _layers.create(this, page);
    }
}

void
CurveNetLayerMix::restoreExtraAttributes(const Serialization::NodeSerializationPtr& serialization)
{
    _layers.onKnobsAboutToBeLoaded(serialization);
}

void
CurveNetLayerMix::onKnobsLoaded()
{
    CurveNetNode::onKnobsLoaded();
    _layers.onKnobsLoaded();
}

bool
CurveNetLayerMix::knobChanged(KnobI* k,
                              ValueChangedReasonEnum reason,
                              ViewSpec view,
                              double time,
                              bool originatedFromMainThread)
{
    if (_layers.onKnobChanged(k)) {
        return true;
    }

    return CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);
}

CurveNetDemand
CurveNetLayerMix::inputDemand(const CurveNetDemand& output,
                              int input,
                              const CurveNetDemandContext& context) const
{
    (void)input;

    return CurveNetOperator::withInterval(output, context);
}

bool
CurveNetLayerMix::cook(const CurveNetCookContext& context,
                       CurveNetSampleSet* out,
                       std::string* error)
{
    std::string scope;
    if (!readText(kCurveNetOperatorParamScope, &scope, error)) {
        return false;
    }
    const std::vector<CurveNetSampleSetConstPtr> inputs = CurveNetOperator::inputsByPort(context, getPorts(), kCurveNetLayerMixInputCount);
    const CurveNetSampleSetConstPtr& base = inputs[0];
    if (!base) {
        return !context.isCancelled();
    }
    const int layerCount = std::min(_layers.getBlockCount(), kCurveNetLayerMixInputCount - 1);

    std::vector<std::unique_ptr<MixLayer>> unmuted;
    std::vector<bool> soloed;
    for (int layer = 1; layer < (int)inputs.size(); ++layer) {
        if (!inputs[layer]) {
            continue;
        }
        if (layer > layerCount) {
            context.addWarning("The " + CurveNetOperator::inputName(layer) + " input takes no part: Layer Count is " + std::to_string(layerCount));
            continue;
        }
        double mode = 0., mute = 0., solo = 0.;
        const std::pair<const char*, double*> reads[] = {
            { kCurveNetLayerMixLayerMode, &mode },
            { kCurveNetLayerMixLayerMute, &mute },
            { kCurveNetLayerMixLayerSolo, &solo },
        };
        for (const std::pair<const char*, double*>& read : reads) {
            const KnobIPtr knob = _layers.getKnob(layer, read.first);
            if (!knob) {
                *error = "Layer " + std::to_string(layer) + " is missing";

                return false;
            }
            if (!readWholeCook(context, knob, read.second, error)) {
                return false;
            }
        }
        if (mute != 0.) {
            continue;
        }
        std::unique_ptr<MixLayer> mix(new MixLayer);
        mix->port = CurveNetOperator::inputName(layer);
        mix->mode = (CurveNetLayerMixMode)std::clamp((int)mode, 0, (int)CurveNetLayerMixMode::Add);
        for (std::size_t c = 0; c < inputs[layer]->curveCount(); ++c) {
            mix->curves[inputs[layer]->curve(c).name()] = &inputs[layer]->curve(c);
        }
        const KnobIPtr weightKnob = _layers.getKnob(layer, kCurveNetLayerMixLayerWeight);
        if (!weightKnob) {
            *error = "Layer " + std::to_string(layer) + " is missing";

            return false;
        }
        const CurveNetOperator::KnobRead sample = [&weightKnob](const CurveNetCookContext& curveContext, CurveNetKnobValues* values, std::string* readError) {
            return CurveNetNode::sampleKnob(curveContext, weightKnob, 0, values, readError);
        };
        if (!CurveNetOperator::sampleOverCurves(context, base, scope, sample, &mix->weights, error)) {
            return false;
        }
        unmuted.push_back(std::move(mix));
        soloed.push_back(solo != 0.);
    }
    std::vector<const MixLayer*> layers;
    const bool anySolo = std::find(soloed.begin(), soloed.end(), true) != soloed.end();
    for (std::size_t l = 0; l < unmuted.size(); ++l) {
        if (!anySolo || soloed[l]) {
            layers.push_back(unmuted[l].get());
        }
    }

    const CurveNetOperator::CurveFunction fn = [&](const CurveNetSampleSet::SampledCurve& in, CurveNetDescription* outCurve, std::string* /*curveError*/) {
        std::vector<double>& y = outCurve->samples;
        for (const MixLayer* layer : layers) {
            const std::map<std::string, const CurveNetSampleSet::SampledCurve*>::const_iterator found = layer->curves.find(in.name());
            if (found == layer->curves.end()) {
                continue;
            }
            const CurveNetSampleSet::SampledCurve& source = *found->second;
            const CurveNetKnobValues& weights = layer->weights.of(in.name());
            for (std::size_t i = 0; i < y.size(); ++i) {
                if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
                    return false;
                }
                const double w = weights[i];
                if (w == 0.) {
                    continue;
                }
                const double value = source.sample(in.frameAtIndex((double)i));
                if (layer->mode == CurveNetLayerMixMode::Add) {
                    y[i] += w * value;
                } else if (w == 1.) {
                    y[i] = value;
                } else {
                    y[i] = (1. - w) * y[i] + w * value;
                }
            }
        }

        return true;
    };

    return CurveNetOperator::cookScopedCurves(context, base, scope, fn, out, error);
} // CurveNetLayerMix::cook

void
registerCurveNetLayerMixPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(layerMixLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
