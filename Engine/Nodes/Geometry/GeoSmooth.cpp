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

#include "GeoSmooth.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"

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

// Neighbours in compressed rows: those of point p are neighbours[starts[p]] up to neighbours[starts[p + 1]].
struct Neighbours {
    std::vector<std::size_t> starts;
    std::vector<GeoOffset> points;
};

Neighbours
buildNeighbours(const GeoDetail& detail)
{
    std::vector<std::pair<GeoOffset, GeoOffset>> directed;
    geoForEachEdge(detail, [&](const GeoEdge& edge, GeoOffset /*prim*/) {
        directed.emplace_back(edge.p0, edge.p1);
        directed.emplace_back(edge.p1, edge.p0);
    });
    std::sort(directed.begin(), directed.end());
    directed.erase(std::unique(directed.begin(), directed.end()), directed.end());

    Neighbours result;
    result.starts.assign(detail.elementOffsetSize(eGeoAttribClassPoint) + 1, 0);
    for (const auto& pair : directed) {
        ++result.starts[std::size_t(pair.first) + 1];
    }
    for (std::size_t i = 1; i < result.starts.size(); ++i) {
        result.starts[i] += result.starts[i - 1];
    }
    result.points.reserve(directed.size());
    for (const auto& pair : directed) {
        result.points.push_back(pair.second);
    }

    return result;
}

// Points on a polygon edge that one polygon uses, and the ends of polylines that do not loop.
std::vector<char>
boundaryPoints(const GeoDetail& detail)
{
    std::vector<char> boundary(detail.elementOffsetSize(eGeoAttribClassPoint), 0);
    std::vector<GeoEdge> polygonEdges;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoPrimitiveTypeEnum type = detail.primitiveType(prim);
        if (type == eGeoPrimitivePolygon) {
            geoForEachPrimitiveEdge(detail, prim, [&](const GeoEdge& edge) {
                polygonEdges.push_back(edge);
            });
        } else if (type == eGeoPrimitivePolyline) {
            const GeoVertexRange range = detail.primitiveVertices(prim);
            if (range.count >= 2) {
                const GeoOffset head = detail.vertexPoint(range.start);
                const GeoOffset tail = detail.vertexPoint(range.start + range.count - 1);
                if (head != tail) {
                    boundary[std::size_t(head)] = 1;
                    boundary[std::size_t(tail)] = 1;
                }
            }
        }
    });
    std::sort(polygonEdges.begin(), polygonEdges.end());
    for (std::size_t i = 0; i < polygonEdges.size();) {
        std::size_t j = i + 1;
        while (j < polygonEdges.size() && polygonEdges[j] == polygonEdges[i]) {
            ++j;
        }
        if (j - i == 1) {
            boundary[std::size_t(polygonEdges[i].p0)] = 1;
            boundary[std::size_t(polygonEdges[i].p1)] = 1;
        }
        i = j;
    }

    return boundary;
}

// One simultaneous pass: every movable point goes weight of the way to its neighbours' average.
void
relax(const Neighbours& neighbours,
      const std::vector<char>& movable,
      int tuple,
      double weight,
      const std::vector<double>& in,
      std::vector<double>& out)
{
    const std::size_t t = std::size_t(tuple);
    out = in;
    for (std::size_t p = 0; p < movable.size(); ++p) {
        const std::size_t begin = neighbours.starts[p];
        const std::size_t end = neighbours.starts[p + 1];
        if (!movable[p] || begin == end) {
            continue;
        }
        const double inverse = 1. / double(end - begin);
        for (std::size_t c = 0; c < t; ++c) {
            double sum = 0.;
            for (std::size_t k = begin; k < end; ++k) {
                sum += in[std::size_t(neighbours.points[k]) * t + c];
            }
            out[p * t + c] = in[p * t + c] + weight * (sum * inverse - in[p * t + c]);
        }
    }
}
} // anonymous namespace

