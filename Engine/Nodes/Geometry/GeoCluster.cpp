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

#include "GeoCluster.h"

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
#include "Engine/Nodes/Geometry/GeoAttribRandomize.h"

NATRON_NAMESPACE_ENTER

namespace {

const GeoGroupSelectionRules kGroupRules { { eGeoSelectionClassPoints }, eGeoSelectionClassPoints };

constexpr double kTwoPi = 6.283185307179586476925286766559;
constexpr std::uint64_t kBlurSeed = 0xB10Bull;
constexpr int kNoiseOctaves = 4;
// Keeps the rows' noise apart from the fields other seed-driven geometry nodes read.
constexpr int kNoiseFieldBase = 0x30000000;
// Sizes at or below this, 0 included, give the finest clumps rather than an arbitrary coarse size.
constexpr double kMinimumSize = 1e-4;

double
unitFromBits(std::uint64_t bits)
{
    return (double)(bits >> 11) * (1. / 9007199254740992.);
}

std::uint64_t
textKey(const std::string& text)
{
    std::uint64_t h = 1469598103934665603ull;
    for (unsigned char c : text) {
        h = (h ^ c) * 1099511628211ull;
    }

    return h;
}

bool
fail(std::string* error,
     const std::string& message)
{
    if (error) {
        *error = message;
    }

    return false;
}
} // anonymous namespace

bool
geoCluster(GeoDetailBuilder& builder,
           const GeoClusterParams& params,
           std::string* errorMessage)
{
    try {
        std::vector<std::size_t> live;
        double total = 0.;
        for (std::size_t i = 0; i < params.rows.size(); ++i) {
            const double p = params.rows[i].probability;
            if (std::isfinite(p) && p > 0.) {
                live.push_back(i);
                total += p;
            }
        }
        if (live.empty()) {
            return fail(errorMessage, "GeoCluster needs at least one row with a probability above 0.");
        }
        if (params.attribute.empty()) {
            return fail(errorMessage, "GeoCluster needs an attribute name.");
        }

        const GeoDetail& detail = builder.detail();
        GeoElementMask selected;
        if (!GeoAttribOps::selectElements(detail, eGeoAttribClassPoint, params.group, &selected, errorMessage)) {
            return false;
        }

        const GeoUniformNoise noise(params.roughness, kNoiseOctaves);
        const double size = params.size > kMinimumSize ? params.size : kMinimumSize;
        const bool blur = params.blurRadius > 0. && params.blurAmount > 0.;
        std::vector<int> chosen(selected.size(), -1);
        detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
            const std::size_t o = std::size_t(offset);
            if (o >= selected.size() || !selected[o]) {
                return;
            }
            std::array<double, 3> p = detail.pointPosition(offset);
            if (blur) {
                const std::array<double, 3> r = geoUniformRandom3(p, kBlurSeed);
                if (r[0] < params.blurAmount) {
                    const double z = 2. * r[1] - 1.;
                    const double phi = kTwoPi * r[2];
                    const double s = std::sqrt(std::max(0., 1. - z * z));
                    p = { p[0] + params.blurRadius * s * std::cos(phi), p[1] + params.blurRadius * s * std::sin(phi), p[2] + params.blurRadius * z };
                }
            }
            for (double& c : p) {
                c /= size;
            }
            double remaining = 1.;
            int row = (int)live.back();
            for (std::size_t k = 0; k + 1 < live.size(); ++k) {
                const double share = params.rows[live[k]].probability / total;
                if (remaining > 0. && noise.sample(p, kNoiseFieldBase + (int)live[k]) < share / remaining) {
                    row = (int)live[k];
                    break;
                }
                remaining -= share;
            }
            chosen[o] = row;
        });

        std::string error;
        if (params.attributeType == eGeoClusterAttributeString) {
            GeoAttribute* attribute = nullptr;
            if (const GeoAttribute* existing = detail.findAttribute(eGeoAttribClassPoint, params.attribute)) {
                if (existing->storage() != eGeoStorageString || existing->isArray()) {
                    return fail(errorMessage, "GeoCluster: the point attribute \"" + params.attribute + "\" exists and does not hold strings.");
                }
                attribute = builder.attributeForWriting(eGeoAttribClassPoint, params.attribute);
            } else {
                attribute = &builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { params.attribute, eGeoStorageString, 1, eGeoTypeInfoNone, false });
            }
            for (std::size_t o = 0; o < chosen.size(); ++o) {
                if (chosen[o] >= 0) {
                    attribute->setString(o, params.rows[std::size_t(chosen[o])].value);
                }
            }
        } else {
            GeoAttributeDesc desc;
            desc.name = params.attribute;
            desc.storage = eGeoStorageInt32;
            GeoAttribute* attribute = GeoAttribOps::writableNumericAttribute(builder, eGeoAttribClassPoint, desc, &error);
            if (!attribute) {
                return fail(errorMessage, error);
            }
            GeoAttribOps::editSelected(*attribute, selected, [&](std::size_t offset, double* tuple) {
                if (chosen[offset] >= 0) {
                    tuple[0] = (double)chosen[offset];
                }
            });
        }

        if (params.visualize) {
            GeoAttributeDesc desc;
            desc.name = "Cd";
            desc.storage = eGeoStorageFloat32;
            desc.tupleSize = 3;
            desc.typeInfo = eGeoTypeInfoColour;
            GeoAttribute* colour = GeoAttribOps::writableNumericAttribute(builder, eGeoAttribClassPoint, desc, &error);
            if (!colour) {
                return fail(errorMessage, error);
            }
            const std::uint64_t seed = (std::uint64_t)(std::int64_t)params.seed;
            const bool text = params.attributeType == eGeoClusterAttributeString;
            GeoAttribOps::editSelected(*colour, selected, [&](std::size_t offset, double* tuple) {
                const int row = chosen[offset];
                if (row < 0) {
                    return;
                }
                const std::int64_t key = text ? (std::int64_t)textKey(params.rows[std::size_t(row)].value) : (std::int64_t)row;
                for (int c = 0; c < std::min(3, colour->tupleSize()); ++c) {
                    tuple[c] = unitFromBits(geoRandomBits(seed, key, (std::uint32_t)c));
                }
            });
        }
    } catch (const std::exception& e) {
        return fail(errorMessage, e.what());
    }

    return true;
} // geoCluster

