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

#include "GeoPrune.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <span>
#include <string>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoUniformNoise.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {

const GeoGroupSelectionRules kGroupRules { { eGeoSelectionClassPoints }, eGeoSelectionClassPoints };

// The largest value below 1, so a noise maximum still keeps a mask of 1.
const double kBelowOne = std::nextafter(1., 0.);

// Every geometry node that reads a seed attribute gets its own salt and noise field, so chaining
// them on the same Seed Attribute does not make one node's result follow from the other's.
constexpr std::uint64_t kRandomSalt = 0x5052554E45ull;
constexpr int kNoiseField = 0x10000000;
// Sizes at or below this, 0 included, give the finest noise rather than an arbitrary coarse one.
constexpr double kMinimumNoiseSize = 1e-4;

bool
readPointAttribute(const GeoDetail& detail,
                   const std::string& name,
                   const char* role,
                   std::vector<double>& values,
                   int* tupleSize,
                   std::string* error)
{
    const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, name);
    if (!attribute || name.empty()) {
        if (error) {
            *error = std::string("GeoPrune: there is no point attribute \"") + name + "\" to use as the " + role + ".";
        }

        return false;
    }
    if (!GeoAttribOps::requireNumeric(*attribute, error)) {
        return false;
    }
    GeoAttribOps::readAll(*attribute, values);
    *tupleSize = attribute->tupleSize();

    return true;
}
} // anonymous namespace

bool
geoPrune(GeoDetailBuilder& builder,
         const GeoPruneParams& params,
         std::string* errorMessage)
{
    try {
        const GeoDetail& detail = builder.detail();
        GeoElementMask selected;
        if (!GeoAttribOps::selectElements(detail, eGeoAttribClassPoint, params.group, &selected, errorMessage)) {
            return false;
        }
        std::vector<double> mask;
        int maskSize = 1;
        if (!readPointAttribute(detail, params.attribute, "mask", mask, &maskSize, errorMessage)) {
            return false;
        }
        std::vector<double> seeds;
        int seedSize = 1;
        if (params.method != eGeoPruneMethodThreshold && !readPointAttribute(detail, params.seedAttribute, "seed", seeds, &seedSize, errorMessage)) {
            return false;
        }

        const GeoUniformNoise noise(0., 1);
        const double size = params.noiseSize > kMinimumNoiseSize ? params.noiseSize : kMinimumNoiseSize;
        std::vector<GeoOffset> doomed;
        detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
            const std::size_t o = std::size_t(offset);
            if (o >= selected.size() || !selected[o]) {
                return;
            }
            double threshold = params.threshold;
            if (params.method != eGeoPruneMethodThreshold) {
                const std::span<const double> seed(&seeds[o * std::size_t(seedSize)], std::size_t(seedSize));
                if (params.method == eGeoPruneMethodRandom) {
                    threshold = geoUniformRandom3(seed, kRandomSalt)[0];
                } else {
                    std::array<double, 3> p = { 0., 0., 0. };
                    for (int c = 0; c < std::min(seedSize, 3); ++c) {
                        p[std::size_t(c)] = seed[std::size_t(c)] / size;
                    }
                    threshold = std::min(noise.sample(p, kNoiseField), kBelowOne);
                }
            }
            if (mask[o * std::size_t(maskSize)] <= threshold) {
                doomed.push_back(offset);
            }
        });
        if (!doomed.empty()) {
            builder.deletePoints(doomed, eGeoPointDeleteDegenerate);
        }
    } catch (const std::exception& e) {
        if (errorMessage) {
            *errorMessage = e.what();
        }

        return false;
    }

    return true;
} // geoPrune

