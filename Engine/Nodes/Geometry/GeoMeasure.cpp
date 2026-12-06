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

#include "GeoMeasure.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoConnectivity.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {
using GeoAttribOps::Vec3;

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegenerateArea = 1e-300;

Vec3
sub(const Vec3& a,
    const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

double
dot(const Vec3& a,
    const Vec3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec3
cross(const Vec3& a,
      const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

double
length(const Vec3& a)
{
    return std::sqrt(dot(a, a));
}

typedef std::vector<Vec3> Positions;

std::vector<GeoOffset>
primitivePoints(const GeoDetail& detail,
                GeoOffset prim)
{
    const GeoVertexRange range = detail.primitiveVertices(prim);
    std::vector<GeoOffset> points;
    points.reserve((std::size_t)std::max<GeoOffset>(range.count, 0));
    for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
        points.push_back(detail.vertexPoint(v));
    }

    return points;
}

double
primitiveMeasure(const GeoDetail& detail,
                 const Positions& positions,
                 GeoOffset prim,
                 GeoMeasureKindEnum measure)
{
    const GeoPrimitiveTypeEnum type = detail.primitiveType(prim);
    if (type != eGeoPrimitivePolygon && type != eGeoPrimitivePolyline) {
        return 0.;
    }
    const std::vector<GeoOffset> points = primitivePoints(detail, prim);
    const std::size_t n = points.size();
    if (measure == eGeoMeasurePerimeter) {
        double total = 0.;
        geoForEachPrimitiveEdge(detail, prim, [&](const GeoEdge& edge) {
            total += length(sub(positions[(std::size_t)edge.p0], positions[(std::size_t)edge.p1]));
        });

        return total;
    }
    if (type != eGeoPrimitivePolygon || n < 3) {
        return 0.;
    }
    if (measure == eGeoMeasureArea) {
        Vec3 sum = { 0., 0., 0. };
        for (std::size_t i = 0; i < n; ++i) {
            const Vec3 c = cross(positions[(std::size_t)points[i]], positions[(std::size_t)points[(i + 1) % n]]);
            for (std::size_t k = 0; k < 3; ++k) {
                sum[k] += c[k];
            }
        }

        return 0.5 * length(sum);
    }
    double volume = 0.;
    const Vec3& a = positions[(std::size_t)points[0]];
    for (std::size_t i = 1; i + 1 < n; ++i) {
        volume += dot(a, cross(positions[(std::size_t)points[i]], positions[(std::size_t)points[i + 1]])) / 6.;
    }

    return volume;
}

// Per-point sums over the fan triangles of every live polygon.
struct SurfaceFields {
    std::vector<double> mixedArea;
    std::vector<double> angleSum;
    std::vector<Vec3> normal;
    std::vector<Vec3> laplacianOfPosition;
    std::vector<double> laplacianOfField;
    std::vector<Vec3> gradient;
    std::vector<double> gradientWeight;
    std::vector<char> border;
};

void
markBorder(const GeoDetail& detail,
           SurfaceFields& f)
{
    std::vector<std::pair<GeoOffset, GeoOffset>> uses;
    geoForEachEdge(detail, [&](const GeoEdge& edge, GeoOffset prim) {
        if (detail.primitiveType(prim) == eGeoPrimitivePolygon) {
            uses.emplace_back(edge.p0, edge.p1);
        }
    });
    std::sort(uses.begin(), uses.end());
    for (std::size_t i = 0; i < uses.size();) {
        std::size_t j = i;
        while (j < uses.size() && uses[j] == uses[i]) {
            ++j;
        }
        if (j - i == 1) {
            f.border[(std::size_t)uses[i].first] = 1;
            f.border[(std::size_t)uses[i].second] = 1;
        }
        i = j;
    }
}

void
analyseSurface(const GeoDetail& detail,
               const Positions& positions,
               const std::vector<double>* field,
               SurfaceFields& f)
{
    const std::size_t size = positions.size();
    f.mixedArea.assign(size, 0.);
    f.angleSum.assign(size, 0.);
    f.normal.assign(size, Vec3 { 0., 0., 0. });
    f.laplacianOfPosition.assign(size, Vec3 { 0., 0., 0. });
    f.laplacianOfField.assign(field ? size : 0, 0.);
    f.gradient.assign(field ? size : 0, Vec3 { 0., 0., 0. });
    f.gradientWeight.assign(field ? size : 0, 0.);
    f.border.assign(size, 0);
    markBorder(detail, f);

    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) != eGeoPrimitivePolygon) {
            return;
        }
        const std::vector<GeoOffset> points = primitivePoints(detail, prim);
        for (std::size_t t = 1; t + 1 < points.size(); ++t) {
            const std::size_t idx[3] = { (std::size_t)points[0], (std::size_t)points[t], (std::size_t)points[t + 1] };
            const Vec3 x[3] = { positions[idx[0]], positions[idx[1]], positions[idx[2]] };
            const Vec3 n = cross(sub(x[1], x[0]), sub(x[2], x[0]));
            const double twiceArea = length(n);
            if (!(twiceArea > kDegenerateArea)) {
                continue;
            }
            const double area = 0.5 * twiceArea;
            double dots[3];
            double cots[3];
            for (int i = 0; i < 3; ++i) {
                const int j = (i + 1) % 3;
                const int k = (i + 2) % 3;
                dots[i] = dot(sub(x[j], x[i]), sub(x[k], x[i]));
                cots[i] = dots[i] / twiceArea;
                f.angleSum[idx[i]] += std::atan2(twiceArea, dots[i]);
                for (std::size_t c = 0; c < 3; ++c) {
                    f.normal[idx[i]][c] += 0.5 * n[c];
                }
            }
            const bool obtuse = dots[0] < 0. || dots[1] < 0. || dots[2] < 0.;
            for (int i = 0; i < 3; ++i) {
                const int j = (i + 1) % 3;
                const int k = (i + 2) % 3;
                if (!obtuse) {
                    const Vec3 ij = sub(x[j], x[i]);
                    const Vec3 ik = sub(x[k], x[i]);
                    f.mixedArea[idx[i]] += (cots[k] * dot(ij, ij) + cots[j] * dot(ik, ik)) / 8.;
                } else {
                    f.mixedArea[idx[i]] += dots[i] < 0. ? area / 2. : area / 4.;
                }
                // The edge opposite corner i joins corners j and k with weight cot(i).
                const Vec3 jk = sub(x[k], x[j]);
                for (std::size_t c = 0; c < 3; ++c) {
                    f.laplacianOfPosition[idx[j]][c] += cots[i] * jk[c];
                    f.laplacianOfPosition[idx[k]][c] -= cots[i] * jk[c];
                }
                if (field) {
                    const double diff = (*field)[idx[k]] - (*field)[idx[j]];
                    f.laplacianOfField[idx[j]] += cots[i] * diff;
                    f.laplacianOfField[idx[k]] -= cots[i] * diff;
                }
            }
            if (field) {
                Vec3 g = { 0., 0., 0. };
                for (int i = 0; i < 3; ++i) {
                    const int j = (i + 1) % 3;
                    const int k = (i + 2) % 3;
                    const Vec3 opposite = sub(x[k], x[j]);
                    const Vec3 c = cross(n, opposite);
                    for (std::size_t a = 0; a < 3; ++a) {
                        g[a] += (*field)[idx[i]] * c[a] / (twiceArea * twiceArea);
                    }
                }
                for (int i = 0; i < 3; ++i) {
                    for (std::size_t a = 0; a < 3; ++a) {
                        f.gradient[idx[i]][a] += area * g[a];
                    }
                    f.gradientWeight[idx[i]] += area;
                }
            }
        }
    });
}