RepeatedBlockSpec
GeoCluster::rowSpec()
{
    RepeatedBlockSpec spec;
    spec.countName = kGeoClusterParamProbabilities;
    spec.countLabel = tr("Probabilities").toStdString();
    spec.countHint = tr("The number of rows. Each row gets a share of the points: its probability over the sum of all of them.").toStdString();
    spec.countDefault = 2;
    spec.countMinimum = 0;
    spec.countMaximum = 64;
    spec.groupStem = kGeoClusterParamRowGroup;
    spec.groupLabel = tr("Row").toStdString();
    spec.groupLabelShowsIndex = true;
    spec.knobNamesCarryGroup = true;

    RepeatedKnobSpec probability;
    probability.type = RepeatedKnobSpec::Type::Double;
    probability.stem = kGeoClusterEntryProbability;
    probability.label = tr("Probability").toStdString();
    probability.hint = tr("How likely this row is, relative to the others. Rows are numbered from 0 in the attribute.").toStdString();
    probability.defaults = { 1. };
    probability.minimum = 0.;
    probability.displayMinimum = 0.;
    probability.displayMaximum = 1.;
    spec.knobs.push_back(probability);

    RepeatedKnobSpec value;
    value.type = RepeatedKnobSpec::Type::String;
    value.stem = kGeoClusterEntryValue;
    value.label = tr("Value").toStdString();
    value.hint = tr("The string this row writes, with Attribute Type String.").toStdString();
    value.animates = false;
    spec.knobs.push_back(value);

    return spec;
}

GeoCluster::GeoCluster(NodePtr node)
    : NativeEffectBase(node)
    , _rows(rowSpec())
{
}

GeoCluster::~GeoCluster()
{
}

