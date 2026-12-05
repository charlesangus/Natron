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

#include "PyroSourceNode.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <vector>

#include <QString>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoBVH.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPage.h"
#include "Engine/Geo/GeoPointTree.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"

NATRON_NAMESPACE_ENTER

namespace {
typedef std::array<double, 3> Vec3;

Vec3
sub(const Vec3& a,
    const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

Vec3
cross(const Vec3& a,
      const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

double
dot(const Vec3& a,
    const Vec3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// A counter-based generator keeps every point independent of how the work is split across threads.
std::uint64_t
splitMix(std::uint64_t x)
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;

    return x ^ (x >> 31);
}

double
unitRandom(std::uint64_t key,
           std::uint64_t stream)
{
    return (double)(splitMix(splitMix(key) + stream) >> 11) * (1. / 9007199254740992.);
}

std::uint64_t
seedKey(int seed)
{
    return splitMix((std::uint64_t)(std::int64_t)seed * 0x2545F4914F6CDD1Dull + 0x51ED270B0B1E3E47ull);
}

bool
isBlank(const std::string& text)
{
    return text.find_first_not_of(" \t\r\n") == std::string::npos;
}

struct Selection {
    GeoElementMask primitives;
    GeoElementMask points;
};

bool
selectElements(const GeoDetail& detail,
               const PyroSourceParams& params,
               Selection* selection,
               std::string* error)
{
    selection->primitives.assign(detail.elementOffsetSize(eGeoAttribClassPrimitive), 0);
    selection->points.assign(detail.elementOffsetSize(eGeoAttribClassPoint), 0);
    if (isBlank(params.group)) {
        detail.primitiveMap().forEachLive([&](GeoIndex, GeoOffset offset) {
            selection->primitives[std::size_t(offset)] = 1;
        });
        detail.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
            selection->points[std::size_t(offset)] = 1;
        });

        return true;
    }
    GeoGroupTypeEnum type = eGeoGroupTypePrimitives;
    if (params.groupType == ePyroSourceGroupPoints) {
        type = eGeoGroupTypePoints;
    } else if (params.groupType == ePyroSourceGroupGuess) {
        const GeoGroupTypeEnum allowed[] = { eGeoGroupTypePoints, eGeoGroupTypePrimitives };
        const GeoGroupTypeEnum fallback = params.mode == ePyroSourceModeKeepInput ? eGeoGroupTypePoints : eGeoGroupTypePrimitives;
        if (!geoGuessGroupType(detail, params.group, allowed, fallback, &type, error)) {
            return false;
        }
    }
    if (type == eGeoGroupTypePoints) {
        if (!geoSelectElements(detail, eGeoAttribClassPoint, params.group, &selection->points, error)) {
            return false;
        }
        detail.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
            const GeoVertexRange range = detail.primitiveVertices(prim);
            bool all = range.count > 0;
            for (GeoOffset v = 0; v < range.count && all; ++v) {
                all = selection->points[std::size_t(detail.vertexPoint(range.start + v))] != 0;
            }
            selection->primitives[std::size_t(prim)] = all ? 1 : 0;
        });
    } else {
        if (!geoSelectElements(detail, eGeoAttribClassPrimitive, params.group, &selection->primitives, error)) {
            return false;
        }
        std::fill(selection->points.begin(), selection->points.end(), 0);
        detail.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
            if (!selection->primitives[std::size_t(prim)]) {
                return;
            }
            const GeoVertexRange range = detail.primitiveVertices(prim);
            for (GeoOffset v = 0; v < range.count; ++v) {
                selection->points[std::size_t(detail.vertexPoint(range.start + v))] = 1;
            }
        });
    }

    return true;
}

bool
sameLayout(const GeoDetail& a,
           const GeoDetail& b)
{
    for (GeoAttribClassEnum cls : { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive }) {
        if (a.indexMap(cls).size() != b.indexMap(cls).size() || a.indexMap(cls).offsetSize() != b.indexMap(cls).offsetSize()) {
            return false;
        }
    }

    return true;
}

struct Triangle {
    GeoOffset primitive = 0;
    std::array<GeoOffset, 3> vertices;
    std::array<GeoOffset, 3> points;
    // Corners where points are placed, and where they end up on the source.
    std::array<Vec3, 3> placed;
    std::array<Vec3, 3> current;
    double weight = 0.;
};

struct Sample {
    std::size_t triangle = 0;
    std::array<double, 3> w;
};

enum DensityFromEnum {
    eDensityVertex = 0,
    eDensityPoint,
    eDensityPrimitive,
};

struct DensityReader {
    const GeoAttribute* attribute = nullptr;
    DensityFromEnum from = eDensityPoint;

    double at(std::size_t offset) const
    {
        std::array<double, 16> values {};
        geoReadNumeric(*attribute, offset, std::span<double>(values.data(), (std::size_t)attribute->tupleSize()));

        return values[0];
    }

    double triangle(const Triangle& t) const
    {
        switch (from) {
        case eDensityVertex:
            return (at((std::size_t)t.vertices[0]) + at((std::size_t)t.vertices[1]) + at((std::size_t)t.vertices[2])) / 3.;
        case eDensityPoint:
            return (at((std::size_t)t.points[0]) + at((std::size_t)t.points[1]) + at((std::size_t)t.points[2])) / 3.;
        case eDensityPrimitive:
            return at((std::size_t)t.primitive);
        }

        return 0.;
    }
};

bool
findDensity(const GeoDetail& source,
            const std::string& name,
            DensityReader* reader,
            std::string* error)
{
    const std::pair<GeoAttribClassEnum, DensityFromEnum> classes[] = {
        { eGeoAttribClassVertex, eDensityVertex },
        { eGeoAttribClassPoint, eDensityPoint },
        { eGeoAttribClassPrimitive, eDensityPrimitive },
    };
    for (const auto& [cls, from] : classes) {
        if (const GeoAttribute* a = source.findAttribute(cls, name)) {
            if (!geoIsNumeric(*a)) {
                if (error) {
                    *error = "The density attribute '" + name + "' is not numeric.";
                }

                return false;
            }
            reader->attribute = a;
            reader->from = from;

            return true;
        }
    }
    if (error) {
        *error = "The geometry has no density attribute '" + name + "'.";
    }

    return false;
}