// The curvature of one point from its sums; 0 for a point no polygon reaches.
double
curvatureAt(const SurfaceFields& f,
            std::size_t p,
            GeoMeasureCurvatureEnum type)
{
    const double area = f.mixedArea[p];
    if (!(area > kDegenerateArea)) {
        return 0.;
    }
    const double gaussian = ((f.border[p] ? 1. : 2.) * kPi - f.angleSum[p]) / area;
    if (type == eGeoMeasureCurvatureGaussian) {
        return gaussian;
    }
    Vec3 laplacian = f.laplacianOfPosition[p];
    for (std::size_t c = 0; c < 3; ++c) {
        laplacian[c] /= 2. * area;
    }
    const double normalLength = length(f.normal[p]);
    const double mean = normalLength > kDegenerateArea ? -0.5 * dot(laplacian, f.normal[p]) / normalLength : 0.5 * length(laplacian);
    switch (type) {
    case eGeoMeasureCurvatureMean:
        return mean;
    case eGeoMeasureCurvatureCurvedness:
        return std::sqrt(std::max(2. * mean * mean - gaussian, 0.));
    case eGeoMeasureCurvatureMinPrincipal:
        return mean - std::sqrt(std::max(mean * mean - gaussian, 0.));
    case eGeoMeasureCurvatureMaxPrincipal:
        return mean + std::sqrt(std::max(mean * mean - gaussian, 0.));
    case eGeoMeasureCurvatureGaussian:
        break;
    }

    return gaussian;
}

