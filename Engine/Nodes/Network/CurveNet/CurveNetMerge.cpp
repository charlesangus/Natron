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

#include "CurveNetMerge.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Nodes/Network/CurveNet/CurveNetAlign.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kMergePage = "Controls";

NetworkNodeLayout
mergeLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_MERGE;
    layout.label = "Merge";
    layout.description = "Puts the curves of all its inputs in one set, in input order, on one common frame range.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetMerge.png";
    layout.category = "Combine";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kMergePage };
    layout.searchAliases = { "merge", "combine", "join", "append", "collect" };
    layout.buildEffect = &CurveNetMerge::BuildEffect;

    const std::string page = kMergePage;
    layout.attributes = {
        CurveNetGenerator::choiceAttribute(kCurveNetMergeParamDuplicates, page,
                                           { "makeUniqueNames", "keepFirst", "keepLast", "overrideExisting" },
                                           (int)CurveNetMergeDuplicates::MakeUniqueNames,
                                           "What happens to curves of different inputs that share a name. Make Unique "
                                           "Names keeps them all and appends the smallest number that makes a repeated "
                                           "name unused. Keep First keeps the first curve of each name and Keep Last the "
                                           "last. Override Existing keeps the in input's curves, each replaced by the last "
                                           "curve of its name, and drops the names in does not have."),
        alignAttribute(page),
        CurveNetOperator::rateMatchAttribute(page),
    };
    const std::size_t firstInput = layout.attributes.size();
    CurveNetOperator::addInputAttributes(&layout, page, kCurveNetMergeInputCount, 2);
    for (std::size_t a = firstInput; a < layout.attributes.size(); ++a) {
        layout.attributes[a].hint = (a == firstInput) ? "The curves that come first." : "Curves that come after those of the inputs before.";
    }
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

struct MergedCurve {
    const CurveNetSampleSet::SampledCurve* curve = nullptr;
    std::string name;
};

// The curves of inputs Merge keeps, in output order, named.
std::vector<MergedCurve>
mergeCurves(const std::vector<CurveNetSampleSetConstPtr>& inputs,
            CurveNetMergeDuplicates duplicates)
{
    std::vector<MergedCurve> all;
    for (const CurveNetSampleSetConstPtr& input : inputs) {
        for (std::size_t c = 0; input && c < input->curveCount(); ++c) {
            all.push_back(MergedCurve { &input->curve(c), input->curve(c).name() });
        }
    }

    std::vector<MergedCurve> kept;
    switch (duplicates) {
    case CurveNetMergeDuplicates::MakeUniqueNames: {
        std::set<std::string> used;
        for (const MergedCurve& merged : all) {
            used.insert(merged.name);
        }
        std::set<std::string> taken;
        for (MergedCurve merged : all) {
            if (!taken.insert(merged.name).second) {
                const std::string stem = merged.name;
                for (unsigned long long n = 1;; ++n) {
                    const std::string candidate = stem + std::to_string(n);
                    if (!used.count(candidate) && !taken.count(candidate)) {
                        merged.name = candidate;
                        taken.insert(candidate);
                        break;
                    }
                }
            }
            kept.push_back(merged);
        }
        break;
    }
    case CurveNetMergeDuplicates::KeepFirst: {
        std::set<std::string> taken;
        for (const MergedCurve& merged : all) {
            if (taken.insert(merged.name).second) {
                kept.push_back(merged);
            }
        }
        break;
    }
    case CurveNetMergeDuplicates::KeepLast: {
        std::map<std::string, std::size_t> lastOfName;
        for (std::size_t i = 0; i < all.size(); ++i) {
            lastOfName[all[i].name] = i;
        }
        for (std::size_t i = 0; i < all.size(); ++i) {
            if (lastOfName[all[i].name] == i) {
                kept.push_back(all[i]);
            }
        }
        break;
    }
    case CurveNetMergeDuplicates::OverrideExisting: {
        if (inputs.empty() || !inputs[0]) {
            break;
        }
        std::map<std::string, const CurveNetSampleSet::SampledCurve*> lastOfName;
        for (const MergedCurve& merged : all) {
            lastOfName[merged.name] = merged.curve;
        }
        for (std::size_t c = 0; c < inputs[0]->curveCount(); ++c) {
            const std::string& name = inputs[0]->curve(c).name();
            kept.push_back(MergedCurve { lastOfName[name], name });
        }
        break;
    }
    }

    return kept;
} // mergeCurves

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetMerge::BuildEffect(NodePtr node)
{
    return new CurveNetMerge(node);
}

CurveNetMerge::CurveNetMerge(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetMerge::~CurveNetMerge()
{
}

void
CurveNetMerge::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    disableAnimation(kCurveNetMergeParamDuplicates);
    disableAnimation(kCurveNetAlignParamAlign);
    disableAnimation(kCurveNetOperatorParamRateMatch);
}

CurveNetDemand
CurveNetMerge::inputDemand(const CurveNetDemand& output,
                           int input,
                           const CurveNetDemandContext& context) const
{
    (void)input;

    return CurveNetOperator::withInterval(output, context);
}

bool
CurveNetMerge::cook(const CurveNetCookContext& context,
                    CurveNetSampleSet* out,
                    std::string* error)
{
    double duplicatesIndex = 0., alignIndex = 0., rateIndex = 0.;
    if (!readValue(kCurveNetMergeParamDuplicates, &duplicatesIndex, error) || !readValue(kCurveNetAlignParamAlign, &alignIndex, error) || !readValue(kCurveNetOperatorParamRateMatch, &rateIndex, error)) {
        return false;
    }
    const CurveNetMergeDuplicates duplicates = (CurveNetMergeDuplicates)std::clamp((int)duplicatesIndex, 0, (int)CurveNetMergeDuplicates::OverrideExisting);
    const std::vector<CurveNetSampleSetConstPtr> inputs = CurveNetOperator::inputsByPort(context, getPorts(), kCurveNetMergeInputCount);
    const std::vector<MergedCurve> kept = mergeCurves(inputs, duplicates);
    if (kept.empty()) {
        return !context.isCancelled();
    }

    std::vector<const CurveNetSampleSet::SampledCurve*> curves;
    curves.reserve(kept.size());
    for (const MergedCurve& merged : kept) {
        curves.push_back(merged.curve);
    }
    CurveNetAlignment aligned;
    if (!alignInputs(curves, alignFromChoice(alignIndex), CurveNetOperator::rateMatchFromChoice(rateIndex), &aligned, error, &context.settings())) {
        return false;
    }

    std::vector<CurveNetDescription> descriptions(kept.size());
    std::atomic<bool> stopped(false);
    CurveNetGenerator::forEachCurve(kept.size(), [&](std::size_t k) {
        CurveNetDescription& description = descriptions[k];
        description = aligned.describeCurve(k);
        description.name = kept[k].name;
        description.samples.resize(aligned.sampleCount);
        for (std::size_t i = 0; i < aligned.sampleCount; ++i) {
            if ((i % kCurveNetCookCancelInterval == 0) && (stopped.load() || context.isCancelled())) {
                stopped = true;

                return;
            }
            description.samples[i] = aligned.curves[k].sample(i);
        }
        CurveNetOperator::applyCurvePage(context.settings(), &description);
    });
    if (stopped.load() || context.isCancelled()) {
        return false;
    }
    for (CurveNetDescription& description : descriptions) {
        if (!out->addCurve(std::move(description), error)) {
            return false;
        }
    }

    return true;
} // CurveNetMerge::cook

void
registerCurveNetMergePlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(mergeLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