void
buildTriangles(const GeoDetail& source,
               const GeoDetail& placedOn,
               const Selection& selection,
               const DensityReader* density,
               std::vector<Triangle>& triangles,
               std::vector<double>& cumulative,
               double* totalWeight)
{
    double total = 0.;
    placedOn.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        if (!selection.primitives[std::size_t(prim)] || placedOn.primitiveType(prim) != eGeoPrimitivePolygon) {
            return;
        }
        const GeoVertexRange range = placedOn.primitiveVertices(prim);
        for (GeoOffset k = 1; k + 1 < range.count; ++k) {
            Triangle t;
            t.primitive = prim;
            t.vertices = { range.start, range.start + k, range.start + k + 1 };
            for (int c = 0; c < 3; ++c) {
                t.points[c] = placedOn.vertexPoint(t.vertices[c]);
                t.placed[c] = placedOn.pointPosition(t.points[c]);
                t.current[c] = source.pointPosition(t.points[c]);
            }
            const Vec3 normal = cross(sub(t.placed[1], t.placed[0]), sub(t.placed[2], t.placed[0]));
            const double area = 0.5 * std::sqrt(dot(normal, normal));
            double weight = area;
            if (density) {
                const double d = density->triangle(t);
                weight = (d > 0.) ? area * d : 0.;
            }
            if (!(weight > 0.)) {
                continue;
            }
            t.weight = weight;
            total += weight;
            triangles.push_back(t);
            cumulative.push_back(total);
        }
    });
    *totalWeight = total;
}

constexpr std::size_t kPointBatch = 16384;

bool
stopped(const std::function<bool()>& aborted)
{
    return aborted && aborted();
}

/** Runs @p body over [0, count) in batches, asking @p aborted between them; false once it says so. */
bool
batchedParallelFor(std::size_t count,
                   const std::function<bool()>& aborted,
                   const std::function<void(std::size_t)>& body)
{
    for (std::size_t first = 0; first < count; first += kPointBatch) {
        geoParallelFor(std::min(kPointBatch, count - first), [&](std::size_t i) { body(first + i); });
        if (stopped(aborted)) {
            return false;
        }
    }

    return true;
}

struct Placement {
    std::vector<Vec3> positions;
    // The factor local stretch puts on pscale, one per point, or empty for none.
    std::vector<double> stretch;
    std::vector<Triangle> triangles;
    std::vector<Sample> samples;
    std::vector<GeoOffset> keptPoints;
};

bool
surfaceScatter(const GeoDetail& source,
               const GeoDetail& placedOn,
               const Selection& selection,
               const DensityReader* density,
               const PyroSourceParams& params,
               const std::function<bool()>& aborted,
               Placement& out)
{
    std::vector<double> cumulative;
    double total = 0.;
    buildTriangles(source, placedOn, selection, density, out.triangles, cumulative, &total);
    if (out.triangles.empty() || !(total > 0.)) {
        return true;
    }
    if (stopped(aborted)) {
        return false;
    }
    const double separation = params.particleSeparation;
    const long long count = std::llround(total / (separation * separation));
    if (count <= 0) {
        return true;
    }
    out.samples.resize((std::size_t)count);
    out.positions.resize((std::size_t)count);
    const std::uint64_t key = seedKey(params.seed);
    return batchedParallelFor((std::size_t)count, aborted, [&](std::size_t i) {
        // Stratifying the area-weighted pick covers the surface more evenly than independent picks.
        const double pick = ((double)i + unitRandom(key, i * 3)) / (double)count * total;
        std::size_t t = (std::size_t)(std::upper_bound(cumulative.begin(), cumulative.end(), pick) - cumulative.begin());
        t = std::min(t, out.triangles.size() - 1);
        const double s = std::sqrt(unitRandom(key, i * 3 + 1));
        const double r = unitRandom(key, i * 3 + 2);
        const std::array<double, 3> w = { 1. - s, s * (1. - r), s * r };
        const Triangle& tri = out.triangles[t];
        Vec3 p;
        for (int c = 0; c < 3; ++c) {
            p[c] = w[0] * tri.current[0][c] + w[1] * tri.current[1][c] + w[2] * tri.current[2][c];
        }
        out.samples[i].triangle = t;
        out.samples[i].w = w;
        out.positions[i] = p;
    });
}

bool
isInside(const GeoBVH& bvh,
         const Vec3& p,
         std::vector<GeoBVH::Hit>& scratch)
{
    // Three skew rays vote, so a ray grazing an edge or a vertex cannot decide alone.
    static const Vec3 directions[3] = {
        { 0.2672612419124244, 0.5345224838248488, 0.8017837257372732 },
        { -0.6, 0.48, 0.64 },
        { 0.1005037815259212, -0.7035264706814485, 0.7035264706814485 },
    };
    int votes = 0;
    for (const Vec3& d : directions) {
        bvh.intersectAll(p, d, std::numeric_limits<double>::infinity(), scratch);
        if (scratch.size() % 2 == 1) {
            ++votes;
        }
    }

    return votes >= 2;
}

bool
volumeScatter(const GeoDetail& placedOn,
              const Selection& selection,
              const PyroSourceParams& params,
              const std::function<bool()>& aborted,
              Placement& out)
{
    GeoDetailBuilder builder(placedOn);
    std::vector<GeoOffset> unselected;
    placedOn.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        if (!selection.primitives[std::size_t(prim)]) {
            unselected.push_back(prim);
        }
    });
    if (!unselected.empty()) {
        builder.deletePrimitives(unselected, false);
    }
    const GeoDetail surface = builder.finish();
    const GeoBVH bvh(surface);
    if (bvh.triangleCount() == 0) {
        return true;
    }
    if (stopped(aborted)) {
        return false;
    }

    Vec3 lo = { std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() };
    Vec3 hi = { -lo[0], -lo[1], -lo[2] };
    surface.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        if (surface.primitiveType(prim) != eGeoPrimitivePolygon) {
            return;
        }
        const GeoVertexRange range = surface.primitiveVertices(prim);
        for (GeoOffset v = 0; v < range.count; ++v) {
            const Vec3 p = surface.pointPosition(surface.vertexPoint(range.start + v));
            for (int c = 0; c < 3; ++c) {
                lo[c] = std::min(lo[c], p[c]);
                hi[c] = std::max(hi[c], p[c]);
            }
        }
    });
    const double s = params.particleSeparation;
    std::array<std::int64_t, 3> n;
    for (int c = 0; c < 3; ++c) {
        if (!(hi[c] >= lo[c]) || !std::isfinite(hi[c] - lo[c])) {
            return true;
        }
        n[c] = std::max<std::int64_t>(1, (std::int64_t)std::ceil((hi[c] - lo[c]) / s));
    }
    const std::uint64_t key = seedKey(params.seed);
    const std::int64_t rows = n[1] * n[2];
    const std::int64_t batchRows = 256;
    for (std::int64_t base = 0; base < rows; base += batchRows) {
        const std::size_t batch = (std::size_t)std::min(batchRows, rows - base);
        std::vector<std::vector<Vec3>> parts(batch);
        geoParallelFor(batch, [&](std::size_t i) {
            const std::int64_t row = base + (std::int64_t)i;
            const std::int64_t y = row % n[1];
            const std::int64_t z = row / n[1];
            std::vector<GeoBVH::Hit> scratch;
            for (std::int64_t x = 0; x < n[0]; ++x) {
                const std::uint64_t cell = (std::uint64_t)((z * n[1] + y) * n[0] + x);
                const Vec3 p = { lo[0] + ((double)x + unitRandom(key, cell * 3)) * s,
                                 lo[1] + ((double)y + unitRandom(key, cell * 3 + 1)) * s,
                                 lo[2] + ((double)z + unitRandom(key, cell * 3 + 2)) * s };
                if (isInside(bvh, p, scratch)) {
                    parts[i].push_back(p);
                }
            } }, 1);
        for (const std::vector<Vec3>& part : parts) {
            for (const Vec3& p : part) {
                out.positions.push_back(p);
            }
        }
        if (stopped(aborted)) {
            return false;
        }
    }

    return true;
}