bool
GeoSmooth::smooth(GeoDetailBuilder& builder,
                  const GeoSmoothParams& params,
                  std::string* error)
{
    const GeoDetail& detail = builder.detail();
    GeoElementMask selected;
    if (!geoSelectElements(detail, eGeoAttribClassPoint, params.group, &selected, error)) {
        return false;
    }
    const std::string name = params.attribute.empty() ? std::string(GeoDetail::kPositionName) : params.attribute;
    const GeoAttribute* source = name == GeoDetail::kPositionName ? &detail.position() : detail.findAttribute(eGeoAttribClassPoint, name);
    if (!source || source->isArray() || (source->storage() != eGeoStorageFloat32 && source->storage() != eGeoStorageFloat64)) {
        if (error) {
            *error = "GeoSmooth: no float point attribute named '" + name + "'";
        }

        return false;
    }
    if (params.iterations <= 0) {
        return true;
    }

    const std::size_t size = detail.elementOffsetSize(eGeoAttribClassPoint);
    const int tuple = source->tupleSize();
    const std::size_t t = std::size_t(tuple);
    const Neighbours neighbours = buildNeighbours(detail);
    const std::vector<char> boundary = params.lockBoundary ? boundaryPoints(detail) : std::vector<char>(size, 0);
    const std::vector<std::size_t> live = geoLiveOffsets(detail.pointMap());

    std::vector<char> movable(size, 0);
    std::vector<double> values(size * t, 0.);
    for (const std::size_t p : live) {
        movable[p] = p < selected.size() && selected[p] && !boundary[p];
        geoReadNumeric(*source, p, std::span<double>(values.data() + p * t, t));
    }

    std::vector<double> scratch;
    for (int i = 0; i < params.iterations; ++i) {
        relax(neighbours, movable, tuple, params.strength, values, scratch);
        values.swap(scratch);
        if (params.method == eGeoSmoothMethodTaubin) {
            relax(neighbours, movable, tuple, params.mu, values, scratch);
            values.swap(scratch);
        }
    }

    GeoAttribute* target = name == GeoDetail::kPositionName ? &builder.positionForWriting() : builder.attributeForWriting(eGeoAttribClassPoint, name);
    for (const std::size_t p : live) {
        if (movable[p]) {
            geoWriteNumeric(*target, p, std::span<const double>(values.data() + p * t, t));
        }
    }

    return true;
}