bool
pieceKeys(const GeoDetail& detail,
          GeoAttribClassEnum cls,
          const std::string& attributeName,
          std::vector<std::int32_t>& keys,
          std::int32_t& count,
          std::string* error)
{
    if (attributeName.empty()) {
        const GeoConnectivity connectivity = cls == eGeoAttribClassPoint ? geoPointConnectivity(detail) : geoPrimitiveConnectivity(detail);
        keys = connectivity.labels;
        count = connectivity.count;

        return true;
    }
    std::string base;
    int component = 0;
    if (!geoParseAttribComponent(attributeName, &base, &component)) {
        *error = "The piece attribute \"" + attributeName + "\" is not a valid attribute reference.";

        return false;
    }
    const GeoAttribute* attribute = detail.findAttribute(cls, base);
    if (!attribute) {
        *error = "The piece attribute \"" + base + "\" does not exist.";

        return false;
    }
    if (attribute->isArray() || component >= attribute->tupleSize()) {
        *error = "The piece attribute \"" + attributeName + "\" has no such single value.";

        return false;
    }
    if (attribute->storage() != eGeoStorageString && !GeoAttribOps::requireNumeric(*attribute, nullptr)) {
        *error = "The piece attribute \"" + base + "\" holds " + geoKindOf(attribute->desc()) + "; pieces need text or numbers.";

        return false;
    }
    keys.assign(detail.elementOffsetSize(cls), -1);
    count = 0;
    const std::vector<std::size_t> live = geoLiveOffsets(detail.indexMap(cls));
    if (attribute->storage() == eGeoStorageString) {
        std::map<std::string, std::int32_t> ids;
        for (const std::size_t o : live) {
            const auto it = ids.emplace(std::string(attribute->getString(o, component)), count);
            if (it.second) {
                ++count;
            }
            keys[o] = it.first->second;
        }
    } else {
        std::vector<double> values;
        GeoAttribOps::readAll(*attribute, values);
        std::map<double, std::int32_t> ids;
        for (const std::size_t o : live) {
            const auto it = ids.emplace(values[o * (std::size_t)attribute->tupleSize() + (std::size_t)component], count);
            if (it.second) {
                ++count;
            }
            keys[o] = it.first->second;
        }
    }

    return true;
}
} // anonymous namespace

std::string
geoMeasureDefaultName(GeoMeasureKindEnum measure)
{
    switch (measure) {
    case eGeoMeasurePerimeter:
        return "perimeter";
    case eGeoMeasureArea:
        return "area";
    case eGeoMeasureVolume:
        return "volume";
    case eGeoMeasureCurvature:
        return "curvature";
    case eGeoMeasureGradient:
        return "gradient";
    case eGeoMeasureLaplacian:
        return "laplacian";
    }

    return "measure";
}