// Moves each point by the displacement of the rest points around it, weighted by inverse squared
// distance, and records how much the neighbourhood's spread grew or shrank.
bool
deformVolumePoints(const GeoDetail& rest,
                   const GeoDetail& source,
                   const PyroSourceParams& params,
                   const std::function<bool()>& aborted,
                   Placement& out)
{
    const std::shared_ptr<const GeoPointTree> tree = rest.pointTree();
    const std::size_t count = out.positions.size();
    out.stretch.assign(count, 1.);
    const double radius = std::max(0., params.deformRadius);
    const double epsilon = 1e-6 * params.particleSeparation * params.particleSeparation;
    const std::int64_t maximum = std::max(1, params.maximumPoints);
    const std::int64_t minimum = std::min(maximum, (std::int64_t)std::max(1, params.minimumPoints));
    return batchedParallelFor(count, aborted, [&](std::size_t i) {
        std::vector<GeoIndex> neighbours;
        tree->within(out.positions[i], radius, maximum, neighbours);
        if ((std::int64_t)neighbours.size() < minimum) {
            tree->within(out.positions[i], std::numeric_limits<double>::infinity(), minimum, neighbours);
        }
        if (neighbours.empty()) {
            return;
        }
        std::vector<Vec3> restPositions;
        std::vector<Vec3> currentPositions;
        restPositions.reserve(neighbours.size());
        currentPositions.reserve(neighbours.size());
        Vec3 displacement = { 0., 0., 0. };
        double weightSum = 0.;
        Vec3 restMean = { 0., 0., 0. };
        Vec3 currentMean = { 0., 0., 0. };
        for (GeoIndex index : neighbours) {
            const GeoOffset offset = rest.pointMap().offsetFromIndex(index);
            const Vec3 r = rest.pointPosition(offset);
            const Vec3 c = source.pointPosition(offset);
            const Vec3 d = sub(out.positions[i], r);
            const double w = 1. / (dot(d, d) + epsilon);
            weightSum += w;
            for (int k = 0; k < 3; ++k) {
                displacement[k] += w * (c[k] - r[k]);
                restMean[k] += r[k];
                currentMean[k] += c[k];
            }
            restPositions.push_back(r);
            currentPositions.push_back(c);
        }
        const double inverseCount = 1. / (double)neighbours.size();
        double restSpread = 0.;
        double currentSpread = 0.;
        for (std::size_t j = 0; j < neighbours.size(); ++j) {
            Vec3 dr = restPositions[j];
            Vec3 dc = currentPositions[j];
            for (int k = 0; k < 3; ++k) {
                dr[k] -= restMean[k] * inverseCount;
                dc[k] -= currentMean[k] * inverseCount;
            }
            restSpread += dot(dr, dr);
            currentSpread += dot(dc, dc);
        }
        for (int k = 0; k < 3; ++k) {
            out.positions[i][k] += displacement[k] / weightSum;
        }
        if (restSpread > 0. && std::isfinite(currentSpread)) {
            out.stretch[i] = std::sqrt(currentSpread / restSpread);
        }
    });
}

void
keepInput(const GeoDetail& source,
          const Selection& selection,
          Placement& out)
{
    source.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        if (selection.points[std::size_t(offset)]) {
            out.keptPoints.push_back(offset);
            out.positions.push_back(source.pointPosition(offset));
        }
    });
}

bool
matches(const std::string& patterns,
        const std::string& name)
{
    return !isBlank(patterns) && geoNameMatchesPattern(patterns, name);
}

void
transferSurfaceAttributes(const GeoDetail& source,
                          const PyroSourceParams& params,
                          GeoDetailBuilder& output,
                          GeoOffset first,
                          const Placement& placement)
{
    enum FromEnum {
        eFromPoint = 0,
        eFromVertex,
        eFromPrimitive,
    };
    struct Transfer {
        const GeoAttribute* from = nullptr;
        GeoAttribute* to = nullptr;
        FromEnum cls = eFromPoint;
    };
    std::vector<Transfer> transfers;
    const auto add = [&](GeoAttribClassEnum cls,
                         FromEnum kind,
                         const std::string& patterns) {
        for (std::size_t a = 0; a < source.attributeCount(cls); ++a) {
            const GeoAttribute& attribute = source.attribute(cls, a);
            if (attribute.name() == GeoDetail::kPositionName || !matches(patterns, attribute.name())) {
                continue;
            }
            if (output.detail().findAttribute(eGeoAttribClassPoint, attribute.name())) {
                continue;
            }
            Transfer t;
            t.from = &attribute;
            t.to = &output.addAttribute(eGeoAttribClassPoint, attribute.desc());
            t.cls = kind;
            transfers.push_back(t);
        }
    };
    add(eGeoAttribClassPoint, eFromPoint, params.pointAttributes);
    add(eGeoAttribClassVertex, eFromVertex, params.vertexAttributes);
    add(eGeoAttribClassPrimitive, eFromPrimitive, params.primitiveAttributes);

    for (std::size_t i = 0; i < placement.samples.size(); ++i) {
        const Triangle& t = placement.triangles[placement.samples[i].triangle];
        const std::array<double, 3>& w = placement.samples[i].w;
        const std::size_t point = (std::size_t)(first + (GeoOffset)i);
        for (const Transfer& transfer : transfers) {
            switch (transfer.cls) {
            case eFromPoint:
                geoBlendElement(*transfer.to, point, *transfer.from, t.points, w);
                break;
            case eFromVertex:
                geoBlendElement(*transfer.to, point, *transfer.from, t.vertices, w);
                break;
            case eFromPrimitive:
                geoCopyElement(*transfer.to, point, *transfer.from, (std::size_t)t.primitive);
                break;
            }
        }
    }

    for (std::size_t a = 0; a < source.attributeCount(eGeoAttribClassDetail); ++a) {
        const GeoAttribute& attribute = source.attribute(eGeoAttribClassDetail, a);
        if (matches(params.detailAttributes, attribute.name()) && !output.detail().findAttribute(eGeoAttribClassDetail, attribute.name())) {
            GeoAttribute& to = output.addAttribute(eGeoAttribClassDetail, attribute.desc());
            geoCopyElement(to, 0, attribute, 0);
        }
    }
}

