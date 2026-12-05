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

#include "GeoAttribRandomize.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr double kTwoPi = 6.283185307179586476925286766559;

std::uint64_t
mix(std::uint64_t x)
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;

    return x ^ (x >> 31);
}

// In [0, 1).
double
unitAt(std::uint64_t seed,
       std::int64_t id,
       std::uint32_t stream)
{
    return (double)(geoRandomBits(seed, id, stream) >> 11) * (1. / 9007199254740992.);
}

bool
isIntegerStorage(const GeoAttribute& attribute)
{
    return attribute.storage() == eGeoStorageInt32 || attribute.storage() == eGeoStorageInt64;
}

// Writes the draws of one element into tuple[0 .. count).
void
drawElement(const GeoAttribRandomizeParams& p,
            std::uint64_t seed,
            std::int64_t id,
            int count,
            double* tuple)
{
    switch (p.distribution) {
    case eGeoAttribRandomizeGaussian:
        for (int c = 0; c < count; ++c) {
            const double u1 = 1. - unitAt(seed, id, (std::uint32_t)(2 * c));
            const double u2 = unitAt(seed, id, (std::uint32_t)(2 * c + 1));
            tuple[c] = p.mean + p.deviation * std::sqrt(-2. * std::log(u1)) * std::cos(kTwoPi * u2);
        }
        break;
    case eGeoAttribRandomizeDirection: {
        const double z = 2. * unitAt(seed, id, 0) - 1.;
        const double phi = kTwoPi * unitAt(seed, id, 1);
        const double r = std::sqrt(std::max(0., 1. - z * z));
        const double v[3] = { r * std::cos(phi), r * std::sin(phi), z };
        for (int c = 0; c < std::min(count, 3); ++c) {
            tuple[c] = v[c];
        }
        break;
    }
    case eGeoAttribRandomizeOrientation: {
        const double u1 = unitAt(seed, id, 0);
        const double a = kTwoPi * unitAt(seed, id, 1);
        const double b = kTwoPi * unitAt(seed, id, 2);
        const double lo = std::sqrt(1. - u1);
        const double hi = std::sqrt(u1);
        const double q[4] = { lo * std::sin(a), lo * std::cos(a), hi * std::sin(b), hi * std::cos(b) };
        for (int c = 0; c < std::min(count, 4); ++c) {
            tuple[c] = q[c];
        }
        break;
    }
    default:
        for (int c = 0; c < count; ++c) {
            tuple[c] = p.minimum + (p.maximum - p.minimum) * unitAt(seed, id, (std::uint32_t)c);
        }
        break;
    }
}
} // anonymous namespace

std::uint64_t
geoRandomBits(std::uint64_t seed,
              std::int64_t id,
              std::uint32_t stream)
{
    return mix(mix(mix(seed) ^ (std::uint64_t)id) ^ (std::uint64_t)stream);
}

bool
geoAttribRandomize(GeoDetailBuilder& builder,
                   const GeoAttribRandomizeParams& params,
                   std::string* errorMessage)
{
    auto fail = [errorMessage](const std::string& message) {
        if (errorMessage) {
            *errorMessage = message;
        }

        return false;
    };
    try {
        const std::vector<std::string> names = GeoAttribOps::splitNames(params.attribute);
        if (names.size() != 1) {
            return fail("GeoAttribRandomize needs exactly one attribute name.");
        }
        const GeoAttribClassEnum cls = params.attributeClass;
        const GeoAttribRandomizeDistributionEnum distribution = params.distribution;

        std::string error;
        GeoElementMask mask;
        if (!GeoAttribOps::selectElements(builder.detail(), cls, params.group, &mask, &error)) {
            return fail(error);
        }

        // The ids are read before the attribute is written, since it may be the id attribute itself.
        std::vector<double> ids;
        int idTupleSize = 1;
        if (cls != eGeoAttribClassDetail) {
            if (const GeoAttribute* idAttribute = builder.detail().findAttribute(cls, params.idAttribute);
                idAttribute && !params.idAttribute.empty() && GeoAttribOps::requireNumeric(*idAttribute, nullptr)) {
                GeoAttribOps::readAll(*idAttribute, ids);
                idTupleSize = idAttribute->tupleSize();
            }
        }

        GeoAttributeDesc desc;
        desc.name = names.front();
        desc.storage = eGeoStorageFloat32;
        switch (distribution) {
        case eGeoAttribRandomizeDirection:
            desc.tupleSize = 3;
            desc.typeInfo = eGeoTypeInfoVector;
            break;
        case eGeoAttribRandomizeOrientation:
            desc.tupleSize = 4;
            desc.typeInfo = eGeoTypeInfoQuaternion;
            break;
        default:
            desc.tupleSize = std::clamp(params.dimensions, 1, GeoAttribute::kMaxTupleSize);
            break;
        }
        GeoAttribute* attribute = GeoAttribOps::writableNumericAttribute(builder, cls, desc, &error);
        if (!attribute) {
            return fail(error);
        }
        const bool unitDistribution = distribution == eGeoAttribRandomizeDirection || distribution == eGeoAttribRandomizeOrientation;
        if (unitDistribution && isIntegerStorage(*attribute)) {
            return fail("The attribute \"" + attribute->name() + "\" holds integers, which cannot take unit directions or orientations.");
        }
        if (unitDistribution && attribute->tupleSize() != desc.tupleSize) {
            return fail("The attribute \"" + attribute->name() + "\" has " + std::to_string(attribute->tupleSize()) + " components, but a "
                        + (distribution == eGeoAttribRandomizeDirection ? "direction needs 3." : "orientation needs 4."));
        }

        const int count = attribute->tupleSize();
        const std::uint64_t seed = (std::uint64_t)(std::int64_t)params.seed;
        const GeoIndexMap* map = cls == eGeoAttribClassDetail ? nullptr : &builder.detail().indexMap(cls);
        GeoAttribOps::editSelected(*attribute, mask, [&](std::size_t offset, double* tuple) {
            std::int64_t id = 0;
            if (!ids.empty()) {
                id = (std::int64_t)std::llround(ids[offset * (std::size_t)idTupleSize]);
            } else if (map) {
                id = (std::int64_t)map->indexFromOffset((GeoOffset)offset);
            }
            drawElement(params, seed, id, count, tuple);
        });
    } catch (const std::exception& e) {
        return fail(e.what());
    }

    return true;
} // geoAttribRandomize