const NodeSpec*
GeoCluster::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoCluster::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group.declare(this, page, kGeoClusterParamGroup, nullptr, kGroupRules,
                   tr("The points that receive a value. Points outside it keep theirs."));
    _attribute = geoOpsAddStringKnob(this, page, tr("Attribute"), kGeoClusterParamAttribute,
                                     tr("The point attribute to write. It is created when it does not exist."), "index");
    std::vector<ChoiceOption> types;
    types.push_back(ChoiceOption("integer", tr("Integer").toStdString(), tr("Writes the row number, counting from 0.").toStdString()));
    types.push_back(ChoiceOption("string", tr("String").toStdString(), tr("Writes the row's Value.").toStdString()));
    _attributeType = geoOpsAddChoiceKnob(this, page, tr("Attribute Type"), kGeoClusterParamAttributeType,
                                         tr("What each point receives."), types, 0);

    _rows.create(this, page);

    geoOpsAddSeparator(this, page, "noiseSeparator");
    _size = geoOpsAddDoubleKnob(this, page, tr("Size"), kGeoClusterParamSize,
                                tr("The size of the clumps, in scene units."), 1, 1., 0., 10.);
    _size.lock()->setMinimum(0.);
    _roughness = geoOpsAddDoubleKnob(this, page, tr("Roughness"), kGeoClusterParamRoughness,
                                     tr("How much finer detail breaks up the clump edges: 0 gives smooth blobs. The shares of "
                                        "points stay the same."),
                                     1, 0., 0., 1.);
    _roughness.lock()->setMinimum(0.);
    _roughness.lock()->setMaximum(1.);
    _blurAmount = geoOpsAddDoubleKnob(this, page, tr("Blur Amount"), kGeoClusterParamBlurAmount,
                                      tr("The share of points whose position is displaced by Blur Radius before the clumps are "
                                         "looked up, scattering them across clump edges."),
                                      1, 1., 0., 1.);
    _blurAmount.lock()->setMinimum(0.);
    _blurAmount.lock()->setMaximum(1.);
    _blurRadius = geoOpsAddDoubleKnob(this, page, tr("Blur Radius"), kGeoClusterParamBlurRadius,
                                      tr("How far, in scene units, the displaced points move, each in its own random direction."),
                                      1, 0., 0., 1.);
    _blurRadius.lock()->setMinimum(0.);

    geoOpsAddSeparator(this, page, "visualizeSeparator");
    _visualize = geoOpsAddBoolKnob(this, page, tr("Visualize"), kGeoClusterParamVisualize,
                                   tr("Writes a random colour per value to Cd."), false);
    _seed = geoOpsAddIntKnob(this, page, tr("Seed"), kGeoClusterParamSeed,
                             tr("Picks a different set of Visualize colours."), 3, -2147483647, 2147483647, 100);

    updateVisibility();
} // GeoCluster::initializeKnobs

void
GeoCluster::updateVisibility()
{
    const KnobChoicePtr type = _attributeType.lock();
    const bool text = type && type->getValue() == (int)eGeoClusterAttributeString;
    for (int block = 1; block <= _rows.getBlockCount(); ++block) {
        if (const KnobIPtr value = _rows.getKnob(block, kGeoClusterEntryValue)) {
            value->setSecret(!text);
        }
    }
    const KnobBoolPtr visualize = _visualize.lock();
    if (const KnobIntPtr seed = _seed.lock()) {
        seed->setSecret(!(visualize && visualize->getValue()));
    }
}

void
GeoCluster::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    _rows.onKnobsAboutToBeLoaded(serialization);
}

void
GeoCluster::onKnobsLoaded()
{
    _rows.onKnobsLoaded();
    updateVisibility();
}

bool
GeoCluster::knobChanged(KnobI* k,
                        ValueChangedReasonEnum /*reason*/,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    if (_rows.onKnobChanged(k)) {
        updateVisibility();

        return true;
    }
    const KnobChoicePtr type = _attributeType.lock();
    const KnobBoolPtr visualize = _visualize.lock();
    if ((type && k == type.get()) || (visualize && k == visualize.get())) {
        updateVisibility();

        return true;
    }

    return false;
}

StatusEnum
GeoCluster::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    using GeoAttribOps::valueAt;
    GeoClusterParams p;
    p.group = _group.pattern(args.time, args.view);
    p.attribute = valueAt<KnobString, std::string>(_attribute, p.attribute, args.time, args.view);
    p.attributeType = valueAt<KnobChoice, int>(_attributeType, 0, args.time, args.view) == (int)eGeoClusterAttributeString ? eGeoClusterAttributeString
                                                                                                                           : eGeoClusterAttributeInteger;
    p.rows.clear();
    for (int block = 1; block <= _rows.getBlockCount(); ++block) {
        GeoClusterRow row;
        if (const KnobDoublePtr k = _rows.getKnob<KnobDouble>(block, kGeoClusterEntryProbability)) {
            row.probability = k->getValueAtTime(args.time, 0, args.view);
        }
        if (const KnobStringPtr k = _rows.getKnob<KnobString>(block, kGeoClusterEntryValue)) {
            row.value = k->getValueAtTime(args.time, 0, args.view);
        }
        p.rows.push_back(row);
    }
    p.size = valueAt<KnobDouble, double>(_size, p.size, args.time, args.view);
    p.roughness = valueAt<KnobDouble, double>(_roughness, p.roughness, args.time, args.view);
    p.blurAmount = valueAt<KnobDouble, double>(_blurAmount, p.blurAmount, args.time, args.view);
    p.blurRadius = valueAt<KnobDouble, double>(_blurRadius, p.blurRadius, args.time, args.view);
    p.visualize = valueAt<KnobBool, bool>(_visualize, p.visualize, args.time, args.view);
    p.seed = valueAt<KnobInt, int>(_seed, p.seed, args.time, args.view);

    return renderGeometryFromInput(args, 0, [&p](GeoDetailBuilder& detail, std::string* error) { return geoCluster(detail, p, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