GeoSmooth::GeoSmooth(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoSmooth::~GeoSmooth()
{
}

const NodeSpec*
GeoSmooth::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoSmooth::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kGeoSmoothParamGroup);
    group->setHintToolTip(tr("The points to smooth: element numbers and ranges (0-10, 0-20:2), group names or globs, "
                             "* for everything, @attribute comparisons, and the prefixes ! (everything the term does not "
                             "select) and ^ (remove the term's elements). Blank means every point. Points outside the "
                             "group stay put and act as boundary for the ones inside.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    KnobStringPtr attribute = createKnob<KnobString>(tr("Attribute").toStdString());
    attribute->setName(kGeoSmoothParamAttribute);
    attribute->setHintToolTip(tr("The float point attribute to smooth. P smooths the shape.").toStdString());
    attribute->setDefaultValue("P");
    attribute->setAnimationEnabled(false);
    page->addKnob(attribute);
    GeoAttribOps::geoOpsAddSeparator(this, page, "attributeSeparator");
    _attribute = attribute;

    KnobChoicePtr method = createKnob<KnobChoice>(tr("Method").toStdString());
    method->setName(kGeoSmoothParamMethod);
    method->setHintToolTip(tr("How the points relax.").toStdString());
    std::vector<ChoiceOption> methods;
    methods.push_back(ChoiceOption("laplacian", tr("Laplacian").toStdString(),
                                   tr("Moves each point toward the average of its neighbours. Shrinks the shape.").toStdString()));
    methods.push_back(ChoiceOption("taubin", tr("Taubin").toStdString(),
                                   tr("Follows each pass with an opposite one (Mu) so the shape keeps its size.").toStdString()));
    method->populateChoices(methods);
    method->setDefaultValue((int)eGeoSmoothMethodTaubin);
    method->setAnimationEnabled(false);
    page->addKnob(method);
    _method = method;

    KnobDoublePtr strength = createKnob<KnobDouble>(tr("Strength").toStdString());
    strength->setName(kGeoSmoothParamStrength);
    strength->setHintToolTip(tr("How far each point moves toward the average of its neighbours in a pass: 0 not at all, 1 all the way.")
                                 .toStdString());
    strength->setDefaultValue(0.5);
    strength->setMinimum(0.);
    strength->setMaximum(1.);
    strength->setDisplayMinimum(0.);
    strength->setDisplayMaximum(1.);
    page->addKnob(strength);
    _strength = strength;

    KnobDoublePtr mu = createKnob<KnobDouble>(tr("Mu").toStdString());
    mu->setName(kGeoSmoothParamMu);
    mu->setHintToolTip(tr("Taubin's second pass: a negative weight that moves points away from the neighbours' average. "
                          "Its size should be a little more than Strength's to cancel the shrinking.")
                           .toStdString());
    mu->setDefaultValue(-0.53);
    mu->setMinimum(-1.);
    mu->setMaximum(0.);
    mu->setDisplayMinimum(-1.);
    mu->setDisplayMaximum(0.);
    page->addKnob(mu);
    _mu = mu;

    KnobIntPtr iterations = createKnob<KnobInt>(tr("Iterations").toStdString());
    iterations->setName(kGeoSmoothParamIterations);
    iterations->setHintToolTip(tr("How many times the smoothing is repeated.").toStdString());
    iterations->setDefaultValue(10);
    iterations->setMinimum(0);
    iterations->setDisplayMinimum(0);
    iterations->setDisplayMaximum(100);
    iterations->setAnimationEnabled(false);
    page->addKnob(iterations);
    _iterations = iterations;

    KnobBoolPtr lock = createKnob<KnobBool>(tr("Lock Boundary").toStdString());
    lock->setName(kGeoSmoothParamLockBoundary);
    lock->setHintToolTip(tr("Keeps the points on open edges fixed: edges only one polygon uses, and the ends of polylines.")
                             .toStdString());
    lock->setDefaultValue(false);
    lock->setAnimationEnabled(false);
    page->addKnob(lock);
    _lockBoundary = lock;

    updateEnabled();
}

void
GeoSmooth::updateEnabled()
{
    const KnobChoicePtr method = _method.lock();
    const KnobDoublePtr mu = _mu.lock();
    if (method && mu) {
        mu->setAllDimensionsEnabled(method->getValue() == (int)eGeoSmoothMethodTaubin);
    }
}

void
GeoSmooth::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoSmooth::knobChanged(KnobI* k,
                       ValueChangedReasonEnum /*reason*/,
                       ViewSpec /*view*/,
                       double /*time*/,
                       bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr method = _method.lock();
    if (method && (k == method.get())) {
        updateEnabled();

        return true;
    }

    return false;
}

StatusEnum
GeoSmooth::renderGeometry(const GeoRenderActionArgs& args,
                          GeoDetailConstPtr* outputDetail,
                          std::string* errorMessage)
{
    GeoSmoothParams p;
    p.group = valueAt<std::string>(_group, p.group, args.time, args.view);
    p.attribute = valueAt<std::string>(_attribute, p.attribute, args.time, args.view);
    const int method = valueAt<int>(_method, (int)p.method, args.time, args.view);
    if (method >= eGeoSmoothMethodLaplacian && method <= eGeoSmoothMethodTaubin) {
        p.method = (GeoSmoothMethodEnum)method;
    }
    p.strength = valueAt<double>(_strength, p.strength, args.time, args.view);
    p.mu = valueAt<double>(_mu, p.mu, args.time, args.view);
    p.iterations = valueAt<int>(_iterations, p.iterations, args.time, args.view);
    p.lockBoundary = valueAt<bool>(_lockBoundary, p.lockBoundary, args.time, args.view);

    return renderGeometryFromInput(args, 0, [&p](GeoDetailBuilder& detail, std::string* error) {
        try {
            return smooth(detail, p, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