GeoAttribRandomize::GeoAttribRandomize(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoAttribRandomize::~GeoAttribRandomize()
{
}

const NodeSpec*
GeoAttribRandomize::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoAttribRandomize::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoOpsAddStringKnob(this, page, tr("Group"), kGeoAttribRandomizeParamGroup,
                                 tr("The elements that receive values: a group pattern read over the Attribute Class (group names, globs, "
                                    "element numbers, @attr comparisons, ! and ^). Empty is every element."),
                                 std::string());
    _attributeClass = geoOpsAddChoiceKnob(this, page, tr("Attribute Class"), kGeoAttribRandomizeParamAttributeClass,
                                          tr("The kind of element the attribute belongs to."), attributeClassOptions(), 0);
    _attribute = geoOpsAddStringKnob(this, page, tr("Attribute"), kGeoAttribRandomizeParamAttribute,
                                     tr("The attribute to fill. It is created when it does not exist. Text and array attributes cannot be filled."),
                                     "random");
    _dimensions = geoOpsAddIntKnob(this, page, tr("Dimensions"), kGeoAttribRandomizeParamDimensions,
                                   tr("The number of components of an attribute that is created, for Uniform and Gaussian. Existing attributes "
                                      "keep their own; Direction creates three and Orientation four."),
                                   1, 1, GeoAttribute::kMaxTupleSize, 4);

    geoOpsAddSeparator(this, page, "distributionSeparator");
    std::vector<ChoiceOption> distributions;
    distributions.push_back(ChoiceOption("uniform", tr("Uniform").toStdString(), tr("Every value between Minimum and Maximum is as likely.").toStdString()));
    distributions.push_back(ChoiceOption("gaussian", tr("Gaussian").toStdString(), tr("Normally distributed around the Mean.").toStdString()));
    distributions.push_back(ChoiceOption("direction", tr("Direction").toStdString(), tr("Unit vectors, evenly spread over the sphere.").toStdString()));
    distributions.push_back(ChoiceOption("orientation", tr("Orientation").toStdString(),
                                         tr("Unit quaternions (x, y, z, w), evenly spread over all rotations.").toStdString()));
    _distribution = geoOpsAddChoiceKnob(this, page, tr("Distribution"), kGeoAttribRandomizeParamDistribution,
                                        tr("The kind of random values."), distributions, 0);

    _minimum = geoOpsAddDoubleKnob(this, page, tr("Minimum"), kGeoAttribRandomizeParamMinimum,
                                   tr("The smallest Uniform value."), 1, 0., -10., 10.);
    _maximum = geoOpsAddDoubleKnob(this, page, tr("Maximum"), kGeoAttribRandomizeParamMaximum,
                                   tr("The value Uniform values stay below."), 1, 1., -10., 10.);
    _mean = geoOpsAddDoubleKnob(this, page, tr("Mean"), kGeoAttribRandomizeParamMean,
                                tr("The centre of the Gaussian values."), 1, 0., -10., 10.);
    _deviation = geoOpsAddDoubleKnob(this, page, tr("Deviation"), kGeoAttribRandomizeParamDeviation,
                                     tr("The standard deviation of the Gaussian values."), 1, 1., 0., 10.);
    _deviation.lock()->setMinimum(0.);

    geoOpsAddSeparator(this, page, "seedSeparator");
    _seed = geoOpsAddIntKnob(this, page, tr("Seed"), kGeoAttribRandomizeParamSeed,
                             tr("Selects a different set of values."), 0, -2147483647, 2147483647, 100);
    _idAttribute = geoOpsAddStringKnob(this, page, tr("ID Attribute"), kGeoAttribRandomizeParamIdAttribute,
                                       tr("The attribute of the Attribute Class that identifies each element. Elements with the same id get the "
                                          "same values, however the elements around them change. When there is no such attribute the element "
                                          "number is used."),
                                       "id");

    updateEnabled();
} // GeoAttribRandomize::initializeKnobs