void
writePscale(GeoDetailBuilder& output,
            GeoOffset first,
            const PyroSourceParams& params,
            const Placement& placement)
{
    if (output.detail().findAttribute(eGeoAttribClassPoint, "pscale")) {
        return;
    }
    GeoAttributeDesc desc;
    desc.name = "pscale";
    desc.storage = eGeoStorageFloat32;
    GeoAttribute& pscale = output.addAttribute(eGeoAttribClassPoint, desc);
    const double base = params.particleSeparation * params.particleScale;
    for (std::size_t i = 0; i < placement.positions.size(); ++i) {
        const double stretch = placement.stretch.empty() ? 1. : placement.stretch[i];
        pscale.set<float>((std::size_t)first + i, (float)(base * stretch));
    }
}

void
writePyroAttributes(GeoDetailBuilder& output,
                    GeoOffset first,
                    std::size_t count,
                    const PyroSourceParams& params,
                    PyroSourceReport& report)
{
    std::set<std::string> handled;
    for (const PyroSourceAttribute& entry : params.attributes) {
        if (isBlank(entry.name)) {
            report.warnings.push_back("An attribute with no name was skipped.");
            continue;
        }
        if (!handled.insert(entry.name).second) {
            report.warnings.push_back("The attribute '" + entry.name + "' is listed more than once; the later entry was skipped.");
            continue;
        }
        if (GeoAttribute* existing = output.attributeForWriting(eGeoAttribClassPoint, entry.name)) {
            if (!geoIsNumeric(*existing)) {
                report.warnings.push_back("The attribute '" + entry.name + "' is not numeric and was left as it is.");
                continue;
            }
            if (entry.scale == 1.) {
                continue;
            }
            std::array<double, 16> values {};
            const std::span<double> tuple(values.data(), (std::size_t)existing->tupleSize());
            for (std::size_t i = 0; i < count; ++i) {
                const std::size_t offset = (std::size_t)first + i;
                geoReadNumeric(*existing, offset, tuple);
                for (double& v : tuple) {
                    v *= entry.scale;
                }
                geoWriteNumeric(*existing, offset, std::span<const double>(tuple.data(), tuple.size()));
            }
            continue;
        }
        GeoAttributeDesc desc;
        desc.name = entry.name;
        desc.storage = eGeoStorageFloat32;
        desc.tupleSize = entry.vector ? 3 : 1;
        if (entry.vector) {
            desc.typeInfo = entry.name == "Cd" ? eGeoTypeInfoColour : (entry.name == "v" ? eGeoTypeInfoVector : eGeoTypeInfoNone);
        }
        GeoAttribute& attribute = output.addAttribute(eGeoAttribClassPoint, desc);
        float value[3];
        for (int c = 0; c < 3; ++c) {
            value[c] = (float)(entry.defaultValue[(std::size_t)c] * entry.scale);
        }
        for (std::size_t i = 0; i < count; ++i) {
            if (entry.vector) {
                attribute.setTuple<float>((std::size_t)first + i, std::span<const float>(value, 3));
            } else {
                attribute.set<float>((std::size_t)first + i, value[0]);
            }
        }
    }
}
} // anonymous namespace

const std::vector<PyroSourceCommonAttribute>&
pyroSourceCommonAttributes()
{
    static const std::vector<PyroSourceCommonAttribute> attributes = {
        { "density", "Density", "density", false },
        { "temperature", "Temperature", "temperature", false },
        { "flame", "Flame", "flame", false },
        { "burn", "Burn", "burn", false },
        { "fuel", "Fuel", "fuel", false },
        { "color", "Color (Cd)", "Cd", true },
        { "alpha", "Color Density (Alpha)", "Alpha", false },
        { "velocity", "Velocity (v)", "v", true },
    };

    return attributes;
}

std::vector<PyroSourceAttribute>
pyroSourcePresetAttributes(PyroSourceInitializeEnum preset)
{
    const auto scalar = [](const char* name) {
        return PyroSourceAttribute { name, false, { 1., 1., 1. }, 1. };
    };
    switch (preset) {
    case ePyroSourceInitializeCustom:
        return {};
    case ePyroSourceInitializeSmoke:
        return { scalar("density") };
    case ePyroSourceInitializeFire:
        return { scalar("flame"), scalar("temperature") };
    case ePyroSourceInitializeBurn:
        return { scalar("burn"), scalar("temperature") };
    case ePyroSourceInitializeFuel:
        return { scalar("fuel"), scalar("temperature") };
    case ePyroSourceInitializeColor:
        return { PyroSourceAttribute { "Cd", true, { 1., 1., 1. }, 1. }, scalar("Alpha") };
    }

    return {};
}

