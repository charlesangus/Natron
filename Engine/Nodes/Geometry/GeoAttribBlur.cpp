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

#include "GeoAttribBlur.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPointTree.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {
using GeoAttribOps::Vec3;

constexpr int kMaxIterations = 100000;
constexpr double kMinLength = 1e-12;

// Neighbours of every point offset in compressed rows: row i holds neighbour[start[i] .. start[i + 1]).
struct Neighbours {
    std::vector<std::size_t> start;
    std::vector<std::size_t> point;
    std::vector<double> weight;
    std::vector<double> rowWeight;
};

struct EdgeUse {
    GeoOffset a;
    GeoOffset b;
    bool polygon;
};

double
distanceBetween(const Vec3& a,
                const Vec3& b)
{
    const double x = a[0] - b[0];
    const double y = a[1] - b[1];
    const double z = a[2] - b[2];

    return std::sqrt(x * x + y * y + z * z);
}

double
weightFor(GeoAttribBlurWeightingEnum weighting,
          double length)
{
    return weighting == eGeoAttribBlurEdgeLength ? 1. / std::max(length, kMinLength) : 1.;
}

void
finishRows(const std::vector<std::vector<std::pair<std::size_t, double>>>& rows,
           Neighbours& n)
{
    n.start.assign(rows.size() + 1, 0);
    n.point.clear();
    n.weight.clear();
    n.rowWeight.assign(rows.size(), 0.);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        n.start[i] = n.point.size();
        for (const auto& [j, w] : rows[i]) {
            n.point.push_back(j);
            n.weight.push_back(w);
            n.rowWeight[i] += w;
        }
    }
    n.start[rows.size()] = n.point.size();
}

// The edge neighbours of every point; border[i] is set for points on an open border.
void
connectivityNeighbours(const GeoDetail& detail,
                       GeoAttribBlurWeightingEnum weighting,
                       Neighbours& n,
                       std::vector<char>& border)
{
    const std::size_t pointCount = detail.elementOffsetSize(eGeoAttribClassPoint);
    std::vector<EdgeUse> uses;
    geoForEachEdge(detail, [&](const GeoEdge& edge, GeoOffset prim) {
        uses.push_back({ edge.p0, edge.p1, detail.primitiveType(prim) == eGeoPrimitivePolygon });
    });
    std::sort(uses.begin(), uses.end(), [](const EdgeUse& l, const EdgeUse& r) {
        return std::tie(l.a, l.b) < std::tie(r.a, r.b);
    });

    std::vector<std::vector<std::pair<std::size_t, double>>> rows(pointCount);
    border.assign(pointCount, 0);
    for (std::size_t i = 0; i < uses.size();) {
        std::size_t j = i;
        while (j < uses.size() && uses[j].a == uses[i].a && uses[j].b == uses[i].b) {
            ++j;
        }
        const std::size_t a = (std::size_t)uses[i].a;
        const std::size_t b = (std::size_t)uses[i].b;
        const double w = weightFor(weighting, distanceBetween(detail.pointPosition(uses[i].a), detail.pointPosition(uses[i].b)));
        rows[a].push_back({ b, w });
        rows[b].push_back({ a, w });
        if (j - i == 1 && uses[i].polygon) {
            border[a] = 1;
            border[b] = 1;
        }
        i = j;
    }
    for (std::size_t p = 0; p < pointCount; ++p) {
        if (rows[p].size() == 1) {
            border[p] = 1;
        }
    }
    finishRows(rows, n);
}

void
proximityNeighbours(const GeoDetail& detail,
                    const GeoElementMask& mask,
                    const GeoAttribBlurParams& params,
                    Neighbours& n)
{
    const std::size_t pointCount = detail.elementOffsetSize(eGeoAttribClassPoint);
    std::vector<std::vector<std::pair<std::size_t, double>>> rows(pointCount);
    const std::shared_ptr<const GeoPointTree> tree = detail.pointTree();
    const std::int64_t wanted = std::max(1, params.maxPoints);
    std::vector<GeoIndex> found;
    for (std::size_t o = 0; o < pointCount; ++o) {
        if (!mask[o]) {
            continue;
        }
        const Vec3 p = detail.pointPosition((GeoOffset)o);
        tree->within(p, params.proximityRadius, wanted + 1, found);
        for (const GeoIndex index : found) {
            const GeoOffset other = detail.pointMap().offsetFromIndex(index);
            if ((std::size_t)other == o || (std::int64_t)rows[o].size() >= wanted) {
                continue;
            }
            rows[o].push_back({ (std::size_t)other, weightFor(params.weighting, distanceBetween(p, detail.pointPosition(other))) });
        }
    }
    finishRows(rows, n);
}
} // anonymous namespace

