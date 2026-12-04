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

#include "GeoResample.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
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

/** The arc lengths of a curve's new points, both ends included. */
bool
sampleLengths(double length,
              const GeoResampleParams& params,
              std::vector<double>* lengths,
              std::string* error)
{
    double count = 0.;
    bool decidedByLength = false;
    if (params.useMaximumSegmentLength) {
        const double ratio = length / params.maximumSegmentLength;
        const double nearest = std::round(ratio);
        // A curve that is a whole number of maximum lengths long, up to rounding, does not get a sliver of a segment.
        count = std::abs(ratio - nearest) <= 1e-6 * std::max(1., ratio) ? nearest : std::ceil(ratio);
        count = std::max(count, 1.);
        decidedByLength = true;
    }
    if (params.useMaximumSegments) {
        const double cap = double(params.maximumSegments);
        if (!params.useMaximumSegmentLength || cap < count) {
            count = cap;
            decidedByLength = false;
        }
    }
    if (!(count < double(lengths->max_size()))) {
        if (error) {
            *error = "The segment length is too small for the curve";
        }

        return false;
    }

    const std::size_t n = std::size_t(count);
    lengths->clear();
    lengths->reserve(n + 1);
    if (decidedByLength && params.lastSegment == eGeoResampleLastSegmentRemainder) {
        for (std::size_t k = 0; k < n; ++k) {
            lengths->push_back(double(k) * params.maximumSegmentLength);
        }
    } else {
        for (std::size_t k = 0; k < n; ++k) {
            lengths->push_back(length * double(k) / double(n));
        }
    }
    lengths->push_back(length);

    return true;
}
} // anonymous namespace

bool
GeoResample::resample(GeoDetailBuilder& builder,
                      const GeoResampleParams& params,
                      std::string* error)
{
    const auto fail = [error](const char* message) {
        if (error) {
            *error = message;
        }

        return false;
    };
    if (params.useMaximumSegmentLength && !(params.maximumSegmentLength > 0.)) {
        return fail("The maximum segment length must be positive");
    }
    if (params.useMaximumSegments && params.maximumSegments < 1) {
        return fail("The maximum segment count must be at least 1");
    }
    const auto badName = [](bool enabled, const std::string& name) {
        return enabled && (name.empty() || name == GeoDetail::kPositionName);
    };
    if (badName(params.outputCurveU, params.curveUAttribute) || badName(params.outputTangentU, params.tangentUAttribute)) {
        return fail("The output attribute names must not be empty or P");
    }
    if (params.outputCurveU && params.outputTangentU && params.curveUAttribute == params.tangentUAttribute) {
        return fail("The curve U and tangent U attributes need different names");
    }

    GeoElementMask mask(builder.detail().elementOffsetSize(eGeoAttribClassPrimitive), 0);
    if (!geoSelectElements(builder.detail(), eGeoAttribClassPrimitive, params.group, &mask, error)) {
        return false;
    }
    if (!params.useMaximumSegmentLength && !params.useMaximumSegments) {
        return true;
    }

    const GeoDetail source = builder.detail();
    std::vector<GeoSampledCurve> curves;
    std::vector<GeoOffset> removed;
    std::vector<double> lengths;
    bool ok = true;
    source.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (!ok || !isSelected(mask, prim)) {
            return;
        }
        const GeoCurveArc arc(source, prim, params.treatPolygonsAsClosed);
        if (!arc.valid() || !(arc.length() > 0.)) {
            return;
        }
        if (!sampleLengths(arc.length(), params, &lengths, error)) {
            ok = false;

            return;
        }
        GeoSampledCurve curve;
        curve.source = prim;
        curve.closed = arc.wraps();
        curve.samples.reserve(lengths.size());
        for (const double s : lengths) {
            curve.samples.push_back(arc.atLength(s));
        }
        curves.push_back(std::move(curve));
        removed.push_back(prim);
    });
    if (!ok) {
        return false;
    }

    GeoSampledAttributes attributes;
    if (params.outputCurveU) {
        attributes.curveU = params.curveUAttribute;
    }
    if (params.outputTangentU) {
        attributes.tangentU = params.tangentUAttribute;
    }
    geoReplaceWithSampledPolylines(builder, curves, removed, attributes);

    return true;
}

