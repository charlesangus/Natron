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

#include "GeoConvert.h"

#include <exception>
#include <stdexcept>
#include <string>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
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
hasBezierCurves(const GeoDetail& detail)
{
    bool any = false;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        any = any || detail.primitiveType(prim) == eGeoPrimitiveBezierCurve;
    });

    return any;
}
} // anonymous namespace

bool
GeoConvert::convert(GeoDetailBuilder& builder,
                    const GeoConvertParams& params,
                    std::string* error)
{
    GeoElementMask selected;
    if (!geoSelectElements(builder.detail(), eGeoAttribClassPrimitive, params.group, &selected, error)) {
        return false;
    }
    try {
        if (params.direction == eGeoConvertBezierToPolyline) {
            geoBezierToPolylines(builder, &selected, params.sampling);
        } else {
            geoPolylinesToBezier(builder, &selected);
        }
    } catch (const std::invalid_argument& e) {
        if (error) {
            *error = e.what();
        }

        return false;
    }

    return true;
}

GeoConvert::GeoConvert(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoConvert::~GeoConvert()
{
}

const NodeSpec*
GeoConvert::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoConvert::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kGeoConvertParamGroup);
    group->setHintToolTip(tr("The curves to convert, as a primitive group pattern: numbers and ranges "
                             "(0-10, 0-20:2), group names, @attribute comparisons, ^ to remove from the "
                             "selection and ! to invert a term. Empty for every curve.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;
    GeoAttribOps::geoOpsAddSeparator(this, page, "groupSeparator");

    KnobChoicePtr convert = createKnob<KnobChoice>(tr("Convert").toStdString());
    convert->setName(kGeoConvertParamConvert);
    convert->setHintToolTip(tr("Which curves become which.").toStdString());
    std::vector<ChoiceOption> directions;
    directions.push_back(ChoiceOption("bezierToPolyline", tr("Bezier To Polyline").toStdString(),
                                      tr("Replace Bezier curves with polylines of points on the curve.").toStdString()));
    convert->populateChoices(directions);
    convert->setDefaultValue((int)eGeoConvertBezierToPolyline);
    convert->setAnimationEnabled(false);
    page->addKnob(convert);
    _convert = convert;

    KnobChoicePtr sampling = createKnob<KnobChoice>(tr("Sampling").toStdString());
    sampling->setName(kGeoConvertParamSampling);
    sampling->setHintToolTip(tr("How a Bezier curve is cut into segments.").toStdString());
    std::vector<ChoiceOption> modes;
    modes.push_back(ChoiceOption("segmentsPerSpan", tr("Segments Per Span").toStdString(),
                                 tr("The same number of segments in every span of the curve.").toStdString()));
    modes.push_back(ChoiceOption("segmentLength", tr("Segment Length").toStdString(),
                                 tr("As many equal steps in each span as fit the segment length.").toStdString()));
    sampling->populateChoices(modes);
    sampling->setDefaultValue((int)eGeoCurveSamplingSegmentsPerSpan);
    sampling->setAnimationEnabled(false);
    page->addKnob(sampling);
    _sampling = sampling;

    KnobIntPtr segments = createKnob<KnobInt>(tr("Segments Per Span").toStdString());
    segments->setName(kGeoConvertParamSegmentsPerSpan);
    segments->setHintToolTip(tr("The number of polyline segments in each span of a Bezier curve.").toStdString());
    segments->setDefaultValue(kGeoDefaultCurveLod);
    segments->setMinimum(1);
    segments->setDisplayMinimum(1);
    segments->setDisplayMaximum(100);
    segments->setAnimationEnabled(false);
    page->addKnob(segments);
    _segmentsPerSpan = segments;

    KnobDoublePtr length = createKnob<KnobDouble>(tr("Segment Length").toStdString());
    length->setName(kGeoConvertParamSegmentLength);
    length->setHintToolTip(tr("The target length of a polyline segment, in scene units.").toStdString());
    length->setDefaultValue(0.1);
    length->setMinimum(1e-6);
    length->setDisplayMinimum(0.001);
    length->setDisplayMaximum(10.);
    page->addKnob(length);
    _segmentLength = length;

    updateVisibility();
}

void
GeoConvert::updateVisibility()
{
    const KnobChoicePtr sampling = _sampling.lock();
    const KnobIntPtr segments = _segmentsPerSpan.lock();
    const KnobDoublePtr length = _segmentLength.lock();
    if (!sampling || !segments || !length) {
        return;
    }
    const bool perSpan = sampling->getValue() == (int)eGeoCurveSamplingSegmentsPerSpan;
    segments->setSecret(!perSpan);
    length->setSecret(perSpan);
}

void
GeoConvert::onKnobsLoaded()
{
    updateVisibility();
}

bool
GeoConvert::knobChanged(KnobI* k,
                        ValueChangedReasonEnum /*reason*/,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr sampling = _sampling.lock();
    if (sampling && k == sampling.get()) {
        updateVisibility();

        return true;
    }

    return false;
}

StatusEnum
GeoConvert::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    GeoConvertParams params;
    params.group = valueAt<std::string>(_group, params.group, args.time, args.view);
    const int direction = valueAt<int>(_convert, (int)params.direction, args.time, args.view);
    if (direction != eGeoConvertBezierToPolyline) {
        if (errorMessage) {
            *errorMessage = tr("The Convert knob holds %1, which is not one of its options: 0 (Bezier To Polyline).").arg(direction).toStdString();
        }

        return eStatusFailed;
    }
    const int mode = valueAt<int>(_sampling, (int)params.sampling.mode, args.time, args.view);
    if (mode >= eGeoCurveSamplingSegmentsPerSpan && mode <= eGeoCurveSamplingSegmentLength) {
        params.sampling.mode = (GeoCurveSamplingEnum)mode;
    }
    params.sampling.segmentsPerSpan = valueAt<int>(_segmentsPerSpan, params.sampling.segmentsPerSpan, args.time, args.view);
    params.sampling.segmentLength = valueAt<double>(_segmentLength, params.sampling.segmentLength, args.time, args.view);

    std::string info;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&params, &info](GeoDetailBuilder& detail, std::string* error) {
        if (!hasBezierCurves(detail.detail())) {
            info = "The input has no Bezier curves, so the geometry passes through unchanged.";
        }
        try {
            return convert(detail, params, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
    if (status == eStatusOK) {
        if (info.empty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeInfo, info);
        }
    }

    return status;
}

NATRON_NAMESPACE_EXIT