bool
geoAttribBlur(GeoDetailBuilder& builder,
              const GeoAttribBlurParams& params,
              std::string* errorMessage)
{
    auto fail = [errorMessage](const std::string& message) {
        if (errorMessage) {
            *errorMessage = message;
        }

        return false;
    };
    try {
        std::string error;
        GeoElementMask mask;
        if (!geoSelectElements(builder.detail(), eGeoAttribClassPoint, params.group, &mask, &error)) {
            return fail(error);
        }
        std::vector<std::string> names;
        for (std::size_t i = 0; i < builder.detail().attributeCount(eGeoAttribClassPoint); ++i) {
            const std::string& name = builder.detail().attribute(eGeoAttribClassPoint, i).name();
            if (geoNameMatchesPattern(params.attributes, name)) {
                names.push_back(name);
            }
        }
        if (names.empty()) {
            return fail("No point attribute matches \"" + params.attributes + "\".");
        }
        for (const std::string& name : names) {
            if (!GeoAttribOps::requireNumeric(*builder.detail().findAttribute(eGeoAttribClassPoint, name), &error)) {
                return fail(error);
            }
        }

        const int iterations = std::clamp(params.iterations, 0, kMaxIterations);
        const double step = std::clamp(params.stepSize, 0., 1.);
        if (iterations == 0 || step == 0.) {
            return true;
        }

        Neighbours neighbours;
        std::vector<char> border(mask.size(), 0);
        double maxWeight = 0.;
        const bool connectivity = params.mode == eGeoAttribBlurConnectivity;
        if (connectivity) {
            connectivityNeighbours(builder.detail(), params.weighting, neighbours, border);
            maxWeight = neighbours.rowWeight.empty() ? 0. : *std::max_element(neighbours.rowWeight.begin(), neighbours.rowWeight.end());
        } else {
            proximityNeighbours(builder.detail(), mask, params, neighbours);
        }

        GeoElementMask moving = mask;
        for (std::size_t o = 0; o < moving.size(); ++o) {
            const bool hasRow = neighbours.start[o + 1] > neighbours.start[o];
            if (!hasRow || (params.pinBorderPoints && border[o])) {
                moving[o] = 0;
            }
        }
        std::vector<std::size_t> movingOffsets;
        for (std::size_t o = 0; o < moving.size(); ++o) {
            if (moving[o]) {
                movingOffsets.push_back(o);
            }
        }
        if (movingOffsets.empty()) {
            return true;
        }

        std::vector<double> current;
        std::vector<double> next;
        for (const std::string& name : names) {
            GeoAttribute* attribute = GeoAttribOps::writableNumericAttribute(builder, eGeoAttribClassPoint, GeoAttributeDesc { name }, &error);
            if (!attribute) {
                return fail(error);
            }
            const std::size_t tupleSize = (std::size_t)attribute->tupleSize();
            GeoAttribOps::readAll(*attribute, current);
            next = current;
            for (int it = 0; it < iterations; ++it) {
                for (const std::size_t i : movingOffsets) {
                    const double denominator = connectivity ? maxWeight : neighbours.rowWeight[i];
                    if (!(denominator > 0.)) {
                        continue;
                    }
                    for (std::size_t c = 0; c < tupleSize; ++c) {
                        const double self = current[i * tupleSize + c];
                        double sum = 0.;
                        for (std::size_t k = neighbours.start[i]; k < neighbours.start[i + 1]; ++k) {
                            sum += neighbours.weight[k] * (current[neighbours.point[k] * tupleSize + c] - self);
                        }
                        next[i * tupleSize + c] = self + step * sum / denominator;
                    }
                }
                current.swap(next);
            }
            GeoAttribOps::editSelected(*attribute, moving, [&](std::size_t offset, double* tuple) {
                for (std::size_t c = 0; c < tupleSize; ++c) {
                    tuple[c] = current[offset * tupleSize + c];
                }
            });
        }
    } catch (const std::exception& e) {
        return fail(e.what());
    }

    return true;
} // geoAttribBlur

