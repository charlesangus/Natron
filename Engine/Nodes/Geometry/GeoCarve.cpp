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

#include "GeoCarve.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoCurveArc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {

template <typename T>
T
valueAt(const std::weak_ptr<Knob<T>>& knob,
        T fallback,
        double time,
        ViewSpec view)
{
    if (const std::shared_ptr<Knob<T>> locked = knob.lock()) {
        return locked->getValueAtTime(time, 0, view);
    }

    return fallback;
}

bool
isSelected(const GeoElementMask& mask,
           GeoOffset prim)
{
    return std::size_t(prim) < mask.size() && mask[std::size_t(prim)];
}

bool
parseBreakPoints(const std::string& text,
                 std::vector<double>* values,
                 std::string* error)
{
    values->clear();
    std::size_t i = 0;
    while (i < text.size()) {
        if (text[i] == ' ' || text[i] == ',' || text[i] == '\t' || text[i] == '\n') {
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < text.size() && text[end] != ' ' && text[end] != ',' && text[end] != '\t' && text[end] != '\n') {
            ++end;
        }
        const std::string token = text.substr(i, end - i);
        char* parsedEnd = nullptr;
        const double value = std::strtod(token.c_str(), &parsedEnd);
        if (parsedEnd != token.c_str() + token.size() || !std::isfinite(value)) {
            if (error) {
                *error = "Break Points: '" + token + "' is not a number";
            }

            return false;
        }
        values->push_back(value);
        i = end;
    }

    return true;
}

struct Interval {
    double lo;
    double hi;
};

/**
 * Samples of the part of the curve between arc lengths @p from and @p to, which may run past
 * the curve's length when it wraps around the start.
 */
std::vector<GeoCurveSample>
samplePiece(const GeoCurveArc& arc,
            double from,
            double to)
{
    const double length = arc.length();
    std::vector<GeoCurveSample> samples;
    std::vector<double> breaks;
    const auto addRange = [&](double r0, double r1, bool skipFirst) {
        const double u0 = arc.parameterAtLength(r0);
        const double u1 = arc.parameterAtLength(r1);
        breaks.clear();
        arc.interiorBreaks(u0, u1, breaks);
        if (!skipFirst) {
            samples.push_back(arc.atParameter(u0));
        }
        for (const double u : breaks) {
            samples.push_back(arc.atParameter(u));
        }
        samples.push_back(arc.atParameter(u1));
    };
    if (to <= length) {
        addRange(from, to, false);
    } else if (from >= length) {
        addRange(from - length, to - length, false);
    } else {
        addRange(from, length, false);
        if (to - length > 0.) {
            addRange(0., to - length, true);
        }
    }

    return samples;
}
} // anonymous namespace

bool
GeoCarve::carve(GeoDetailBuilder& builder,
                const GeoCarveParams& params,
                std::string* error)
{
    std::vector<double> breakValues;
    if (!parseBreakPoints(params.breakPoints, &breakValues, error)) {
        return false;
    }
    GeoElementMask mask(builder.detail().elementOffsetSize(eGeoAttribClassPrimitive), 0);
    if (!geoSelectElements(builder.detail(), eGeoAttribClassPrimitive, params.group, &mask, error)) {
        return false;
    }

    const GeoDetail source = builder.detail();
    std::vector<GeoSampledCurve> curves;
    std::vector<GeoOffset> removed;
    source.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (!isSelected(mask, prim)) {
            return;
        }
        const GeoCurveArc arc(source, prim, params.treatPolygonsAsClosed);
        const double length = arc.length();
        if (!arc.valid() || !(length > 0.)) {
            return;
        }
        const double eps = 1e-9 * length;
        const bool wraps = arc.wraps();
        const auto toLength = [&](double u) {
            return std::clamp(params.domain == eGeoCarveDomainNormalized ? u * length : arc.lengthAtParameter(u), 0., length);
        };

        const double first = params.useFirstU ? toLength(params.firstU) : 0.;
        const double second = params.useSecondU ? toLength(params.secondU) : length;
        double insideLo = first;
        double insideHi = second;
        if (wraps) {
            insideHi = second >= first ? second : second + length;
        } else {
            insideLo = std::min(first, second);
            insideHi = std::max(first, second);
        }

        std::vector<Interval> kept;
        if (params.operation == eGeoCarveOperationExtract) {
            kept.push_back({ insideLo, insideHi });
        } else if (wraps) {
            kept.push_back({ insideHi, insideLo + length });
        } else {
            kept.push_back({ 0., insideLo });
            kept.push_back({ insideHi, length });
        }
        kept.erase(std::remove_if(kept.begin(), kept.end(), [eps](const Interval& i) { return !(i.hi - i.lo > eps); }), kept.end());

        std::vector<double> breaks;
        for (const double value : breakValues) {
            const double s = toLength(value);
            if (wraps ? s < length - eps : (s > eps && s < length - eps)) {
                breaks.push_back(s);
            }
        }
        std::sort(breaks.begin(), breaks.end());

        const bool wholeCurve = kept.size() == 1 && (wraps ? kept[0].hi - kept[0].lo >= length - eps : kept[0].lo <= eps && kept[0].hi >= length - eps);
        if (wholeCurve && breaks.empty()) {
            return;
        }
        if (wholeCurve && wraps) {
            kept[0] = { breaks.front(), breaks.front() + length };
        }

        removed.push_back(prim);
        for (const Interval& interval : kept) {
            std::vector<double> cuts;
            for (const double b : breaks) {
                for (const double candidate : { b, b + length }) {
                    if (candidate > interval.lo + eps && candidate < interval.hi - eps && (wraps || candidate < length)) {
                        cuts.push_back(candidate);
                    }
                }
            }
            std::sort(cuts.begin(), cuts.end());
            cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());

            double start = interval.lo;
            cuts.push_back(interval.hi);
            for (const double stop : cuts) {
                GeoSampledCurve curve;
                curve.source = prim;
                curve.samples = samplePiece(arc, start, stop);
                if (curve.samples.size() >= 2) {
                    curves.push_back(std::move(curve));
                }
                start = stop;
            }
        }
    });

    geoReplaceWithSampledPolylines(builder, curves, removed, GeoSampledAttributes());

    return true;
}

