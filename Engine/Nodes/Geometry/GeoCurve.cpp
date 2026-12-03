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

#include "GeoCurve.h"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"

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
parseTerm(const std::string& term,
          std::array<double, 3>* out)
{
    std::array<double, 3> v { 0., 0., 0. };
    std::size_t count = 0;
    std::size_t pos = 0;
    while (pos <= term.size()) {
        const std::size_t comma = term.find(',', pos);
        const std::string part = term.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        if (count == 3 || part.empty()) {
            return false;
        }
        char* end = nullptr;
        v[count++] = std::strtod(part.c_str(), &end);
        if (end != part.c_str() + part.size() || !std::isfinite(v[count - 1])) {
            return false;
        }
        if (comma == std::string::npos) {
            break;
        }
        pos = comma + 1;
    }
    if (count < 2) {
        return false;
    }
    *out = v;

    return true;
}
} // anonymous namespace

bool
GeoCurve::parseCoordinates(const std::string& text,
                           std::vector<std::array<double, 3>>* points,
                           std::string* error)
{
    points->clear();
    std::size_t pos = 0;
    while (pos < text.size()) {
        if (std::isspace(static_cast<unsigned char>(text[pos]))) {
            ++pos;
            continue;
        }
        std::size_t end = pos;
        while (end < text.size() && !std::isspace(static_cast<unsigned char>(text[end]))) {
            ++end;
        }
        const std::string term = text.substr(pos, end - pos);
        std::array<double, 3> p;
        if (!parseTerm(term, &p)) {
            if (error) {
                *error = "Cannot read \"" + term + "\" as x,y or x,y,z";
            }
            points->clear();

            return false;
        }
        points->push_back(p);
        pos = end;
    }

    return true;
}

bool
GeoCurve::build(GeoDetailBuilder& builder,
                const GeoCurveParams& params,
                const std::vector<std::array<double, 3>>& points,
                std::string* error)
{
    const std::size_t n = points.size();
    const bool bezier = params.type == eGeoCurveTypeBezier;
    const bool closeLoop = params.type == eGeoCurveTypePolyline && params.close;
    std::string problem;
    if (params.type == eGeoCurveTypePolygon && n < 3) {
        problem = "A polygon needs at least 3 points, got " + std::to_string(n);
    } else if (params.type == eGeoCurveTypePolyline && n < 2) {
        problem = "A polyline needs at least 2 points, got " + std::to_string(n);
    } else if (bezier) {
        if (params.order < kGeoBezierMinOrder || params.order > kGeoBezierMaxOrder) {
            problem = "The Bezier order must be between " + std::to_string(kGeoBezierMinOrder) + " and " + std::to_string(kGeoBezierMaxOrder);
        } else if (!geoBezierVertexCountValid(params.order, params.close, GeoOffset(n))) {
            const std::int32_t step = params.order - 1;
            problem = "A " + std::string(params.close ? "closed" : "open") + " Bezier curve of order " + std::to_string(params.order)
                + " needs " + (params.close ? "a multiple of " + std::to_string(step) : std::to_string(params.order) + " plus a multiple of " + std::to_string(step))
                + " points, got " + std::to_string(n);
        }
    }
    if (!problem.empty()) {
        if (error) {
            *error = problem;
        }

        return false;
    }

    const GeoOffset first = builder.appendPoints(GeoIndex(n));
    std::vector<GeoOffset> ids(n);
    for (std::size_t i = 0; i < n; ++i) {
        ids[i] = first + GeoOffset(i);
        builder.setPointPosition(ids[i], points[i][0], points[i][1], points[i][2]);
    }
    if (closeLoop) {
        ids.push_back(ids.front());
    }
    const std::int32_t count = std::int32_t(ids.size());
    if (bezier) {
        (void)builder.appendBezierCurves(params.order, params.close, std::span<const std::int32_t>(&count, 1), ids);
    } else {
        (void)builder.appendPrimitives(params.type == eGeoCurveTypePolygon ? eGeoPrimitivePolygon : eGeoPrimitivePolyline,
                                       std::span<const std::int32_t>(&count, 1), ids);
    }

    return true;
}