bool
pyroSourceGeometry(const GeoDetail& source,
                   const GeoDetail* rest,
                   const PyroSourceParams& params,
                   GeoDetailBuilder& output,
                   PyroSourceReport* report,
                   std::string* error,
                   const std::function<bool()>& aborted)
{
    PyroSourceReport local;
    PyroSourceReport& result = report ? *report : local;
    result = PyroSourceReport();

    if (!(params.particleSeparation > 0.) || !std::isfinite(params.particleSeparation)) {
        if (error) {
            *error = "Particle Separation must be greater than zero.";
        }

        return false;
    }
    if (rest && !sameLayout(source, *rest)) {
        if (error) {
            *error = "The rest geometry must have the same number of points, vertices and primitives as the source, in the same order.";
        }

        return false;
    }
    Selection selection;
    if (!selectElements(source, params, &selection, error)) {
        return false;
    }
    const GeoDetail& placedOn = rest ? *rest : source;

    Placement placement;
    bool placed = true;
    switch (params.mode) {
    case ePyroSourceModeSurfaceScatter: {
        DensityReader density;
        if (params.useDensityAttribute && !findDensity(source, params.densityAttribute, &density, error)) {
            return false;
        }
        placed = surfaceScatter(source, placedOn, selection, params.useDensityAttribute ? &density : nullptr, params, aborted, placement);
        break;
    }
    case ePyroSourceModeVolumeScatter:
        placed = volumeScatter(placedOn, selection, params, aborted, placement)
            && (!rest || deformVolumePoints(*rest, source, params, aborted, placement));
        break;
    case ePyroSourceModeKeepInput:
        keepInput(source, selection, placement);
        break;
    }
    if (!placed || stopped(aborted)) {
        if (error) {
            *error = "aborted";
        }

        return false;
    }

    output.setPointPrecision64(source.pointPrecision64());
    const std::size_t count = placement.positions.size();
    const GeoOffset first = count ? output.appendPoints((GeoIndex)count) : 0;
    for (std::size_t i = 0; i < count; ++i) {
        const Vec3& p = placement.positions[i];
        output.setPointPosition(first + (GeoOffset)i, p[0], p[1], p[2]);
    }

    if (params.mode == ePyroSourceModeKeepInput) {
        for (const auto& [from, to] : geoMirrorAttributes(source, output, eGeoAttribClassPoint)) {
            for (std::size_t i = 0; i < count; ++i) {
                geoCopyElement(*to, (std::size_t)first + i, *from, (std::size_t)placement.keptPoints[i]);
            }
        }
        geoCopyDetailAttributes(source, output);
    } else if (params.mode == ePyroSourceModeSurfaceScatter) {
        transferSurfaceAttributes(source, params, output, first, placement);
    }

    writePscale(output, first, params, placement);
    writePyroAttributes(output, first, count, params, result);
    result.pointCount = (long long)count;

    return true;
} // pyroSourceGeometry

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

template <typename KNOB, typename T>
T
entryValue(const NativeKnobRepeat& repeat,
           int block,
           const char* stem,
           T fallback,
           double time,
           ViewSpec view,
           int dimension = 0)
{
    if (const std::shared_ptr<KNOB> knob = repeat.getKnob<KNOB>(block, stem)) {
        return knob->getValueAtTime(time, dimension, view);
    }

    return fallback;
}

ChoiceOption
option(const char* id,
       const QString& label,
       const QString& hint = QString())
{
    return ChoiceOption(id, label.toStdString(), hint.toStdString());
}

int
commonAttributeMenuIndex(const std::string& name)
{
    const std::vector<PyroSourceCommonAttribute>& common = pyroSourceCommonAttributes();
    for (std::size_t i = 0; i < common.size(); ++i) {
        if (name == common[i].name) {
            return (int)i + 1;
        }
    }

    return 0;
}
} // anonymous namespace

RepeatedBlockSpec
PyroSource::entrySpec()
{
    RepeatedBlockSpec spec;
    spec.countName = kPyroSourceParamAttributes;
    spec.countLabel = tr("Attributes").toStdString();
    spec.countHint = tr("How many attributes the exported points get, each with its own controls.").toStdString();
    spec.countDefault = 1;
    spec.countMinimum = 0;
    spec.countMaximum = 64;
    spec.groupStem = "entry";
    spec.groupLabel = tr("Attribute").toStdString();
    spec.groupLabelShowsIndex = true;

    RepeatedKnobSpec attribute;
    attribute.type = RepeatedKnobSpec::Type::Choice;
    attribute.stem = kPyroSourceEntryAttribute;
    attribute.label = tr("Attribute").toStdString();
    attribute.hint = tr("The attribute to add to the points: one of the commonly used ones, or Custom to name your own. An attribute the points already have keeps its values and is scaled by Scale.").toStdString();
    attribute.choices.push_back(option("custom", tr("Custom"), tr("An attribute with the name given below.")));
    for (const PyroSourceCommonAttribute& common : pyroSourceCommonAttributes()) {
        attribute.choices.push_back(option(common.id, tr(common.label)));
    }
    attribute.defaults = { 0. };
    attribute.animates = false;
    attribute.configure = [](const KnobIPtr& knob, int block) {
        if (const KnobChoicePtr k = std::dynamic_pointer_cast<KnobChoice>(knob)) {
            k->setDefaultValue(block == 1 ? commonAttributeMenuIndex("density") : 0);
        }
    };
    spec.knobs.push_back(attribute);

    RepeatedKnobSpec vectorAttribute;
    vectorAttribute.type = RepeatedKnobSpec::Type::Bool;
    vectorAttribute.stem = kPyroSourceEntryVectorAttribute;
    vectorAttribute.label = tr("Vector Attribute").toStdString();
    vectorAttribute.hint = tr("Makes a custom attribute a vector of three values; off makes it a single value.").toStdString();
    vectorAttribute.defaults = { 0. };
    vectorAttribute.animates = false;
    spec.knobs.push_back(vectorAttribute);

    RepeatedKnobSpec name;
    name.type = RepeatedKnobSpec::Type::String;
    name.stem = kPyroSourceEntryName;
    name.label = tr("Name").toStdString();
    name.hint = tr("The name of the custom attribute.").toStdString();
    name.defaultString = "attribute1";
    name.animates = false;
    name.configure = [](const KnobIPtr& knob, int block) {
        if (const KnobStringPtr k = std::dynamic_pointer_cast<KnobString>(knob)) {
            k->setDefaultValue("attribute" + std::to_string(block));
        }
    };
    spec.knobs.push_back(name);

    RepeatedKnobSpec defaultValue;
    defaultValue.type = RepeatedKnobSpec::Type::Double;
    defaultValue.stem = kPyroSourceEntryDefaultValue;
    defaultValue.label = tr("Default Value").toStdString();
    defaultValue.hint = tr("The value new points start with. Not used for an attribute the points already have.").toStdString();
    defaultValue.defaults = { 1. };
    defaultValue.animates = false;
    spec.knobs.push_back(defaultValue);

    RepeatedKnobSpec defaultVector;
    defaultVector.type = RepeatedKnobSpec::Type::Double;
    defaultVector.stem = kPyroSourceEntryDefaultVector;
    defaultVector.label = tr("Default Vector").toStdString();
    defaultVector.hint = tr("The value new points start with. Not used for an attribute the points already have.").toStdString();
    defaultVector.dimension = 3;
    defaultVector.defaults = { 1., 1., 1. };
    defaultVector.animates = false;
    spec.knobs.push_back(defaultVector);

    RepeatedKnobSpec scale;
    scale.type = RepeatedKnobSpec::Type::Double;
    scale.stem = kPyroSourceEntryScale;
    scale.label = tr("Scale").toStdString();
    scale.hint = tr("The exported values of the attribute are multiplied by this.").toStdString();
    scale.defaults = { 1. };
    scale.animates = false;
    spec.knobs.push_back(scale);

    return spec;
}