bool
geoMeasure(GeoDetailBuilder& builder,
           const GeoMeasureParams& params,
           std::string* errorMessage)
{
    auto fail = [errorMessage](const std::string& message) {
        if (errorMessage) {
            *errorMessage = message;
        }

        return false;
    };
    try {
        const GeoDetail& detail = builder.detail();
        const bool onPoints = params.elementType == eGeoMeasureElementPoints;
        const GeoAttribClassEnum cls = onPoints ? eGeoAttribClassPoint : eGeoAttribClassPrimitive;
        const std::string name = params.outputName.empty() ? geoMeasureDefaultName(params.measure) : params.outputName;
        if (onPoints && name == GeoDetail::kPositionName) {
            return fail("The output attribute cannot be P.");
        }

        std::string error;
        GeoElementMask mask;
        if (!geoSelectElements(detail, cls, params.group, &mask, &error)) {
            return fail(error);
        }

        const bool perPoint = params.measure >= eGeoMeasureCurvature;
        const bool differential = params.measure == eGeoMeasureGradient || params.measure == eGeoMeasureLaplacian;
        const std::size_t k = params.measure == eGeoMeasureGradient ? 3 : 1;
        const Positions positions = [&] {
            Positions p;
            for (const auto& v : geoPointPositions(detail)) {
                p.push_back(Vec3 { v[0], v[1], v[2] });
            }

            return p;
        }();

        std::vector<double> field;
        if (differential) {
            std::string base;
            int component = 0;
            if (!geoParseAttribComponent(params.attribute, &base, &component)) {
                return fail("The attribute \"" + params.attribute + "\" is not a valid attribute reference.");
            }
            const GeoAttribute* source = detail.findAttribute(eGeoAttribClassPoint, base);
            if (!source) {
                return fail("The point attribute \"" + base + "\" does not exist.");
            }
            if (!GeoAttribOps::requireNumeric(*source, &error)) {
                return fail(error);
            }
            if (component >= source->tupleSize()) {
                return fail("The point attribute \"" + base + "\" has no component " + std::to_string(component) + ".");
            }
            std::vector<double> all;
            GeoAttribOps::readAll(*source, all);
            const std::size_t tupleSize = (std::size_t)source->tupleSize();
            field.assign(positions.size(), 0.);
            for (std::size_t p = 0; p < positions.size(); ++p) {
                field[p] = all[p * tupleSize + (std::size_t)component];
            }
        }

        std::vector<double> values(detail.elementOffsetSize(cls) * k, 0.);
        if (!perPoint) {
            detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
                const double v = primitiveMeasure(detail, positions, prim, params.measure);
                if (!onPoints) {
                    values[(std::size_t)prim] = v;

                    return;
                }
                const GeoVertexRange range = detail.primitiveVertices(prim);
                for (GeoOffset i = 0; i < range.count; ++i) {
                    values[(std::size_t)detail.vertexPoint(range.start + i)] += v / (double)range.count;
                }
            });
        } else {
            SurfaceFields fields;
            analyseSurface(detail, positions, differential ? &field : nullptr, fields);
            std::vector<double> perPointValues(positions.size() * k, 0.);
            detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
                const std::size_t p = (std::size_t)point;
                if (params.measure == eGeoMeasureCurvature) {
                    perPointValues[p] = curvatureAt(fields, p, params.curvatureType);
                } else if (params.measure == eGeoMeasureLaplacian) {
                    perPointValues[p] = fields.mixedArea[p] > kDegenerateArea ? fields.laplacianOfField[p] / (2. * fields.mixedArea[p]) : 0.;
                } else if (fields.gradientWeight[p] > 0.) {
                    for (std::size_t c = 0; c < 3; ++c) {
                        perPointValues[p * 3 + c] = fields.gradient[p][c] / fields.gradientWeight[p];
                    }
                }
            });
            if (onPoints) {
                values.swap(perPointValues);
            } else {
                detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
                    const GeoVertexRange range = detail.primitiveVertices(prim);
                    for (GeoOffset i = 0; i < range.count; ++i) {
                        for (std::size_t c = 0; c < k; ++c) {
                            values[(std::size_t)prim * k + c] += perPointValues[(std::size_t)detail.vertexPoint(range.start + i) * k + c] / (double)range.count;
                        }
                    }
                });
            }
        }

        GeoElementMask writeMask = mask;
        GeoAttribClassEnum outputClass = cls;
        if (params.accumulate == eGeoMeasureAccumulatePiece) {
            std::vector<std::int32_t> keys;
            std::int32_t pieces = 0;
            if (!pieceKeys(detail, cls, params.pieceAttribute, keys, pieces, &error)) {
                return fail(error);
            }
            std::vector<double> sums((std::size_t)pieces * k, 0.);
            for (std::size_t o = 0; o < mask.size(); ++o) {
                if (mask[o] && keys[o] >= 0) {
                    for (std::size_t c = 0; c < k; ++c) {
                        sums[(std::size_t)keys[o] * k + c] += values[o * k + c];
                    }
                }
            }
            for (std::size_t o = 0; o < mask.size(); ++o) {
                if (mask[o] && keys[o] >= 0) {
                    for (std::size_t c = 0; c < k; ++c) {
                        values[o * k + c] = sums[(std::size_t)keys[o] * k + c];
                    }
                }
            }
        } else if (params.accumulate == eGeoMeasureAccumulateDetail) {
            std::vector<double> total(k, 0.);
            for (std::size_t o = 0; o < mask.size(); ++o) {
                if (mask[o]) {
                    for (std::size_t c = 0; c < k; ++c) {
                        total[c] += values[o * k + c];
                    }
                }
            }
            values = total;
            writeMask.assign(1, char(1));
            outputClass = eGeoAttribClassDetail;
        }

        GeoAttributeDesc desc;
        desc.name = name;
        desc.storage = eGeoStorageFloat32;
        desc.tupleSize = (int)k;
        desc.typeInfo = k == 3 ? eGeoTypeInfoVector : eGeoTypeInfoNone;
        GeoAttribute& output = builder.addAttribute(outputClass, desc);
        GeoAttribOps::editSelected(output, writeMask, [&](std::size_t offset, double* tuple) {
            for (std::size_t c = 0; c < k; ++c) {
                tuple[c] = values[offset * k + c];
            }
        });
    } catch (const std::exception& e) {
        return fail(e.what());
    }

    return true;
} // geoMeasure