GeoCurve::GeoCurve(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoCurve::~GeoCurve()
{
}

const NodeSpec*
GeoCurve::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoCurve::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobChoicePtr type = createKnob<KnobChoice>(tr("Type").toStdString());
    type->setName(kGeoCurveParamType);
    type->setHintToolTip(tr("The kind of primitive to build.").toStdString());
    std::vector<ChoiceOption> types;
    types.push_back(ChoiceOption("polygon", tr("Polygon").toStdString(), tr("A closed face through the points.").toStdString()));
    types.push_back(ChoiceOption("polyline", tr("Polyline").toStdString(), tr("Straight segments through the points.").toStdString()));
    type->populateChoices(types);
    type->setDefaultValue((int)eGeoCurveTypePolyline);
    type->setAnimationEnabled(false);
    page->addKnob(type);
    _type = type;

    KnobIntPtr order = createKnob<KnobInt>(tr("Order").toStdString());
    order->setName(kGeoCurveParamOrder);
    order->setHintToolTip(tr("The Bezier order: the number of control points per span, 4 for cubic. A span shares "
                             "its end control point with the next one.")
                              .toStdString());
    order->setDefaultValue(kGeoBezierDefaultOrder);
    order->setMinimum(kGeoBezierMinOrder);
    order->setMaximum(kGeoBezierMaxOrder);
    order->setDisplayMinimum(kGeoBezierMinOrder);
    order->setDisplayMaximum(kGeoBezierMaxOrder);
    order->setAnimationEnabled(false);
    page->addKnob(order);
    _order = order;

    KnobBoolPtr close = createKnob<KnobBool>(tr("Close").toStdString());
    close->setName(kGeoCurveParamClose);
    close->setHintToolTip(tr("Joins the last point back to the first. A polygon is always closed.").toStdString());
    close->setDefaultValue(false);
    close->setAnimationEnabled(false);
    page->addKnob(close);
    _close = close;

    KnobStringPtr coordinates = createKnob<KnobString>(tr("Coordinates").toStdString());
    coordinates->setName(kGeoCurveParamCoordinates);
    coordinates->setHintToolTip(tr("The points as \"x,y,z x,y,z ...\"; z is 0 when left out. Ignored while the "
                                   "input is connected, which supplies its points in order.")
                                    .toStdString());
    coordinates->setAnimationEnabled(false);
    page->addKnob(coordinates);
    _coordinates = coordinates;

    updateVisibility();
}

void
GeoCurve::updateVisibility()
{
    const KnobChoicePtr type = _type.lock();
    const KnobIntPtr order = _order.lock();
    const KnobBoolPtr close = _close.lock();
    if (type && order && close) {
        const int t = type->getValue();
        order->setSecret(true);
        close->setSecret(t == (int)eGeoCurveTypePolygon);
    }
}

void
GeoCurve::onKnobsLoaded()
{
    updateVisibility();
}

bool
GeoCurve::knobChanged(KnobI* k,
                      ValueChangedReasonEnum /*reason*/,
                      ViewSpec /*view*/,
                      double /*time*/,
                      bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr type = _type.lock();
    if (type && k == type.get()) {
        updateVisibility();

        return true;
    }

    return false;
}

StatusEnum
GeoCurve::renderGeometry(const GeoRenderActionArgs& args,
                         GeoDetailConstPtr* outputDetail,
                         std::string* errorMessage)
{
    GeoCurveParams params;
    const int type = valueAt<int>(_type, (int)params.type, args.time, args.view);
    if (type < eGeoCurveTypePolygon || type > eGeoCurveTypePolyline) {
        if (errorMessage) {
            *errorMessage = tr("The Type knob holds %1, which is not one of its options: 0 (Polygon) or 1 (Polyline).").arg(type).toStdString();
        }

        return eStatusFailed;
    }
    params.type = (GeoCurveTypeEnum)type;
    params.order = valueAt<int>(_order, params.order, args.time, args.view);
    params.close = valueAt<bool>(_close, params.close, args.time, args.view);
    const std::string text = valueAt<std::string>(_coordinates, std::string(), args.time, args.view);
    const GeoDetailConstPtr input = args.getInputDetail(0);

    return renderGeometryGenerator([&](GeoDetailBuilder& builder, std::string* error) {
        std::vector<std::array<double, 3>> points;
        if (input) {
            for (std::size_t p : geoLiveOffsets(input->pointMap())) {
                points.push_back(input->pointPosition(GeoOffset(p)));
            }
        } else if (!parseCoordinates(text, &points, error)) {
            return eStatusFailed;
        }
        try {
            return build(builder, params, points, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