PyroSource::PyroSource(NodePtr node)
    : NativeEffectBase(node)
    , _entries(entrySpec())
{
}

PyroSource::~PyroSource()
{
}

const NodeSpec*
PyroSource::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PyroSource::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kPyroSourceParamGroup);
    group->setHintToolTip(tr("The part of the input to source from: element numbers and ranges, group names or globs, * for everything, "
                             "@attribute comparisons, and the prefixes ! and ^. Blank means all of it.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    KnobChoicePtr groupType = createKnob<KnobChoice>(tr("Group Type").toStdString());
    groupType->setName(kPyroSourceParamGroupType);
    groupType->setHintToolTip(tr("Whether the group pattern selects points or primitives.").toStdString());
    {
        std::vector<ChoiceOption> types;
        types.push_back(option("guess", tr("Guess from Group"),
                               tr("The class the group pattern names: a group name means the class that has it, and plain numbers mean primitives (points when keeping the input's points).")));
        types.push_back(option("points", tr("Points")));
        types.push_back(option("primitives", tr("Primitives")));
        groupType->populateChoices(types);
    }
    groupType->setDefaultValue((int)ePyroSourceGroupGuess);
    groupType->setAnimationEnabled(false);
    page->addKnob(groupType);
    _groupType = groupType;

    KnobChoicePtr initialize = createKnob<KnobChoice>(tr("Initialize").toStdString());
    initialize->setName(kPyroSourceParamInitialize);
    initialize->setHintToolTip(tr("Fills the Attributes list for a common kind of source. Choosing a preset replaces the list; Custom leaves it alone.").toStdString());
    {
        std::vector<ChoiceOption> presets;
        presets.push_back(option("custom", tr("Custom"), tr("Leaves the Attributes list as it is.")));
        presets.push_back(option("smoke", tr("Source Smoke"), tr("Density, for smoke simulations.")));
        presets.push_back(option("fire", tr("Source Fire"), tr("Flame and temperature, for fire.")));
        presets.push_back(option("burn", tr("Source Burn"), tr("Burn and temperature, for burning that consumes fuel by the burn rate.")));
        presets.push_back(option("fuel", tr("Source Fuel"), tr("Fuel and temperature, for sparse fire simulations.")));
        presets.push_back(option("color", tr("Source Color"), tr("Colour (Cd) and colour density (Alpha), to be blended into a colour field.")));
        initialize->populateChoices(presets);
    }
    initialize->setDefaultValue((int)ePyroSourceInitializeSmoke);
    initialize->setAnimationEnabled(false);
    page->addKnob(initialize);
    _initialize = initialize;

    KnobChoicePtr mode = createKnob<KnobChoice>(tr("Mode").toStdString());
    mode->setName(kPyroSourceParamMode);
    mode->setHintToolTip(tr("Which points the node exports.").toStdString());
    {
        std::vector<ChoiceOption> modes;
        modes.push_back(option("surfaceScatter", tr("Surface Scatter"), tr("Points are scattered over the polygons of the input.")));
        modes.push_back(option("keepInput", tr("Keep Input"), tr("The input's points are used as they are.")));
        modes.push_back(option("volumeScatter", tr("Volume Scatter"),
                               tr("Points are scattered through the inside of the input, which must be a closed surface.")));
        mode->populateChoices(modes);
    }
    mode->setDefaultValue((int)ePyroSourceModeSurfaceScatter);
    mode->setAnimationEnabled(false);
    page->addKnob(mode);
    _mode = mode;

    KnobDoublePtr separation = createKnob<KnobDouble>(tr("Particle Separation").toStdString());
    separation->setName(kPyroSourceParamParticleSeparation);
    separation->setHintToolTip(tr("How far apart the scattered points are: about one point per separation squared of surface, or per separation cubed of volume. "
                                  "When keeping the input's points it only sets pscale.")
                                   .toStdString());
    separation->setDefaultValue(0.1);
    separation->setMinimum(1e-9);
    separation->setDisplayMinimum(0.001);
    separation->setDisplayMaximum(1.);
    page->addKnob(separation);
    _particleSeparation = separation;

    KnobDoublePtr particleScale = createKnob<KnobDouble>(tr("Particle Scale").toStdString());
    particleScale->setName(kPyroSourceParamParticleScale);
    particleScale->setHintToolTip(tr("Scales the exported points: pscale is Particle Separation times this. Points that already have a pscale keep it.").toStdString());
    particleScale->setDefaultValue(1.);
    particleScale->setMinimum(0.);
    particleScale->setDisplayMinimum(0.);
    particleScale->setDisplayMaximum(4.);
    page->addKnob(particleScale);
    _particleScale = particleScale;

    KnobBoolPtr useDensity = createKnob<KnobBool>(tr("Use Density Attribute").toStdString());
    useDensity->setName(kPyroSourceParamUseDensityAttribute);
    useDensity->setHintToolTip(tr("Scatters more points where the density attribute is larger and none where it is zero or less.").toStdString());
    useDensity->setDefaultValue(false);
    useDensity->setAnimationEnabled(false);
    page->addKnob(useDensity);
    _useDensityAttribute = useDensity;

    KnobStringPtr densityAttribute = createKnob<KnobString>(tr("Density Attribute").toStdString());
    densityAttribute->setName(kPyroSourceParamDensityAttribute);
    densityAttribute->setHintToolTip(tr("The vertex, point or primitive attribute that weights the scattering. Only its first component is used.").toStdString());
    densityAttribute->setDefaultValue("density");
    densityAttribute->setAnimationEnabled(false);
    page->addKnob(densityAttribute);
    _densityAttribute = densityAttribute;

    const auto patternKnob = [this, &page](const char* name,
                                           const QString& label,
                                           const QString& hint,
                                           const char* fallback) {
        KnobStringPtr knob = createKnob<KnobString>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(hint.toStdString());
        knob->setDefaultValue(fallback);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    _pointAttributes = patternKnob(kPyroSourceParamPointAttributes, tr("Point Attributes"),
                                   tr("The point attributes interpolated from the input onto the scattered points: names or globs separated by spaces, ^ to leave one out."), "*");
    _vertexAttributes = patternKnob(kPyroSourceParamVertexAttributes, tr("Vertex Attributes"),
                                    tr("The vertex attributes interpolated from the input onto the scattered points: names or globs separated by spaces, ^ to leave one out."), "");
    _primitiveAttributes = patternKnob(kPyroSourceParamPrimitiveAttributes, tr("Primitive Attributes"),
                                       tr("The primitive attributes copied from the polygon each point landed on: names or globs separated by spaces, ^ to leave one out."), "");
    _detailAttributes = patternKnob(kPyroSourceParamDetailAttributes, tr("Detail Attributes"),
                                    tr("The detail attributes copied from the input onto the scattered points' geometry: names or globs separated by spaces, ^ to leave one out."), "*");

    KnobDoublePtr deformRadius = createKnob<KnobDouble>(tr("Deform Radius").toStdString());
    deformRadius->setName(kPyroSourceParamDeformRadius);
    deformRadius->setHintToolTip(tr("With a rest geometry, the size of the neighbourhood of rest points that carries each scattered point to the deformed geometry. "
                                    "The neighbourhood's stretch scales the point's pscale.")
                                     .toStdString());
    deformRadius->setDefaultValue(0.2);
    deformRadius->setMinimum(0.);
    deformRadius->setDisplayMinimum(0.);
    deformRadius->setDisplayMaximum(2.);
    page->addKnob(deformRadius);
    _deformRadius = deformRadius;

    KnobIntPtr minimumPoints = createKnob<KnobInt>(tr("Minimum Points").toStdString());
    minimumPoints->setName(kPyroSourceParamMinimumPoints);
    minimumPoints->setHintToolTip(tr("With a rest geometry, if fewer rest points than this lie within Deform Radius, the search grows to reach this many.").toStdString());
    minimumPoints->setDefaultValue(5);
    minimumPoints->setMinimum(1);
    minimumPoints->setDisplayMinimum(1);
    minimumPoints->setDisplayMaximum(64);
    page->addKnob(minimumPoints);
    _minimumPoints = minimumPoints;

    KnobIntPtr maximumPoints = createKnob<KnobInt>(tr("Maximum Points").toStdString());
    maximumPoints->setName(kPyroSourceParamMaximumPoints);
    maximumPoints->setHintToolTip(tr("With a rest geometry, the most rest points used to deform each scattered point. When more lie within Deform Radius, the nearest this many are used.").toStdString());
    maximumPoints->setDefaultValue(50);
    maximumPoints->setMinimum(1);
    maximumPoints->setDisplayMinimum(1);
    maximumPoints->setDisplayMaximum(256);
    page->addKnob(maximumPoints);
    _maximumPoints = maximumPoints;

    KnobIntPtr seed = createKnob<KnobInt>(tr("Seed").toStdString());
    seed->setName(kPyroSourceParamSeed);
    seed->setHintToolTip(tr("Changes the random placement. The same seed always places the same points.").toStdString());
    seed->setDefaultValue(0);
    page->addKnob(seed);
    _seed = seed;

    _entries.create(this, page);
    updateVisibility();
} // PyroSource::initializeKnobs

void
PyroSource::updateEntryVisibility(int block)
{
    const KnobChoicePtr attribute = _entries.getKnob<KnobChoice>(block, kPyroSourceEntryAttribute);
    const int index = attribute ? attribute->getValue() : 0;
    const std::vector<PyroSourceCommonAttribute>& common = pyroSourceCommonAttributes();
    const bool custom = index <= 0 || (std::size_t)index > common.size();
    bool vector = false;
    if (custom) {
        const KnobBoolPtr v = _entries.getKnob<KnobBool>(block, kPyroSourceEntryVectorAttribute);
        vector = v && v->getValue();
    } else {
        vector = common[(std::size_t)index - 1].vector;
    }
    const auto setSecret = [&](const char* stem, bool secret) {
        if (const KnobIPtr k = _entries.getKnob(block, stem)) {
            k->setSecret(secret);
        }
    };
    setSecret(kPyroSourceEntryVectorAttribute, !custom);
    setSecret(kPyroSourceEntryName, !custom);
    setSecret(kPyroSourceEntryDefaultValue, vector);
    setSecret(kPyroSourceEntryDefaultVector, !vector);
}

void
PyroSource::updateVisibility()
{
    const KnobChoicePtr mode = _mode.lock();
    if (mode) {
        const int m = mode->getValue();
        const bool surface = m == (int)ePyroSourceModeSurfaceScatter;
        const bool keep = m == (int)ePyroSourceModeKeepInput;
        const bool volume = m == (int)ePyroSourceModeVolumeScatter;
        const bool deform = volume && getInput(1);
        const KnobBoolPtr useDensity = _useDensityAttribute.lock();
        if (useDensity) {
            useDensity->setSecret(!surface);
        }
        if (const KnobStringPtr k = _densityAttribute.lock()) {
            k->setSecret(!surface || !useDensity || !useDensity->getValue());
        }
        for (const KnobStringWPtr* weak : { &_pointAttributes, &_vertexAttributes, &_primitiveAttributes, &_detailAttributes }) {
            if (const KnobStringPtr k = weak->lock()) {
                k->setSecret(!surface);
            }
        }
        if (const KnobDoublePtr k = _deformRadius.lock()) {
            k->setSecret(!deform);
        }
        if (const KnobIntPtr k = _minimumPoints.lock()) {
            k->setSecret(!deform);
        }
        if (const KnobIntPtr k = _maximumPoints.lock()) {
            k->setSecret(!deform);
        }
        if (const KnobIntPtr k = _seed.lock()) {
            k->setSecret(keep);
        }
    }
    const int count = _entries.getBlockCount();
    for (int block = 1; block <= count; ++block) {
        updateEntryVisibility(block);
    }
}

void
PyroSource::applyInitialize(PyroSourceInitializeEnum preset)
{
    const std::vector<PyroSourceAttribute> attributes = pyroSourcePresetAttributes(preset);
    const KnobIntPtr count = _entries.getCountKnob();
    if (attributes.empty() || !count) {
        return;
    }
    count->setValue((int)attributes.size());
    _entries.onKnobsLoaded();
    for (std::size_t i = 0; i < attributes.size(); ++i) {
        const int block = (int)i + 1;
        const PyroSourceAttribute& a = attributes[i];
        if (const KnobChoicePtr k = _entries.getKnob<KnobChoice>(block, kPyroSourceEntryAttribute)) {
            k->setValue(commonAttributeMenuIndex(a.name));
        }
        if (const KnobStringPtr k = _entries.getKnob<KnobString>(block, kPyroSourceEntryName)) {
            k->setValue(a.name);
        }
        if (const KnobBoolPtr k = _entries.getKnob<KnobBool>(block, kPyroSourceEntryVectorAttribute)) {
            k->setValue(a.vector);
        }
        if (const KnobDoublePtr k = _entries.getKnob<KnobDouble>(block, kPyroSourceEntryDefaultValue)) {
            k->setValue(a.defaultValue[0]);
        }
        if (const KnobDoublePtr k = _entries.getKnob<KnobDouble>(block, kPyroSourceEntryDefaultVector)) {
            for (int d = 0; d < 3; ++d) {
                k->setValue(a.defaultValue[(std::size_t)d], ViewSpec::all(), d);
            }
        }
        if (const KnobDoublePtr k = _entries.getKnob<KnobDouble>(block, kPyroSourceEntryScale)) {
            k->setValue(a.scale);
        }
    }
    updateVisibility();
}

void
PyroSource::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    _entries.onKnobsAboutToBeLoaded(serialization);
}

void
PyroSource::onKnobsLoaded()
{
    _entries.onKnobsLoaded();
    updateVisibility();
}

void
PyroSource::onInputChanged(int /*inputNo*/)
{
    updateVisibility();
}

bool
PyroSource::knobChanged(KnobI* k,
                        ValueChangedReasonEnum reason,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    if (_entries.onKnobChanged(k)) {
        updateVisibility();

        return true;
    }
    const int block = _entries.blockOfKnob(k);
    if (block > 0) {
        updateEntryVisibility(block);

        return true;
    }
    const KnobChoicePtr initialize = _initialize.lock();
    if (initialize && k == initialize.get()) {
        // A load restores the saved Attributes list; an edit from the panel or a script replaces it.
        const NodePtr node = getNode();
        const bool restoring = node && node->isRestoringKnobs();
        if (!restoring && (reason != eValueChangedReasonTimeChanged) && (reason != eValueChangedReasonSlaveRefresh)) {
            const int preset = initialize->getValue();
            if (preset >= ePyroSourceInitializeCustom && preset <= ePyroSourceInitializeColor) {
                applyInitialize((PyroSourceInitializeEnum)preset);
            }
        }

        return true;
    }
    const KnobChoicePtr mode = _mode.lock();
    const KnobBoolPtr useDensity = _useDensityAttribute.lock();
    if ((mode && k == mode.get()) || (useDensity && k == useDensity.get())) {
        updateVisibility();

        return true;
    }

    return false;
}

PyroSourceParams
PyroSource::readParams(double time,
                       ViewSpec view) const
{
    PyroSourceParams p;
    p.group = valueAt<std::string>(_group, p.group, time, view);
    p.groupType = (PyroSourceGroupTypeEnum)std::clamp(valueAt<int>(_groupType, (int)p.groupType, time, view), 0, (int)ePyroSourceGroupPrimitives);
    p.mode = (PyroSourceModeEnum)std::clamp(valueAt<int>(_mode, (int)p.mode, time, view), 0, (int)ePyroSourceModeVolumeScatter);
    p.particleSeparation = valueAt<double>(_particleSeparation, p.particleSeparation, time, view);
    p.particleScale = valueAt<double>(_particleScale, p.particleScale, time, view);
    p.useDensityAttribute = valueAt<bool>(_useDensityAttribute, p.useDensityAttribute, time, view);
    p.densityAttribute = valueAt<std::string>(_densityAttribute, p.densityAttribute, time, view);
    p.pointAttributes = valueAt<std::string>(_pointAttributes, p.pointAttributes, time, view);
    p.vertexAttributes = valueAt<std::string>(_vertexAttributes, p.vertexAttributes, time, view);
    p.primitiveAttributes = valueAt<std::string>(_primitiveAttributes, p.primitiveAttributes, time, view);
    p.detailAttributes = valueAt<std::string>(_detailAttributes, p.detailAttributes, time, view);
    p.deformRadius = valueAt<double>(_deformRadius, p.deformRadius, time, view);
    p.minimumPoints = valueAt<int>(_minimumPoints, p.minimumPoints, time, view);
    p.maximumPoints = valueAt<int>(_maximumPoints, p.maximumPoints, time, view);
    p.seed = valueAt<int>(_seed, p.seed, time, view);

    p.attributes.clear();
    const std::vector<PyroSourceCommonAttribute>& common = pyroSourceCommonAttributes();
    const NativeKnobRepeat& r = _entries;
    const int count = _entries.getBlockCount();
    for (int block = 1; block <= count; ++block) {
        PyroSourceAttribute a;
        const int index = entryValue<KnobChoice>(r, block, kPyroSourceEntryAttribute, 0, time, view);
        if (index >= 1 && (std::size_t)index <= common.size()) {
            a.name = common[(std::size_t)index - 1].name;
            a.vector = common[(std::size_t)index - 1].vector;
        } else {
            a.name = entryValue<KnobString>(r, block, kPyroSourceEntryName, std::string(), time, view);
            a.vector = entryValue<KnobBool>(r, block, kPyroSourceEntryVectorAttribute, false, time, view);
        }
        if (a.vector) {
            for (int d = 0; d < 3; ++d) {
                a.defaultValue[(std::size_t)d] = entryValue<KnobDouble>(r, block, kPyroSourceEntryDefaultVector, 1., time, view, d);
            }
        } else {
            a.defaultValue[0] = entryValue<KnobDouble>(r, block, kPyroSourceEntryDefaultValue, 1., time, view);
        }
        a.scale = entryValue<KnobDouble>(r, block, kPyroSourceEntryScale, 1., time, view);
        p.attributes.push_back(std::move(a));
    }

    return p;
}

StatusEnum
PyroSource::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    const GeoDetailConstPtr source = args.getInputDetail(0);
    if (!source) {
        if (errorMessage) {
            *errorMessage = tr("PyroSource needs geometry on its Source input.").toStdString();
        }

        return eStatusFailed;
    }
    const GeoDetailConstPtr rest = args.getInputDetail(1);
    const PyroSourceParams params = readParams(args.time, args.view);

    const std::function<bool()> stop = [this]() {
        return aborted();
    };
    PyroSourceReport report;
    const StatusEnum status = renderGeometryGenerator([&](GeoDetailBuilder& detail, std::string* error) {
        try {
            return pyroSourceGeometry(*source, rest.get(), params, detail, &report, error, stop) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);

    if (status != eStatusOK || report.warnings.empty()) {
        clearPersistentMessage(false);

        return status;
    }
    std::string text;
    for (const std::string& w : report.warnings) {
        text += (text.empty() ? "" : "\n") + w;
    }
    setPersistentMessage(eMessageTypeWarning, text);

    return status;
}

NATRON_NAMESPACE_EXIT