GeoAttribBlur::GeoAttribBlur(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoAttribBlur::~GeoAttribBlur()
{
}

const NodeSpec*
GeoAttribBlur::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoAttribBlur::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoOpsAddStringKnob(this, page, tr("Group"), kGeoAttribBlurParamGroup,
                                 tr("The points that are smoothed: a point group pattern (group names, globs, point numbers, @attr comparisons, "
                                    "! and ^). Points outside it keep their values but still count as neighbours. Empty is every point."),
                                 std::string());
    _attributes = geoOpsAddStringKnob(this, page, tr("Attributes"), kGeoAttribBlurParamAttributes,
                                      tr("The point attributes to smooth. Names are separated by spaces, * and ? are wildcards and a name "
                                         "starting with ^ is left out."),
                                      "Cd");

    geoOpsAddSeparator(this, page, "selectionSeparator");
    std::vector<ChoiceOption> modes;
    modes.push_back(ChoiceOption("connectivity", tr("Connectivity").toStdString(),
                                 tr("Neighbours are the points joined by an edge of a polygon or polyline.").toStdString()));
    modes.push_back(ChoiceOption("proximity", tr("Proximity").toStdString(),
                                 tr("Neighbours are the nearest points within the Proximity Radius.").toStdString()));
    _mode = geoOpsAddChoiceKnob(this, page, tr("Mode"), kGeoAttribBlurParamMode, tr("Where the neighbours come from."), modes, 0);

    std::vector<ChoiceOption> weightings;
    weightings.push_back(ChoiceOption("uniform", tr("Uniform").toStdString(), tr("Every neighbour counts the same.").toStdString()));
    weightings.push_back(ChoiceOption("edgeLength", tr("Edge Length").toStdString(),
                                      tr("Nearer neighbours count more: the weight is the inverse of the distance.").toStdString()));
    _weighting = geoOpsAddChoiceKnob(this, page, tr("Weighting"), kGeoAttribBlurParamWeighting,
                                     tr("How neighbours are weighted."), weightings, 0);
    _iterations = geoOpsAddIntKnob(this, page, tr("Iterations"), kGeoAttribBlurParamIterations,
                                   tr("How many times the smoothing is applied."), 1, 0, kMaxIterations, 50);
    _stepSize = geoOpsAddDoubleKnob(this, page, tr("Step Size"), kGeoAttribBlurParamStepSize,
                                    tr("The fraction of the way to the neighbours' average that each iteration moves a point."),
                                    1, 0.5, 0., 1.);
    _stepSize.lock()->setMinimum(0.);
    _stepSize.lock()->setMaximum(1.);
    _pinBorderPoints = geoOpsAddBoolKnob(this, page, tr("Pin Border Points"), kGeoAttribBlurParamPinBorderPoints,
                                         tr("Keep the values of points on the open border of the polygons, and at the ends of open polylines. "
                                            "Connectivity mode only."),
                                         false);
    geoOpsAddSeparator(this, page, "proximitySeparator");
    _proximityRadius = geoOpsAddDoubleKnob(this, page, tr("Proximity Radius"), kGeoAttribBlurParamProximityRadius,
                                           tr("How far a point may be from another and still count as its neighbour."), 1, 1., 0., 10.);
    _proximityRadius.lock()->setMinimum(0.);
    _maxPoints = geoOpsAddIntKnob(this, page, tr("Max Points"), kGeoAttribBlurParamMaxPoints,
                                  tr("The most neighbours a point averages over, the nearest first."), 8, 1, 100000, 64);

    updateEnabled();
} // GeoAttribBlur::initializeKnobs

void
GeoAttribBlur::updateEnabled()
{
    const KnobChoicePtr mode = _mode.lock();
    const bool connectivity = !mode || mode->getValue() == (int)eGeoAttribBlurConnectivity;
    if (const KnobDoublePtr radius = _proximityRadius.lock()) {
        radius->setAllDimensionsEnabled(!connectivity);
    }
    if (const KnobIntPtr maxPoints = _maxPoints.lock()) {
        maxPoints->setAllDimensionsEnabled(!connectivity);
    }
    if (const KnobBoolPtr pin = _pinBorderPoints.lock()) {
        pin->setAllDimensionsEnabled(connectivity);
    }
}

void
GeoAttribBlur::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoAttribBlur::knobChanged(KnobI* k,
                           ValueChangedReasonEnum /*reason*/,
                           ViewSpec /*view*/,
                           double /*time*/,
                           bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr mode = _mode.lock();
    if (mode && k == mode.get()) {
        updateEnabled();

        return true;
    }

    return false;
}

GeoAttribBlurParams
GeoAttribBlur::readParams(double time,
                          ViewSpec view) const
{
    using GeoAttribOps::valueAt;
    GeoAttribBlurParams p;
    p.group = valueAt<KnobString, std::string>(_group, p.group, time, view);
    p.attributes = valueAt<KnobString, std::string>(_attributes, p.attributes, time, view);
    p.mode = (GeoAttribBlurModeEnum)std::clamp(valueAt<KnobChoice, int>(_mode, 0, time, view), (int)eGeoAttribBlurConnectivity, (int)eGeoAttribBlurProximity);
    p.iterations = valueAt<KnobInt, int>(_iterations, p.iterations, time, view);
    p.stepSize = valueAt<KnobDouble, double>(_stepSize, p.stepSize, time, view);
    p.proximityRadius = valueAt<KnobDouble, double>(_proximityRadius, p.proximityRadius, time, view);
    p.maxPoints = valueAt<KnobInt, int>(_maxPoints, p.maxPoints, time, view);
    p.pinBorderPoints = valueAt<KnobBool, bool>(_pinBorderPoints, p.pinBorderPoints, time, view);
    p.weighting = (GeoAttribBlurWeightingEnum)std::clamp(valueAt<KnobChoice, int>(_weighting, 0, time, view), (int)eGeoAttribBlurUniform, (int)eGeoAttribBlurEdgeLength);

    return p;
}

StatusEnum
GeoAttribBlur::renderGeometry(const GeoRenderActionArgs& args,
                              GeoDetailConstPtr* outputDetail,
                              std::string* errorMessage)
{
    const GeoAttribBlurParams params = readParams(args.time, args.view);

    return renderGeometryFromInput(args, 0, [&params](GeoDetailBuilder& detail, std::string* error) { return geoAttribBlur(detail, params, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