GeoResample::GeoResample(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoResample::~GeoResample()
{
}

const NodeSpec*
GeoResample::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoResample::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kGeoResampleParamGroup);
    group->setHintToolTip(tr("The primitives to resample: element numbers and ranges (0-10, 0-20:2), group names or globs, "
                             "* for everything, @attribute comparisons, and the prefixes ! (everything the term does not "
                             "select) and ^ (remove the term's elements). Blank means every primitive. Primitives that "
                             "are not curves pass through.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    GeoAttribOps::geoOpsAddSeparator(this, page, "segmentsSeparator");
    KnobBoolPtr useLength = createKnob<KnobBool>(tr("Use Maximum Segment Length").toStdString());
    useLength->setName(kGeoResampleParamUseMaximumSegmentLength);
    useLength->setHintToolTip(tr("Limits how long a segment may be. Each curve gets the fewest segments that fit.").toStdString());
    useLength->setDefaultValue(true);
    useLength->setAnimationEnabled(false);
    page->addKnob(useLength);
    _useMaximumSegmentLength = useLength;

    KnobDoublePtr length = createKnob<KnobDouble>(tr("Maximum Segment Length").toStdString());
    length->setName(kGeoResampleParamMaximumSegmentLength);
    length->setHintToolTip(tr("The longest segment, in the length unit of P.").toStdString());
    length->setDefaultValue(0.1);
    length->setMinimum(0.);
    length->setDisplayMinimum(0.);
    length->setDisplayMaximum(10.);
    page->addKnob(length);
    _maximumSegmentLength = length;

    KnobBoolPtr useSegments = createKnob<KnobBool>(tr("Use Maximum Segments").toStdString());
    useSegments->setName(kGeoResampleParamUseMaximumSegments);
    useSegments->setHintToolTip(tr("Limits how many segments a curve gets. On its own it gives every curve exactly that many; "
                                   "together with the maximum segment length the smaller count wins.")
                                    .toStdString());
    useSegments->setDefaultValue(false);
    useSegments->setAnimationEnabled(false);
    page->addKnob(useSegments);
    _useMaximumSegments = useSegments;

    KnobIntPtr segments = createKnob<KnobInt>(tr("Maximum Segments").toStdString());
    segments->setName(kGeoResampleParamMaximumSegments);
    segments->setHintToolTip(tr("The most segments a curve gets.").toStdString());
    segments->setDefaultValue(10);
    segments->setMinimum(1);
    segments->setDisplayMinimum(1);
    segments->setDisplayMaximum(100);
    page->addKnob(segments);
    _maximumSegments = segments;

    GeoAttribOps::geoOpsAddSeparator(this, page, "lastSegmentSeparator");
    KnobChoicePtr last = createKnob<KnobChoice>(tr("Last Segment").toStdString());
    last->setName(kGeoResampleParamLastSegment);
    last->setHintToolTip(tr("What the last segment looks like when the maximum segment length decides the count.").toStdString());
    std::vector<ChoiceOption> lastOptions;
    lastOptions.push_back(ChoiceOption("evenSubdivisions", tr("Even Subdivisions").toStdString(),
                                       tr("Every segment has the same length, at most the maximum.").toStdString()));
    lastOptions.push_back(ChoiceOption("keepRemainder", tr("Keep Remainder").toStdString(),
                                       tr("Every segment is exactly the maximum length except the last, which is what is left.").toStdString()));
    last->populateChoices(lastOptions);
    last->setDefaultValue((int)eGeoResampleLastSegmentEven);
    last->setAnimationEnabled(false);
    page->addKnob(last);
    _lastSegment = last;

    KnobBoolPtr closed = createKnob<KnobBool>(tr("Treat Polygons As Closed").toStdString());
    closed->setName(kGeoResampleParamTreatPolygonsAsClosed);
    closed->setHintToolTip(tr("Resamples a polygon around its whole outline, back to its first point. Off resamples only "
                              "from its first vertex to its last. Polygons come out as polylines either way.")
                               .toStdString());
    closed->setDefaultValue(true);
    closed->setAnimationEnabled(false);
    page->addKnob(closed);
    _treatPolygonsAsClosed = closed;

    const KnobGroupPtr outputAttributesGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Output Attributes"), "outputAttributes", false);
    KnobBoolPtr outputU = createKnob<KnobBool>(tr("Output Curve U").toStdString());
    outputU->setName(kGeoResampleParamOutputCurveU);
    outputU->setHintToolTip(tr("Writes each new point's position along its curve to a float point attribute: 0 at the start, "
                               "1 at the end, in proportion to arc length.")
                                .toStdString());
    outputU->setDefaultValue(false);
    outputU->setAnimationEnabled(false);
    outputAttributesGroup->addKnob(outputU);
    _outputCurveU = outputU;

    KnobStringPtr uName = createKnob<KnobString>(tr("Curve U Attribute").toStdString());
    uName->setName(kGeoResampleParamCurveUAttribute);
    uName->setHintToolTip(tr("The name of the curve U point attribute.").toStdString());
    uName->setDefaultValue("curveu");
    uName->setAnimationEnabled(false);
    outputAttributesGroup->addKnob(uName);
    _curveUAttribute = uName;

    KnobBoolPtr outputTangent = createKnob<KnobBool>(tr("Output Tangent U").toStdString());
    outputTangent->setName(kGeoResampleParamOutputTangentU);
    outputTangent->setHintToolTip(tr("Writes the unit tangent of the curve at each new point to a vector point attribute. "
                                     "On a polyline it is the direction of the segment the point lies on.")
                                      .toStdString());
    outputTangent->setDefaultValue(false);
    outputTangent->setAnimationEnabled(false);
    outputAttributesGroup->addKnob(outputTangent);
    _outputTangentU = outputTangent;

    KnobStringPtr tangentName = createKnob<KnobString>(tr("Tangent U Attribute").toStdString());
    tangentName->setName(kGeoResampleParamTangentUAttribute);
    tangentName->setHintToolTip(tr("The name of the tangent point attribute.").toStdString());
    tangentName->setDefaultValue("tangentu");
    tangentName->setAnimationEnabled(false);
    outputAttributesGroup->addKnob(tangentName);
    _tangentUAttribute = tangentName;

    updateEnabled();
}

void
GeoResample::updateEnabled()
{
    const auto enable = [](const KnobBoolWPtr& toggle, const KnobIWPtr& target) {
        const KnobBoolPtr t = toggle.lock();
        const KnobIPtr k = target.lock();
        if (t && k) {
            k->setAllDimensionsEnabled(t->getValue());
        }
    };
    enable(_useMaximumSegmentLength, _maximumSegmentLength);
    enable(_useMaximumSegmentLength, _lastSegment);
    enable(_useMaximumSegments, _maximumSegments);
    enable(_outputCurveU, _curveUAttribute);
    enable(_outputTangentU, _tangentUAttribute);
}

void
GeoResample::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoResample::knobChanged(KnobI* k,
                         ValueChangedReasonEnum /*reason*/,
                         ViewSpec /*view*/,
                         double /*time*/,
                         bool /*originatedFromMainThread*/)
{
    for (const KnobBoolWPtr& toggle : { _useMaximumSegmentLength, _useMaximumSegments, _outputCurveU, _outputTangentU }) {
        const KnobBoolPtr locked = toggle.lock();
        if (locked && k == locked.get()) {
            updateEnabled();

            return true;
        }
    }

    return false;
}

StatusEnum
GeoResample::renderGeometry(const GeoRenderActionArgs& args,
                            GeoDetailConstPtr* outputDetail,
                            std::string* errorMessage)
{
    GeoResampleParams p;
    p.group = valueAt<std::string>(_group, p.group, args.time, args.view);
    p.useMaximumSegmentLength = valueAt<bool>(_useMaximumSegmentLength, p.useMaximumSegmentLength, args.time, args.view);
    p.maximumSegmentLength = valueAt<double>(_maximumSegmentLength, p.maximumSegmentLength, args.time, args.view);
    p.useMaximumSegments = valueAt<bool>(_useMaximumSegments, p.useMaximumSegments, args.time, args.view);
    p.maximumSegments = valueAt<int>(_maximumSegments, p.maximumSegments, args.time, args.view);
    const int last = valueAt<int>(_lastSegment, (int)p.lastSegment, args.time, args.view);
    if (last >= eGeoResampleLastSegmentEven && last <= eGeoResampleLastSegmentRemainder) {
        p.lastSegment = (GeoResampleLastSegmentEnum)last;
    }
    p.treatPolygonsAsClosed = valueAt<bool>(_treatPolygonsAsClosed, p.treatPolygonsAsClosed, args.time, args.view);
    p.outputCurveU = valueAt<bool>(_outputCurveU, p.outputCurveU, args.time, args.view);
    p.curveUAttribute = valueAt<std::string>(_curveUAttribute, p.curveUAttribute, args.time, args.view);
    p.outputTangentU = valueAt<bool>(_outputTangentU, p.outputTangentU, args.time, args.view);
    p.tangentUAttribute = valueAt<std::string>(_tangentUAttribute, p.tangentUAttribute, args.time, args.view);

    return renderGeometryFromInput(args, 0, [&p](GeoDetailBuilder& detail, std::string* error) {
        try {
            return resample(detail, p, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