GeoMeasure::GeoMeasure(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoMeasure::~GeoMeasure()
{
}

const NodeSpec*
GeoMeasure::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoMeasure::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = GeoAttribOps::geoOpsAddStringKnob(this, page, tr("Group"), kGeoMeasureParamGroup,
                                               tr("The elements that get a value: a group pattern over the Element Type (group names, globs, numbers, "
                                                  "@attr comparisons, ! and ^). Empty is every element. Elements outside it still shape curvature, "
                                                  "gradient and Laplacian."),
                                               std::string());

    std::vector<ChoiceOption> elements;
    elements.push_back(ChoiceOption("points", tr("Points").toStdString(), tr("Write the value on each point.").toStdString()));
    elements.push_back(ChoiceOption("primitives", tr("Primitives").toStdString(), tr("Write the value on each primitive.").toStdString()));
    _elementType = GeoAttribOps::geoOpsAddChoiceKnob(this, page, tr("Element Type"), kGeoMeasureParamElementType,
                                                     tr("Where the value is stored."), elements, 1);

    geoOpsAddSeparator(this, page, "measureSeparator");
    std::vector<ChoiceOption> measures;
    measures.push_back(ChoiceOption("perimeter", tr("Perimeter").toStdString(), tr("The length of the edges around each polygon, or along each polyline.").toStdString()));
    measures.push_back(ChoiceOption("area", tr("Area").toStdString(), tr("The area of each polygon.").toStdString()));
    measures.push_back(ChoiceOption("volume", tr("Volume").toStdString(),
                                    tr("The signed volume each polygon adds to the surface it closes; sum a closed piece for its volume.").toStdString()));
    measures.push_back(ChoiceOption("curvature", tr("Curvature").toStdString(), tr("How sharply the surface bends at each point.").toStdString()));
    measures.push_back(ChoiceOption("gradient", tr("Gradient").toStdString(),
                                    tr("The direction and rate of fastest increase of a point attribute across the surface.").toStdString()));
    measures.push_back(ChoiceOption("laplacian", tr("Laplacian").toStdString(),
                                    tr("How far a point attribute at each point is from the average of its surroundings, per unit area.").toStdString()));
    _measure = GeoAttribOps::geoOpsAddChoiceKnob(this, page, tr("Measure"), kGeoMeasureParamMeasure, tr("What to measure."), measures, 1);

    std::vector<ChoiceOption> curvatures;
    curvatures.push_back(ChoiceOption("gaussian", tr("Gaussian").toStdString(), tr("The product of the two principal curvatures.").toStdString()));
    curvatures.push_back(ChoiceOption("mean", tr("Mean").toStdString(), tr("The average of the two principal curvatures; 1 / radius on a sphere.").toStdString()));
    curvatures.push_back(ChoiceOption("curvedness", tr("Curvedness").toStdString(), tr("How strongly the surface bends, whichever way: the root mean square of the principal curvatures.").toStdString()));
    curvatures.push_back(ChoiceOption("minPrincipal", tr("Min Principal").toStdString(), tr("The smaller principal curvature.").toStdString()));
    curvatures.push_back(ChoiceOption("maxPrincipal", tr("Max Principal").toStdString(), tr("The larger principal curvature.").toStdString()));
    _curvatureType = GeoAttribOps::geoOpsAddChoiceKnob(this, page, tr("Curvature Type"), kGeoMeasureParamCurvatureType,
                                                       tr("Which curvature to compute."), curvatures, 1);

    _attribute = GeoAttribOps::geoOpsAddStringKnob(this, page, tr("Attribute"), kGeoMeasureParamAttribute,
                                                   tr("The point attribute that Gradient and Laplacian differentiate. Use name.component, such as P.y, to pick one "
                                                      "component of a tuple."),
                                                   "P.y");

    geoOpsAddSeparator(this, page, "accumulateSeparator");
    std::vector<ChoiceOption> accumulates;
    accumulates.push_back(ChoiceOption("perElement", tr("Per Element").toStdString(), tr("Each element keeps its own value.").toStdString()));
    accumulates.push_back(ChoiceOption("perPiece", tr("Per Piece").toStdString(),
                                       tr("Every element gets the sum over its piece.").toStdString()));
    accumulates.push_back(ChoiceOption("wholeDetail", tr("Whole Detail").toStdString(),
                                       tr("The sum over all elements, stored once as a detail attribute.").toStdString()));
    _accumulate = GeoAttribOps::geoOpsAddChoiceKnob(this, page, tr("Accumulate"), kGeoMeasureParamAccumulate,
                                                    tr("Whether to add the values up."), accumulates, 0);

    _pieceAttribute = GeoAttribOps::geoOpsAddStringKnob(this, page, tr("Piece Attribute"), kGeoMeasureParamPieceAttribute,
                                                        tr("Elements with the same value of this attribute are one piece. Empty uses the connected pieces of "
                                                           "the geometry."),
                                                        std::string());

    geoOpsAddSeparator(this, page, "outputSeparator");
    _outputName = GeoAttribOps::geoOpsAddStringKnob(this, page, tr("Output Name"), kGeoMeasureParamOutputName,
                                                    tr("The attribute to write. Empty uses the measure's name: perimeter, area, volume, curvature, gradient "
                                                       "or laplacian."),
                                                    std::string());

    updateEnabled();
} // GeoMeasure::initializeKnobs