void
GeoAttribRandomize::updateEnabled()
{
    const KnobChoicePtr distribution = _distribution.lock();
    const int kind = distribution ? distribution->getValue() : 0;
    if (const KnobIntPtr dimensions = _dimensions.lock()) {
        dimensions->setAllDimensionsEnabled(kind == (int)eGeoAttribRandomizeUniform || kind == (int)eGeoAttribRandomizeGaussian);
    }
    for (const KnobDoublePtr& k : { _minimum.lock(), _maximum.lock() }) {
        if (k) {
            k->setAllDimensionsEnabled(kind == (int)eGeoAttribRandomizeUniform);
        }
    }
    for (const KnobDoublePtr& k : { _mean.lock(), _deviation.lock() }) {
        if (k) {
            k->setAllDimensionsEnabled(kind == (int)eGeoAttribRandomizeGaussian);
        }
    }
    if (const KnobChoicePtr cls = _attributeClass.lock()) {
        if (const KnobStringPtr group = _group.lock()) {
            group->setAllDimensionsEnabled(GeoAttribOps::attributeClassFromIndex(cls->getValue()) != eGeoAttribClassDetail);
        }
        if (const KnobStringPtr id = _idAttribute.lock()) {
            id->setAllDimensionsEnabled(GeoAttribOps::attributeClassFromIndex(cls->getValue()) != eGeoAttribClassDetail);
        }
    }
}

void
GeoAttribRandomize::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoAttribRandomize::knobChanged(KnobI* k,
                                ValueChangedReasonEnum /*reason*/,
                                ViewSpec /*view*/,
                                double /*time*/,
                                bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr distribution = _distribution.lock();
    const KnobChoicePtr cls = _attributeClass.lock();
    if ((distribution && k == distribution.get()) || (cls && k == cls.get())) {
        updateEnabled();

        return true;
    }

    return false;
}

GeoAttribRandomizeParams
GeoAttribRandomize::readParams(double time,
                               ViewSpec view) const
{
    using GeoAttribOps::valueAt;
    GeoAttribRandomizeParams p;
    p.group = valueAt<KnobString, std::string>(_group, p.group, time, view);
    p.attributeClass = GeoAttribOps::attributeClassFromIndex(valueAt<KnobChoice, int>(_attributeClass, 0, time, view));
    p.attribute = valueAt<KnobString, std::string>(_attribute, p.attribute, time, view);
    p.dimensions = valueAt<KnobInt, int>(_dimensions, p.dimensions, time, view);
    p.distribution = (GeoAttribRandomizeDistributionEnum)std::clamp(valueAt<KnobChoice, int>(_distribution, 0, time, view),
                                                                    (int)eGeoAttribRandomizeUniform, (int)eGeoAttribRandomizeOrientation);
    p.minimum = valueAt<KnobDouble, double>(_minimum, p.minimum, time, view);
    p.maximum = valueAt<KnobDouble, double>(_maximum, p.maximum, time, view);
    p.mean = valueAt<KnobDouble, double>(_mean, p.mean, time, view);
    p.deviation = valueAt<KnobDouble, double>(_deviation, p.deviation, time, view);
    p.seed = valueAt<KnobInt, int>(_seed, p.seed, time, view);
    p.idAttribute = valueAt<KnobString, std::string>(_idAttribute, p.idAttribute, time, view);

    return p;
}

StatusEnum
GeoAttribRandomize::renderGeometry(const GeoRenderActionArgs& args,
                                   GeoDetailConstPtr* outputDetail,
                                   std::string* errorMessage)
{
    const GeoAttribRandomizeParams params = readParams(args.time, args.view);

    return renderGeometryFromInput(args, 0, [&params](GeoDetailBuilder& detail, std::string* error) { return geoAttribRandomize(detail, params, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