GeoCarve::GeoCarve(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoCarve::~GeoCarve()
{
}

const NodeSpec*
GeoCarve::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoCarve::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kGeoCarveParamGroup);
    group->setHintToolTip(tr("The primitives to carve: element numbers and ranges (0-10, 0-20:2), group names or globs, "
                             "* for everything, @attribute comparisons, and the prefixes ! (everything the term does not "
                             "select) and ^ (remove the term's elements). Blank means every primitive. Primitives that "
                             "are not curves pass through.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    GeoAttribOps::geoOpsAddSeparator(this, page, "rangeSeparator");
    KnobChoicePtr domain = createKnob<KnobChoice>(tr("Domain").toStdString());
    domain->setName(kGeoCarveParamDomain);
    domain->setHintToolTip(tr("What U measures.").toStdString());
    std::vector<ChoiceOption> domains;
    domains.push_back(ChoiceOption("normalizedArcLength", tr("Normalized Arc Length").toStdString(),
                                   tr("0 is the start of the curve and 1 its end, in proportion to the distance along it.").toStdString()));
    domains.push_back(ChoiceOption("parametric", tr("Parametric").toStdString(),
                                   tr("The curve's own parameter: the number of segments from the start of a polygon or polyline, "
                                      "the number of spans from the start of a Bezier curve.")
                                       .toStdString()));
    domain->populateChoices(domains);
    domain->setDefaultValue((int)eGeoCarveDomainNormalized);
    domain->setAnimationEnabled(false);
    page->addKnob(domain);
    _domain = domain;

    KnobBoolPtr useFirst = createKnob<KnobBool>(tr("Use First U").toStdString());
    useFirst->setName(kGeoCarveParamUseFirstU);
    useFirst->setHintToolTip(tr("Bounds the carve at First U. Off, the carve starts at the start of the curve.").toStdString());
    useFirst->setDefaultValue(true);
    useFirst->setAnimationEnabled(false);
    page->addKnob(useFirst);
    _useFirstU = useFirst;

    KnobDoublePtr first = createKnob<KnobDouble>(tr("First U").toStdString());
    first->setName(kGeoCarveParamFirstU);
    first->setHintToolTip(tr("Where the carved part starts, in the units of Domain. Values past the curve are clamped to its ends.")
                              .toStdString());
    first->setDefaultValue(0.);
    first->setDisplayMinimum(0.);
    first->setDisplayMaximum(1.);
    page->addKnob(first);
    _firstU = first;

    KnobBoolPtr useSecond = createKnob<KnobBool>(tr("Use Second U").toStdString());
    useSecond->setName(kGeoCarveParamUseSecondU);
    useSecond->setHintToolTip(tr("Bounds the carve at Second U. Off, the carve runs to the end of the curve.").toStdString());
    useSecond->setDefaultValue(true);
    useSecond->setAnimationEnabled(false);
    page->addKnob(useSecond);
    _useSecondU = useSecond;

    KnobDoublePtr second = createKnob<KnobDouble>(tr("Second U").toStdString());
    second->setName(kGeoCarveParamSecondU);
    second->setHintToolTip(tr("Where the carved part ends, in the units of Domain. On a closed curve a value below First U "
                              "carries the carved part through the start of the curve.")
                               .toStdString());
    second->setDefaultValue(1.);
    second->setDisplayMinimum(0.);
    second->setDisplayMaximum(1.);
    page->addKnob(second);
    _secondU = second;

    GeoAttribOps::geoOpsAddSeparator(this, page, "operationSeparator");
    KnobChoicePtr operation = createKnob<KnobChoice>(tr("Operation").toStdString());
    operation->setName(kGeoCarveParamOperation);
    operation->setHintToolTip(tr("Which part of the curve to keep.").toStdString());
    std::vector<ChoiceOption> operations;
    operations.push_back(ChoiceOption("extract", tr("Extract").toStdString(),
                                      tr("Keeps the part between First U and Second U.").toStdString()));
    operations.push_back(ChoiceOption("cut", tr("Cut").toStdString(),
                                      tr("Keeps everything outside that part, which can leave two curves.").toStdString()));
    operation->populateChoices(operations);
    operation->setDefaultValue((int)eGeoCarveOperationExtract);
    operation->setAnimationEnabled(false);
    page->addKnob(operation);
    _operation = operation;

    KnobStringPtr breaks = createKnob<KnobString>(tr("Break Points").toStdString());
    breaks->setName(kGeoCarveParamBreakPoints);
    breaks->setHintToolTip(tr("U values, in the units of Domain and separated by spaces or commas, at which the result is split "
                              "into separate curves. Each curve is split at the break points it contains.")
                               .toStdString());
    breaks->setAnimationEnabled(false);
    page->addKnob(breaks);
    _breakPoints = breaks;

    KnobBoolPtr closed = createKnob<KnobBool>(tr("Treat Polygons As Closed").toStdString());
    closed->setName(kGeoCarveParamTreatPolygonsAsClosed);
    closed->setHintToolTip(tr("Carves a polygon around its whole outline, back to its first point. Off carves only from "
                              "its first vertex to its last. Polygons come out as polylines either way.")
                               .toStdString());
    closed->setDefaultValue(true);
    closed->setAnimationEnabled(false);
    page->addKnob(closed);
    _treatPolygonsAsClosed = closed;

    updateEnabled();
}

void
GeoCarve::updateEnabled()
{
    const KnobBoolPtr useFirst = _useFirstU.lock();
    const KnobDoublePtr first = _firstU.lock();
    if (useFirst && first) {
        first->setAllDimensionsEnabled(useFirst->getValue());
    }
    const KnobBoolPtr useSecond = _useSecondU.lock();
    const KnobDoublePtr second = _secondU.lock();
    if (useSecond && second) {
        second->setAllDimensionsEnabled(useSecond->getValue());
    }
}

void
GeoCarve::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoCarve::knobChanged(KnobI* k,
                      ValueChangedReasonEnum /*reason*/,
                      ViewSpec /*view*/,
                      double /*time*/,
                      bool /*originatedFromMainThread*/)
{
    const KnobBoolPtr useFirst = _useFirstU.lock();
    const KnobBoolPtr useSecond = _useSecondU.lock();
    if ((useFirst && k == useFirst.get()) || (useSecond && k == useSecond.get())) {
        updateEnabled();

        return true;
    }

    return false;
}

StatusEnum
GeoCarve::renderGeometry(const GeoRenderActionArgs& args,
                         GeoDetailConstPtr* outputDetail,
                         std::string* errorMessage)
{
    GeoCarveParams p;
    p.group = valueAt<std::string>(_group, p.group, args.time, args.view);
    p.useFirstU = valueAt<bool>(_useFirstU, p.useFirstU, args.time, args.view);
    p.firstU = valueAt<double>(_firstU, p.firstU, args.time, args.view);
    p.useSecondU = valueAt<bool>(_useSecondU, p.useSecondU, args.time, args.view);
    p.secondU = valueAt<double>(_secondU, p.secondU, args.time, args.view);
    const int domain = valueAt<int>(_domain, (int)p.domain, args.time, args.view);
    if (domain >= eGeoCarveDomainNormalized && domain <= eGeoCarveDomainParametric) {
        p.domain = (GeoCarveDomainEnum)domain;
    }
    const int operation = valueAt<int>(_operation, (int)p.operation, args.time, args.view);
    if (operation >= eGeoCarveOperationExtract && operation <= eGeoCarveOperationCut) {
        p.operation = (GeoCarveOperationEnum)operation;
    }
    p.breakPoints = valueAt<std::string>(_breakPoints, p.breakPoints, args.time, args.view);
    p.treatPolygonsAsClosed = valueAt<bool>(_treatPolygonsAsClosed, p.treatPolygonsAsClosed, args.time, args.view);

    return renderGeometryFromInput(args, 0, [&p](GeoDetailBuilder& detail, std::string* error) {
        try {
            return carve(detail, p, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