void
GeoMeasure::updateEnabled()
{
    const KnobChoicePtr measure = _measure.lock();
    const int m = measure ? measure->getValue() : (int)eGeoMeasureArea;
    if (const KnobChoicePtr curvature = _curvatureType.lock()) {
        curvature->setAllDimensionsEnabled(m == (int)eGeoMeasureCurvature);
    }
    if (const KnobStringPtr attribute = _attribute.lock()) {
        attribute->setAllDimensionsEnabled(m == (int)eGeoMeasureGradient || m == (int)eGeoMeasureLaplacian);
    }
    const KnobChoicePtr accumulate = _accumulate.lock();
    if (const KnobStringPtr piece = _pieceAttribute.lock()) {
        piece->setAllDimensionsEnabled(accumulate && accumulate->getValue() == (int)eGeoMeasureAccumulatePiece);
    }
}

void
GeoMeasure::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoMeasure::knobChanged(KnobI* k,
                        ValueChangedReasonEnum /*reason*/,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr measure = _measure.lock();
    const KnobChoicePtr accumulate = _accumulate.lock();
    if ((measure && k == measure.get()) || (accumulate && k == accumulate.get())) {
        updateEnabled();

        return true;
    }

    return false;
}

GeoMeasureParams
GeoMeasure::readParams(double time,
                       ViewSpec view) const
{
    using GeoAttribOps::valueAt;
    GeoMeasureParams p;
    p.group = valueAt<KnobString, std::string>(_group, p.group, time, view);
    p.elementType = (GeoMeasureElementEnum)std::clamp(valueAt<KnobChoice, int>(_elementType, (int)p.elementType, time, view), (int)eGeoMeasureElementPoints, (int)eGeoMeasureElementPrimitives);
    p.measure = (GeoMeasureKindEnum)std::clamp(valueAt<KnobChoice, int>(_measure, (int)p.measure, time, view), (int)eGeoMeasurePerimeter, (int)eGeoMeasureLaplacian);
    p.curvatureType = (GeoMeasureCurvatureEnum)std::clamp(valueAt<KnobChoice, int>(_curvatureType, (int)p.curvatureType, time, view), (int)eGeoMeasureCurvatureGaussian, (int)eGeoMeasureCurvatureMaxPrincipal);
    p.attribute = valueAt<KnobString, std::string>(_attribute, p.attribute, time, view);
    p.accumulate = (GeoMeasureAccumulateEnum)std::clamp(valueAt<KnobChoice, int>(_accumulate, (int)p.accumulate, time, view), (int)eGeoMeasureAccumulateElement, (int)eGeoMeasureAccumulateDetail);
    p.pieceAttribute = valueAt<KnobString, std::string>(_pieceAttribute, p.pieceAttribute, time, view);
    p.outputName = valueAt<KnobString, std::string>(_outputName, p.outputName, time, view);

    return p;
}

StatusEnum
GeoMeasure::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    const GeoMeasureParams params = readParams(args.time, args.view);

    return renderGeometryFromInput(args, 0, [&params](GeoDetailBuilder& detail, std::string* error) { return geoMeasure(detail, params, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