GeoPrune::GeoPrune(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoPrune::~GeoPrune()
{
}

const NodeSpec*
GeoPrune::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoPrune::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group.declare(this, page, kGeoPruneParamGroup, nullptr, kGroupRules,
                   tr("The points that may be removed. Points outside it are always kept."));
    _attribute = geoOpsAddStringKnob(this, page, tr("Attribute"), kGeoPruneParamAttribute,
                                     tr("The point attribute holding each point's mask, read from its first component. A point "
                                        "is removed when its mask is less than or equal to its threshold, so 0 removes it and "
                                        "1 keeps it."),
                                     "mask");

    std::vector<ChoiceOption> methods;
    methods.push_back(ChoiceOption("random", tr("Random").toStdString(),
                                   tr("Each point's threshold is a random number from 0 to 1, made from its Seed Attribute value.").toStdString()));
    methods.push_back(ChoiceOption("noise", tr("Noise").toStdString(),
                                   tr("Each point's threshold is a noise value at its Seed Attribute value, spread evenly from 0 to 1, so "
                                      "points are removed in patches.")
                                       .toStdString()));
    methods.push_back(ChoiceOption("threshold", tr("Threshold").toStdString(),
                                   tr("Every point's threshold is the Threshold value.").toStdString()));
    _method = geoOpsAddChoiceKnob(this, page, tr("Method"), kGeoPruneParamMethod,
                                  tr("Where each point's threshold comes from."), methods, 0);
    _seedAttribute = geoOpsAddStringKnob(this, page, tr("Seed Attribute"), kGeoPruneParamSeedAttribute,
                                         tr("The point attribute the random numbers and the noise position come from. Points "
                                            "with equal values get equal thresholds, so removing other points upstream does not "
                                            "change which of the rest are kept."),
                                         "P");
    _noiseSize = geoOpsAddDoubleKnob(this, page, tr("Noise Size"), kGeoPruneParamNoiseSize,
                                     tr("The size of the noise patches, in the units of the Seed Attribute."), 1, 0.1, 0., 10.);
    _noiseSize.lock()->setMinimum(0.);
    _threshold = geoOpsAddDoubleKnob(this, page, tr("Threshold"), kGeoPruneParamThreshold,
                                     tr("Points whose mask is less than or equal to this are removed."), 1, 0.5, 0., 1.);

    updateVisibility();
} // GeoPrune::initializeKnobs

void
GeoPrune::updateVisibility()
{
    const KnobChoicePtr method = _method.lock();
    const int kind = method ? method->getValue() : 0;
    if (const KnobStringPtr seed = _seedAttribute.lock()) {
        seed->setSecret(kind == (int)eGeoPruneMethodThreshold);
    }
    if (const KnobDoublePtr size = _noiseSize.lock()) {
        size->setSecret(kind != (int)eGeoPruneMethodNoise);
    }
    if (const KnobDoublePtr threshold = _threshold.lock()) {
        threshold->setSecret(kind != (int)eGeoPruneMethodThreshold);
    }
}

void
GeoPrune::onKnobsLoaded()
{
    updateVisibility();
}

bool
GeoPrune::knobChanged(KnobI* k,
                      ValueChangedReasonEnum /*reason*/,
                      ViewSpec /*view*/,
                      double /*time*/,
                      bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr method = _method.lock();
    if (method && k == method.get()) {
        updateVisibility();

        return true;
    }

    return false;
}

StatusEnum
GeoPrune::renderGeometry(const GeoRenderActionArgs& args,
                         GeoDetailConstPtr* outputDetail,
                         std::string* errorMessage)
{
    using GeoAttribOps::valueAt;
    GeoPruneParams p;
    p.group = _group.pattern(args.time, args.view);
    p.attribute = valueAt<KnobString, std::string>(_attribute, p.attribute, args.time, args.view);
    p.method = (GeoPruneMethodEnum)std::clamp(valueAt<KnobChoice, int>(_method, 0, args.time, args.view),
                                              (int)eGeoPruneMethodRandom, (int)eGeoPruneMethodThreshold);
    p.seedAttribute = valueAt<KnobString, std::string>(_seedAttribute, p.seedAttribute, args.time, args.view);
    p.noiseSize = valueAt<KnobDouble, double>(_noiseSize, p.noiseSize, args.time, args.view);
    p.threshold = valueAt<KnobDouble, double>(_threshold, p.threshold, args.time, args.view);

    return renderGeometryFromInput(args, 0, [&p](GeoDetailBuilder& detail, std::string* error) { return geoPrune(detail, p, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
