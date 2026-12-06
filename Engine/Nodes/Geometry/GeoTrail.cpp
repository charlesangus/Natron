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

#include "GeoTrail.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <numbers>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <QObject>
#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"

NATRON_NAMESPACE_ENTER

namespace {
using GeoAttribOps::Vec3;

constexpr double kDefaultFramesPerSecond = 24.;

double
clampToRange(const GeoTrailParams& p,
             double frame)
{
    if (!p.evaluateWithinFrameRange || !(p.firstFrame <= p.lastFrame)) {
        return frame;
    }

    return std::clamp(frame, p.firstFrame, p.lastFrame);
}

struct VelocityFrames {
    double prev;
    double next;
};

VelocityFrames
velocityFrames(const GeoTrailParams& p,
               double time)
{
    VelocityFrames f;
    f.prev = p.velocityApproximation == eGeoTrailVelocityForward ? time : clampToRange(p, time - 1.);
    f.next = p.velocityApproximation == eGeoTrailVelocityBackward ? time : clampToRange(p, time + 1.);

    return f;
}

// The frame of each copy, the current frame's first.
std::vector<double>
copyFrames(const GeoTrailParams& p,
           double time)
{
    const int length = std::max(0, p.trailLength);
    const int increment = std::max(1, p.trailIncrement);
    std::vector<double> frames;
    frames.reserve((std::size_t)length + 1);
    frames.push_back(time);
    for (int k = 1; k <= length; ++k) {
        frames.push_back(clampToRange(p, time - (double)k * (double)increment));
    }

    return frames;
}

bool
isKeyAttribute(const GeoAttribute& a)
{
    return !a.isArray() && a.tupleSize() == 1
        && (a.storage() == eGeoStorageInt32 || a.storage() == eGeoStorageInt64 || a.storage() == eGeoStorageString);
}

std::int64_t
intKey(const GeoAttribute& a,
       std::size_t offset)
{
    return a.storage() == eGeoStorageInt64 ? a.get<std::int64_t>(offset) : (std::int64_t)a.get<std::int32_t>(offset);
}

// Pairs each live point of the current frame with a live point of another frame.
class PointMatcher {
public:
    PointMatcher(const GeoDetail& current,
                 const GeoTrailParams& p)
        : _count(geoLiveOffsets(current.pointMap()).size())
    {
        if (!p.matchByAttribute || p.attributeToMatch.empty()) {
            return;
        }
        const GeoAttribute* a = current.findAttribute(eGeoAttribClassPoint, p.attributeToMatch);
        if (!a || !isKeyAttribute(*a)) {
            return;
        }
        _byAttribute = true;
        _name = p.attributeToMatch;
        _isString = a->storage() == eGeoStorageString;
        const std::vector<std::size_t> live = geoLiveOffsets(current.pointMap());
        for (std::size_t off : live) {
            if (_isString) {
                _stringKeys.emplace_back(a->getString(off));
            } else {
                _intKeys.push_back(intKey(*a, off));
            }
        }
    }

    bool byAttribute() const
    {
        return _byAttribute;
    }

    std::size_t count() const
    {
        return _count;
    }

    std::vector<std::ptrdiff_t> identity() const
    {
        std::vector<std::ptrdiff_t> out(_count);
        for (std::size_t i = 0; i < _count; ++i) {
            out[i] = (std::ptrdiff_t)i;
        }

        return out;
    }

    // The live index in @p other of each current point, -1 for none.
    std::vector<std::ptrdiff_t> match(const GeoDetail& other) const
    {
        const std::vector<std::size_t> live = geoLiveOffsets(other.pointMap());
        std::vector<std::ptrdiff_t> out(_count, -1);
        if (!_byAttribute) {
            for (std::size_t i = 0; i < _count && i < live.size(); ++i) {
                out[i] = (std::ptrdiff_t)i;
            }

            return out;
        }
        const GeoAttribute* a = other.findAttribute(eGeoAttribClassPoint, _name);
        if (!a || !isKeyAttribute(*a) || ((a->storage() == eGeoStorageString) != _isString)) {
            return out;
        }
        if (_isString) {
            std::unordered_map<std::string, std::ptrdiff_t> index;
            for (std::size_t j = 0; j < live.size(); ++j) {
                index.emplace(std::string(a->getString(live[j])), (std::ptrdiff_t)j);
            }
            for (std::size_t i = 0; i < _count; ++i) {
                const auto it = index.find(_stringKeys[i]);
                if (it != index.end()) {
                    out[i] = it->second;
                }
            }
        } else {
            std::unordered_map<std::int64_t, std::ptrdiff_t> index;
            for (std::size_t j = 0; j < live.size(); ++j) {
                index.emplace(intKey(*a, live[j]), (std::ptrdiff_t)j);
            }
            for (std::size_t i = 0; i < _count; ++i) {
                const auto it = index.find(_intKeys[i]);
                if (it != index.end()) {
                    out[i] = it->second;
                }
            }
        }

        return out;
    }

private:
    std::size_t _count = 0;
    bool _byAttribute = false;
    bool _isString = false;
    std::string _name;
    std::vector<std::int64_t> _intKeys;
    std::vector<std::string> _stringKeys;
};

// Live points in element-number order, with their positions and, when present, N.
struct FrameSample {
    GeoDetailConstPtr detail;
    std::vector<std::size_t> live;
    std::vector<Vec3> positions;
    std::vector<double> normals;
    bool hasNormals = false;

    Vec3 position(std::ptrdiff_t index) const
    {
        return positions[live[(std::size_t)index]];
    }

    Vec3 normal(std::ptrdiff_t index) const
    {
        const std::size_t o = live[(std::size_t)index] * 3;

        return { normals[o], normals[o + 1], normals[o + 2] };
    }
};

FrameSample
sampleOf(const GeoDetailConstPtr& detail,
         bool wantNormals)
{
    FrameSample s;
    s.detail = detail;
    s.live = geoLiveOffsets(detail->pointMap());
    s.positions = geoPointPositions(*detail);
    if (wantNormals) {
        const GeoAttribute* n = detail->findAttribute(eGeoAttribClassPoint, "N");
        if (n && !n->isArray() && n->tupleSize() == 3 && (n->storage() == eGeoStorageFloat32 || n->storage() == eGeoStorageFloat64)) {
            GeoAttribOps::readAll(*n, s.normals);
            s.hasNormals = true;
        }
    }

    return s;
}

} // anonymous namespace

struct GeoTrailFrameEntry {
    GeoDetailConstPtr source;
    std::mutex mutex;
    std::shared_ptr<const FrameSample> sample;
    bool sampleHasNormals = false;
    GeoDetailConstPtr stripped;
};

namespace {
std::shared_ptr<const FrameSample>
entrySample(GeoTrailFrameEntry& entry,
            bool wantNormals)
{
    std::lock_guard<std::mutex> lock(entry.mutex);
    if (!entry.sample || (wantNormals && !entry.sampleHasNormals)) {
        entry.sample = std::make_shared<const FrameSample>(sampleOf(entry.source, wantNormals));
        entry.sampleHasNormals = wantNormals;
    }

    return entry.sample;
}

GeoDetailConstPtr
entryWithoutPrimitives(GeoTrailFrameEntry& entry)
{
    std::lock_guard<std::mutex> lock(entry.mutex);
    if (!entry.stripped) {
        GeoDetailBuilder b(*entry.source);
        std::vector<GeoOffset> prims;
        for (std::size_t off : geoLiveOffsets(b.detail().primitiveMap())) {
            prims.push_back((GeoOffset)off);
        }
        b.deletePrimitives(prims, false);
        entry.stripped = std::make_shared<const GeoDetail>(b.finish());
    }

    return entry.stripped;
}

GeoAttribute&
replaceAttribute(GeoDetailBuilder& b,
                 const GeoAttributeDesc& desc)
{
    const GeoAttribute* existing = b.detail().findAttribute(eGeoAttribClassPoint, desc.name);
    if (existing && !(existing->desc() == desc)) {
        b.removeAttribute(eGeoAttribClassPoint, desc.name);
    }
    if (GeoAttribute* a = b.attributeForWriting(eGeoAttribClassPoint, desc.name)) {
        return *a;
    }

    return b.addAttribute(eGeoAttribClassPoint, desc);
}

GeoAttribute&
vectorAttribute(GeoDetailBuilder& b,
                const std::string& name)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 3;
    desc.typeInfo = eGeoTypeInfoVector;

    return replaceAttribute(b, desc);
}

void
setVector(GeoAttribute& a,
          std::size_t offset,
          const Vec3& v)
{
    const float f[3] = { (float)v[0], (float)v[1], (float)v[2] };
    a.setTuple<float>(offset, std::span<const float>(f, 3));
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

// The rotation turning n0 into n1, as axis times angle in radians.
Vec3
rotationBetween(const Vec3& n0,
                const Vec3& n1)
{
    const double l0 = std::sqrt(dot(n0, n0));
    const double l1 = std::sqrt(dot(n1, n1));
    if (!(l0 > 0.) || !(l1 > 0.)) {
        return { 0., 0., 0. };
    }
    const Vec3 axis = cross(n0, n1);
    const double s = std::sqrt(dot(axis, axis)) / (l0 * l1);
    const double c = dot(n0, n1) / (l0 * l1);
    if (!(s > 1e-12)) {
        if (!(c < 0.)) {
            return { 0., 0., 0. };
        }
        // A half turn has no unique axis; take the one perpendicular to n0 along its smallest
        // component so the choice is stable.
        std::size_t smallest = 0;
        for (std::size_t c2 = 1; c2 < 3; ++c2) {
            if (std::abs(n0[c2]) < std::abs(n0[smallest])) {
                smallest = c2;
            }
        }
        Vec3 unit = { 0., 0., 0. };
        unit[smallest] = 1.;
        const Vec3 half = cross(n0, unit);
        const double length = std::sqrt(dot(half, half));
        const double scale = std::numbers::pi / length;

        return { half[0] * scale, half[1] * scale, half[2] * scale };
    }
    const double angle = std::atan2(s, c);
    const double scale = angle / (s * l0 * l1);

    return { axis[0] * scale, axis[1] * scale, axis[2] * scale };
}

std::string
unmatchedWarning(const PointMatcher& matcher,
                 const std::string& attributeName,
                 std::size_t unmatched,
                 bool countChanges,
                 const char* consequence)
{
    if (matcher.byAttribute()) {
        if (unmatched == 0) {
            return std::string();
        }

        return std::to_string(unmatched) + " points have no point with the same " + attributeName + " at a frame they need and " + consequence + ".";
    }
    if (!countChanges) {
        return std::string();
    }

    return "The point count changes between frames and points are matched by point number, with no " + attributeName + " attribute: "
        + std::to_string(unmatched) + " points have no match and " + consequence + ".";
}

bool
computeVelocity(const GeoTrailParams& p,
                double time,
                double fps,
                const std::function<std::shared_ptr<const FrameSample>(double, bool)>& sampleAt,
                GeoDetailConstPtr* output,
                std::vector<std::string>* warnings,
                std::string* error)
{
    if (!geoIsValidAttribName(p.velocityAttribute) || p.velocityAttribute == GeoDetail::kPositionName) {
        *error = "GeoTrail cannot write the velocity attribute \"" + p.velocityAttribute + "\".";

        return false;
    }
    if (p.computeAcceleration && (!geoIsValidAttribName(p.accelerationAttribute) || p.accelerationAttribute == GeoDetail::kPositionName)) {
        *error = "GeoTrail cannot write the acceleration attribute \"" + p.accelerationAttribute + "\".";

        return false;
    }
    if (p.computeAcceleration && p.accelerationAttribute == p.velocityAttribute) {
        *error = "GeoTrail's velocity and acceleration attributes are both named \"" + p.velocityAttribute + "\"; give them different names.";

        return false;
    }
    if (p.computeAngularVelocity) {
        const std::string angularName = kGeoTrailAngularVelocityAttr;
        if (p.velocityAttribute == angularName || (p.computeAcceleration && p.accelerationAttribute == angularName)) {
            *error = "GeoTrail writes angular velocity to \"" + angularName + "\", so the velocity and acceleration attributes cannot use that name.";

            return false;
        }
    }
    const VelocityFrames frames = velocityFrames(p, time);
    const std::shared_ptr<const FrameSample> currentHolder = sampleAt(time, p.computeAngularVelocity);
    const std::shared_ptr<const FrameSample> prevHolder = frames.prev == time ? currentHolder : sampleAt(frames.prev, p.computeAngularVelocity);
    const std::shared_ptr<const FrameSample> nextHolder = frames.next == time ? currentHolder : sampleAt(frames.next, p.computeAngularVelocity);
    const FrameSample& current = *currentHolder;
    const FrameSample& prev = *prevHolder;
    const FrameSample& next = *nextHolder;

    const PointMatcher matcher(*current.detail, p);
    const std::vector<std::ptrdiff_t> prevMatch = frames.prev == time ? matcher.identity() : matcher.match(*prev.detail);
    const std::vector<std::ptrdiff_t> nextMatch = frames.next == time ? matcher.identity() : matcher.match(*next.detail);

    const double span = frames.next - frames.prev;
    const double h0 = time - frames.prev;
    const double h1 = frames.next - time;
    const bool central = p.velocityApproximation == eGeoTrailVelocityCentral && h0 > 0. && h1 > 0.;
    const bool angular = p.computeAngularVelocity && prev.hasNormals && next.hasNormals;

    GeoDetailBuilder b(*current.detail);
    GeoAttribute* const velocity = &vectorAttribute(b, p.velocityAttribute);
    GeoAttribute* acceleration = p.computeAcceleration ? &vectorAttribute(b, p.accelerationAttribute) : nullptr;
    GeoAttribute* angularVelocity = p.computeAngularVelocity ? &vectorAttribute(b, kGeoTrailAngularVelocityAttr) : nullptr;

    std::size_t unmatched = 0;
    const Vec3 zero = { 0., 0., 0. };
    for (std::size_t i = 0; i < matcher.count(); ++i) {
        const std::size_t offset = current.live[i];
        const std::ptrdiff_t pi = prevMatch[i];
        const std::ptrdiff_t ni = nextMatch[i];
        Vec3 v = zero;
        Vec3 a = zero;
        Vec3 w = zero;
        if (pi < 0 || ni < 0) {
            ++unmatched;
        } else if (span > 0.) {
            const Vec3 pp = prev.position(pi);
            const Vec3 pn = next.position(ni);
            const double k = fps * p.velocityScale / span;
            for (std::size_t c = 0; c < 3; ++c) {
                v[c] = (pn[c] - pp[c]) * k;
            }
            if (central) {
                const Vec3 pc = current.positions[offset];
                for (std::size_t c = 0; c < 3; ++c) {
                    a[c] = ((pn[c] - pc[c]) / h1 - (pc[c] - pp[c]) / h0) / (0.5 * (h0 + h1)) * fps * fps;
                }
            }
            if (angular) {
                const Vec3 turn = rotationBetween(prev.normal(pi), next.normal(ni));
                for (std::size_t c = 0; c < 3; ++c) {
                    w[c] = turn[c] * fps / span;
                }
            }
        }
        setVector(*velocity, offset, v);
        if (acceleration) {
            setVector(*acceleration, offset, a);
        }
        if (angularVelocity) {
            setVector(*angularVelocity, offset, w);
        }
    }

    const bool countChanges = prev.live.size() != current.live.size() || next.live.size() != current.live.size();
    const std::string warning = unmatchedWarning(matcher, p.attributeToMatch.empty() ? std::string("id") : p.attributeToMatch, unmatched, countChanges, "get zero velocity");
    if (!warning.empty()) {
        warnings->push_back(warning);
    }
    if (p.computeAngularVelocity && !angular) {
        warnings->push_back("Angular velocity needs a vector N point attribute; w is zero.");
    }
    *output = std::make_shared<const GeoDetail>(b.finish());

    return true;
} // computeVelocity

bool
isMeshConnectivity(GeoTrailConnectivityEnum c)
{
    return c == eGeoTrailConnectivityQuads || c == eGeoTrailConnectivityTriangles;
}

bool
buildTrail(const GeoTrailParams& p,
           double time,
           const std::function<GeoDetailConstPtr(double)>& at,
           const std::function<GeoDetailConstPtr(double)>& withoutPrimitives,
           GeoDetailConstPtr* output,
           std::vector<std::string>* warnings)
{
    const bool connect = p.resultType == eGeoTrailResultConnectAsPolylines || p.resultType == eGeoTrailResultConnectAsMesh;
    const std::vector<double> frames = copyFrames(p, time);
    const GeoDetailConstPtr current = at(time);

    std::vector<GeoDetailConstPtr> copies;
    copies.reserve(frames.size());
    for (double f : frames) {
        copies.push_back(connect ? withoutPrimitives(f) : at(f));
    }
    std::vector<std::size_t> liveCounts;
    for (const GeoDetailConstPtr& copy : copies) {
        liveCounts.push_back(geoLiveOffsets(copy->pointMap()).size());
    }

    GeoDetail merged = GeoMerge::merge(copies, warnings);
    const std::vector<std::size_t> mergedLive = geoLiveOffsets(merged.pointMap());
    GeoDetailBuilder b(std::move(merged));

    GeoAttributeDesc frameDesc;
    frameDesc.name = kGeoTrailFrameAttr;
    frameDesc.storage = eGeoStorageInt32;
    GeoAttribute* frameAttr = &replaceAttribute(b, frameDesc);
    std::vector<std::size_t> starts(frames.size(), 0);
    for (std::size_t k = 0; k < frames.size(); ++k) {
        starts[k] = k == 0 ? 0 : starts[k - 1] + liveCounts[k - 1];
        for (std::size_t j = 0; j < liveCounts[k]; ++j) {
            frameAttr->set<std::int32_t>(mergedLive[starts[k] + j], (std::int32_t)k);
        }
    }
    if (!connect) {
        *output = std::make_shared<const GeoDetail>(b.finish());

        return true;
    }

    const PointMatcher matcher(*current, p);
    std::vector<std::vector<std::ptrdiff_t>> matches(frames.size());
    bool countChanges = false;
    for (std::size_t k = 0; k < frames.size(); ++k) {
        matches[k] = k == 0 ? matcher.identity() : matcher.match(*at(frames[k]));
        countChanges = countChanges || liveCounts[k] != liveCounts[0];
    }

    const std::size_t rows = frames.size();
    const std::size_t columns = matcher.count();
    constexpr std::size_t kNone = (std::size_t)-1;
    // Index into the merged live points of the grid cell: row 0 is the oldest frame.
    const auto cell = [&](std::size_t r, std::size_t i) {
        const std::size_t k = rows - 1 - r;
        const std::ptrdiff_t j = matches[k][i];

        return j < 0 ? kNone : starts[k] + (std::size_t)j;
    };

    std::vector<char> used(mergedLive.size(), 0);
    std::size_t unmatched = 0;
    std::vector<GeoOffset> line;
    const auto emit = [&](GeoPrimitiveTypeEnum type, std::initializer_list<std::size_t> indices) {
        line.clear();
        for (std::size_t index : indices) {
            line.push_back((GeoOffset)mergedLive[index]);
            used[index] = 1;
        }
        b.appendPrimitive(type, line);
    };
    const auto flushLine = [&](const std::vector<std::size_t>& indices, bool close) {
        if (indices.size() < 2) {
            return;
        }
        line.clear();
        for (std::size_t index : indices) {
            line.push_back((GeoOffset)mergedLive[index]);
            used[index] = 1;
        }
        if (close && indices.size() >= 3) {
            line.push_back(line.front());
        }
        b.appendPrimitive(eGeoPrimitivePolyline, line);
    };

    for (std::size_t i = 0; i < columns; ++i) {
        for (std::size_t r = 0; r < rows; ++r) {
            if (cell(r, i) == kNone) {
                ++unmatched;
                break;
            }
        }
    }

    const bool meshMode = p.resultType == eGeoTrailResultConnectAsMesh;
    const GeoTrailConnectivityEnum connectivity = meshMode ? p.connectivity : eGeoTrailConnectivityColumns;
    std::vector<std::size_t> indices;
    // A missing cell ends the line; joining across it would draw an edge through a frame or
    // column the point is absent from.
    const auto flushRuns = [&](std::size_t length, const auto& cellAt, bool close) {
        indices.clear();
        bool broken = false;
        for (std::size_t n = 0; n < length; ++n) {
            const std::size_t index = cellAt(n);
            if (index == kNone) {
                broken = true;
                flushLine(indices, false);
                indices.clear();
            } else {
                indices.push_back(index);
            }
        }
        flushLine(indices, close && !broken);
    };
    if (connectivity == eGeoTrailConnectivityColumns || connectivity == eGeoTrailConnectivityRowsAndColumns) {
        for (std::size_t i = 0; i < columns; ++i) {
            flushRuns(rows, [&](std::size_t r) { return cell(r, i); }, false);
        }
    }
    if (connectivity == eGeoTrailConnectivityRows || connectivity == eGeoTrailConnectivityRowsAndColumns) {
        for (std::size_t r = 0; r < rows; ++r) {
            flushRuns(columns, [&](std::size_t i) { return cell(r, i); }, p.closeRows);
        }
    }
    if (isMeshConnectivity(connectivity)) {
        const bool wrap = p.closeRows && columns >= 3;
        const std::size_t cellsPerRow = wrap ? columns : (columns > 0 ? columns - 1 : 0);
        for (std::size_t r = 0; r + 1 < rows; ++r) {
            for (std::size_t i = 0; i < cellsPerRow; ++i) {
                const std::size_t i2 = (i + 1) % columns;
                const std::size_t a = cell(r, i);
                const std::size_t bb = cell(r, i2);
                const std::size_t c = cell(r + 1, i2);
                const std::size_t d = cell(r + 1, i);
                if (a == kNone || bb == kNone || c == kNone || d == kNone) {
                    continue;
                }
                if (connectivity == eGeoTrailConnectivityQuads) {
                    emit(eGeoPrimitivePolygon, { a, bb, c, d });
                } else {
                    emit(eGeoPrimitivePolygon, { a, bb, c });
                    emit(eGeoPrimitivePolygon, { a, c, d });
                }
            }
        }
    }

    std::vector<GeoOffset> unused;
    for (std::size_t index = 0; index < mergedLive.size(); ++index) {
        if (!used[index]) {
            unused.push_back((GeoOffset)mergedLive[index]);
        }
    }
    if (!unused.empty()) {
        b.deletePoints(unused);
    }

    const std::string warning = unmatchedWarning(matcher, p.attributeToMatch.empty() ? std::string("id") : p.attributeToMatch, unmatched, countChanges, "leave gaps in their lines and cells");
    if (!warning.empty()) {
        warnings->push_back(warning);
    }
    *output = std::make_shared<const GeoDetail>(b.finish());

    return true;
} // buildTrail

std::vector<ChoiceOption>
resultTypeOptions()
{
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("preserveOriginal", QObject::tr("Preserve Original").toStdString(),
                                   QObject::tr("The current geometry merged with copies of the geometry at earlier frames.").toStdString()));
    options.push_back(ChoiceOption("connectAsPolylines", QObject::tr("Connect as Polylines").toStdString(),
                                   QObject::tr("One polyline per point through its positions at the trail frames.").toStdString()));
    options.push_back(ChoiceOption("connectAsMesh", QObject::tr("Connect as Mesh").toStdString(),
                                   QObject::tr("The trail points joined across points and frames as a mesh, as set by Connectivity.").toStdString()));
    options.push_back(ChoiceOption("computeVelocity", QObject::tr("Compute Velocity").toStdString(),
                                   QObject::tr("The current geometry with a velocity point attribute from the neighbouring frames.").toStdString()));

    return options;
}

std::vector<ChoiceOption>
connectivityOptions()
{
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("rows", QObject::tr("Rows").toStdString(),
                                   QObject::tr("One polyline per frame through all the points.").toStdString()));
    options.push_back(ChoiceOption("columns", QObject::tr("Columns").toStdString(),
                                   QObject::tr("One polyline per point through the frames.").toStdString()));
    options.push_back(ChoiceOption("rowsAndColumns", QObject::tr("Rows and Columns").toStdString(),
                                   QObject::tr("Both the row and the column polylines.").toStdString()));
    options.push_back(ChoiceOption("quads", QObject::tr("Quads").toStdString(),
                                   QObject::tr("One quadrilateral between every two neighbouring points and frames.").toStdString()));
    options.push_back(ChoiceOption("triangles", QObject::tr("Triangles").toStdString(),
                                   QObject::tr("Two triangles between every two neighbouring points and frames.").toStdString()));

    return options;
}

std::vector<ChoiceOption>
approximationOptions()
{
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("backwardDifference", QObject::tr("Backward Difference").toStdString(),
                                   QObject::tr("From the previous frame to the current one.").toStdString()));
    options.push_back(ChoiceOption("centralDifference", QObject::tr("Central Difference").toStdString(),
                                   QObject::tr("From the previous frame to the next one; usually the most accurate.").toStdString()));
    options.push_back(ChoiceOption("forwardDifference", QObject::tr("Forward Difference").toStdString(),
                                   QObject::tr("From the current frame to the next one.").toStdString()));

    return options;
}
} // anonymous namespace

void
GeoTrailFrameStore::setCapacity(std::size_t frames)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _capacity = frames;
    while (_entries.size() > _capacity) {
        _entries.erase(_entries.begin());
    }
}

std::size_t
GeoTrailFrameStore::capacity() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _capacity;
}

void
GeoTrailFrameStore::clear()
{
    std::lock_guard<std::mutex> lock(_mutex);
    _entries.clear();
}

std::size_t
GeoTrailFrameStore::size() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _entries.size();
}

std::shared_ptr<GeoTrailFrameEntry>
GeoTrailFrameStore::acquire(double frame,
                            const GeoDetailConstPtr& source)
{
    std::lock_guard<std::mutex> lock(_mutex);
    const auto it = _entries.find(frame);
    if (it != _entries.end() && it->second->source == source) {
        return it->second;
    }
    std::shared_ptr<GeoTrailFrameEntry> entry = std::make_shared<GeoTrailFrameEntry>();
    entry->source = source;
    if (_capacity > 0) {
        _entries[frame] = entry;
    }

    return entry;
}

void
GeoTrailFrameStore::trim(double time)
{
    std::lock_guard<std::mutex> lock(_mutex);
    while (_entries.size() > _capacity) {
        auto farthest = _entries.begin();
        for (auto it = _entries.begin(); it != _entries.end(); ++it) {
            if (std::abs(it->first - time) > std::abs(farthest->first - time)) {
                farthest = it;
            }
        }
        _entries.erase(farthest);
    }
}

std::vector<double>
geoTrailFrames(const GeoTrailParams& params,
               double time)
{
    std::set<double> frames;
    frames.insert(time);
    if (params.resultType == eGeoTrailResultComputeVelocity) {
        const VelocityFrames f = velocityFrames(params, time);
        frames.insert(f.prev);
        frames.insert(f.next);
    } else {
        for (double f : copyFrames(params, time)) {
            frames.insert(f);
        }
    }

    return std::vector<double>(frames.begin(), frames.end());
}

bool
geoTrail(const GeoTrailParams& params,
         double time,
         double framesPerSecond,
         const GeoTrailInputs& inputs,
         GeoDetailConstPtr* output,
         std::vector<std::string>* warnings,
         std::string* errorMessage,
         GeoTrailFrameStore* store)
{
    std::string error;
    std::vector<std::string> localWarnings;
    std::vector<std::string>* w = warnings ? warnings : &localWarnings;
    const double fps = (framesPerSecond > 0. && std::isfinite(framesPerSecond)) ? framesPerSecond : kDefaultFramesPerSecond;
    try {
        for (double f : geoTrailFrames(params, time)) {
            const auto it = inputs.find(f);
            if (it == inputs.end() || !it->second) {
                error = "GeoTrail has no input geometry at frame " + std::to_string(f) + ".";
                if (errorMessage) {
                    *errorMessage = error;
                }

                return false;
            }
        }
        GeoTrailFrameStore scratch;
        GeoTrailFrameStore& frameStore = store ? *store : scratch;
        const auto entryAt = [&](double f) { return frameStore.acquire(f, inputs.at(f)); };
        const std::function<GeoDetailConstPtr(double)> at = [&inputs](double f) { return inputs.at(f); };
        const std::function<GeoDetailConstPtr(double)> withoutPrimitives = [&](double f) { return entryWithoutPrimitives(*entryAt(f)); };
        const std::function<std::shared_ptr<const FrameSample>(double, bool)> sampleAt = [&](double f, bool normals) { return entrySample(*entryAt(f), normals); };
        bool ok;
        if (params.resultType == eGeoTrailResultComputeVelocity) {
            ok = computeVelocity(params, time, fps, sampleAt, output, w, &error);
        } else {
            ok = buildTrail(params, time, at, withoutPrimitives, output, w);
        }
        frameStore.trim(time);
        if (!ok && errorMessage) {
            *errorMessage = error;
        }

        return ok;
    } catch (const std::exception& e) {
        if (errorMessage) {
            *errorMessage = e.what();
        }

        return false;
    }
} // geoTrail

GeoTrail::GeoTrail(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoTrail::~GeoTrail()
{
}

const NodeSpec*
GeoTrail::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoTrail::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _resultType = geoOpsAddChoiceKnob(this, page, tr("Result Type"), kGeoTrailParamResultType,
                                      tr("Keep copies of earlier frames, connect each point's earlier positions into a polyline or a "
                                         "mesh, or compute velocities."),
                                      resultTypeOptions(), (int)eGeoTrailResultPreserveOriginal);
    _trailLength = geoOpsAddIntKnob(this, page, tr("Trail Length"), kGeoTrailParamTrailLength,
                                    tr("How many copies of earlier frames follow the current frame's geometry."), 10, 0, INT_MAX, 100);
    _trailIncrement = geoOpsAddIntKnob(this, page, tr("Trail Increment"), kGeoTrailParamTrailIncrement,
                                       tr("Frames between successive copies."), 1, 1, INT_MAX, 10);

    geoOpsAddSeparator(this, page, "connectivitySeparator");
    _connectivity = geoOpsAddChoiceKnob(this, page, tr("Connectivity"), kGeoTrailParamConnectivity,
                                        tr("How Connect as Mesh joins the points: polylines along the rows (one frame's points) or the "
                                           "columns (one point's frames), or quads or triangles between them."),
                                        connectivityOptions(), (int)eGeoTrailConnectivityQuads);
    _closeRows = geoOpsAddBoolKnob(this, page, tr("Close Rows"), kGeoTrailParamCloseRows,
                                   tr("Also join each row's last point to its first, in rows of at least three points."), false);

    const KnobGroupPtr velocityGroup = geoOpsAddGroup(this, page, tr("Velocity"), "velocity", true);
    _velocityGroup = velocityGroup;
    _velocityScale = geoOpsAddDoubleKnob(this, velocityGroup, tr("Velocity Scale"), kGeoTrailParamVelocityScale,
                                         tr("Multiplies the velocity. The change over a frame is already scaled by the project frame "
                                            "rate, so velocities are in units per second."),
                                         1, 1., 0., 2.);
    _velocityApproximation = geoOpsAddChoiceKnob(this, velocityGroup, tr("Velocity Approximation"), kGeoTrailParamVelocityApproximation,
                                                 tr("Which frames the velocity is measured between."), approximationOptions(),
                                                 (int)eGeoTrailVelocityCentral);
    _velocityAttribute = geoOpsAddStringKnob(this, velocityGroup, tr("Velocity Attribute"), kGeoTrailParamVelocityAttribute,
                                             tr("The vector point attribute the velocity is written to. v feeds motion blur once the "
                                                "geometry is in a scene."),
                                             "v");
    _computeAcceleration = geoOpsAddBoolKnob(this, velocityGroup, tr("Compute Acceleration"), kGeoTrailParamComputeAcceleration,
                                             tr("Also write the acceleration, in units per second squared. It is only non-zero with "
                                                "Central Difference."),
                                             false);
    _accelerationAttribute = geoOpsAddStringKnob(this, velocityGroup, tr("Acceleration Attribute"), kGeoTrailParamAccelerationAttribute,
                                                 tr("The vector point attribute the acceleration is written to."), "accel");
    _computeAngularVelocity = geoOpsAddBoolKnob(this, velocityGroup, tr("Compute Angular Velocity"), kGeoTrailParamComputeAngularVelocity,
                                                tr("Also write w, the rotation per second turning each point's N between the frames the "
                                                   "velocity is measured over, as axis times radians. Without N it is zero."),
                                                false);

    const KnobGroupPtr pointMatchingGroup = geoOpsAddGroup(this, page, tr("Point Matching"), "pointMatching", false);
    _matchByAttribute = geoOpsAddBoolKnob(this, pointMatchingGroup, tr("Match by Attribute"), kGeoTrailParamMatchByAttribute,
                                          tr("Pair points across frames by the Attribute to Match when the current frame has it. Off, or "
                                             "without it, points are paired by point number."),
                                          true);
    _attributeToMatch = geoOpsAddStringKnob(this, pointMatchingGroup, tr("Attribute to Match"), kGeoTrailParamAttributeToMatch,
                                            tr("The integer or string point attribute identifying a point across frames."), "id");

    const KnobGroupPtr cacheGroup = geoOpsAddGroup(this, page, tr("Cache"), "cache", false);
    _cacheSize = geoOpsAddIntKnob(this, cacheGroup, tr("Cache Size"), kGeoTrailParamCacheSize,
                                  tr("How many input frames the node keeps the prepared points and geometry of between renders, so "
                                     "stepping through frames only prepares the new ones. The frames farthest from the current one "
                                     "are dropped first; 0 keeps none."),
                                  100, 0, INT_MAX, 1000);
    KnobButtonPtr resetCache = createKnob<KnobButton>(tr("Reset Cache").toStdString());
    resetCache->setName(kGeoTrailParamResetCache);
    resetCache->setHintToolTip(tr("Drops every frame the node keeps between renders.").toStdString());
    cacheGroup->addKnob(resetCache);
    _resetCache = resetCache;
    _evaluateWithinFrameRange = geoOpsAddBoolKnob(this, cacheGroup, tr("Evaluate Within Frame Range"), kGeoTrailParamEvaluateWithinFrameRange,
                                                  tr("Never read the input outside the project frame range: frames before its start or after "
                                                     "its end read the start or the end instead."),
                                                  false);

    updateEnabled();
}

void
GeoTrail::updateEnabled()
{
    const KnobChoicePtr result = _resultType.lock();
    if (!result) {
        return;
    }
    const bool velocity = result->getValue() == (int)eGeoTrailResultComputeVelocity;
    const bool mesh = result->getValue() == (int)eGeoTrailResultConnectAsMesh;
    const KnobChoicePtr connectivity = _connectivity.lock();
    const int connectivityValue = connectivity ? connectivity->getValue() : (int)eGeoTrailConnectivityQuads;
    const KnobBoolPtr acceleration = _computeAcceleration.lock();
    const KnobBoolPtr match = _matchByAttribute.lock();
    const auto enable = [](const KnobIPtr& knob, bool enabled) {
        if (knob) {
            knob->setAllDimensionsEnabled(enabled);
        }
    };
    enable(_trailLength.lock(), !velocity);
    enable(_trailIncrement.lock(), !velocity);
    enable(_cacheSize.lock(), true);
    enable(_connectivity.lock(), mesh);
    enable(_closeRows.lock(), mesh && connectivityValue != (int)eGeoTrailConnectivityColumns);
    if (const KnobGroupPtr group = _velocityGroup.lock()) {
        group->setSecret(!velocity);
    }
    enable(_accelerationAttribute.lock(), acceleration && acceleration->getValue());
    enable(_attributeToMatch.lock(), match && match->getValue());
}

void
GeoTrail::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoTrail::knobChanged(KnobI* k,
                      ValueChangedReasonEnum /*reason*/,
                      ViewSpec /*view*/,
                      double /*time*/,
                      bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr result = _resultType.lock();
    const KnobBoolPtr acceleration = _computeAcceleration.lock();
    const KnobBoolPtr match = _matchByAttribute.lock();
    const KnobButtonPtr reset = _resetCache.lock();
    const KnobChoicePtr connectivity = _connectivity.lock();
    if (reset && k == reset.get()) {
        _frameStore.clear();

        return true;
    }
    if ((result && k == result.get()) || (connectivity && k == connectivity.get()) || (acceleration && k == acceleration.get()) || (match && k == match.get())) {
        updateEnabled();

        return true;
    }

    return false;
}

bool
GeoTrail::dependsOnProjectFrameRange() const
{
    const KnobBoolPtr within = _evaluateWithinFrameRange.lock();

    return within && within->getValue();
}

GeoTrailParams
GeoTrail::readParams(double time,
                     ViewSpec view) const
{
    using GeoAttribOps::valueAt;
    GeoTrailParams p;
    p.resultType = (GeoTrailResultEnum)std::clamp(valueAt<KnobChoice, int>(_resultType, (int)p.resultType, time, view),
                                                  (int)eGeoTrailResultPreserveOriginal, (int)eGeoTrailResultComputeVelocity);
    p.connectivity = (GeoTrailConnectivityEnum)std::clamp(valueAt<KnobChoice, int>(_connectivity, (int)p.connectivity, time, view),
                                                          (int)eGeoTrailConnectivityRows, (int)eGeoTrailConnectivityTriangles);
    p.closeRows = valueAt<KnobBool, bool>(_closeRows, p.closeRows, time, view);
    p.trailLength = valueAt<KnobInt, int>(_trailLength, p.trailLength, time, view);
    p.trailIncrement = valueAt<KnobInt, int>(_trailIncrement, p.trailIncrement, time, view);
    p.evaluateWithinFrameRange = valueAt<KnobBool, bool>(_evaluateWithinFrameRange, p.evaluateWithinFrameRange, time, view);
    if (p.evaluateWithinFrameRange && getApp()) {
        getApp()->getFrameRange(&p.firstFrame, &p.lastFrame);
    }
    p.velocityScale = valueAt<KnobDouble, double>(_velocityScale, p.velocityScale, time, view);
    p.velocityApproximation = (GeoTrailVelocityApproximationEnum)std::clamp(valueAt<KnobChoice, int>(_velocityApproximation, (int)p.velocityApproximation, time, view),
                                                                            (int)eGeoTrailVelocityBackward, (int)eGeoTrailVelocityForward);
    p.velocityAttribute = valueAt<KnobString, std::string>(_velocityAttribute, p.velocityAttribute, time, view);
    p.computeAcceleration = valueAt<KnobBool, bool>(_computeAcceleration, p.computeAcceleration, time, view);
    p.accelerationAttribute = valueAt<KnobString, std::string>(_accelerationAttribute, p.accelerationAttribute, time, view);
    p.computeAngularVelocity = valueAt<KnobBool, bool>(_computeAngularVelocity, p.computeAngularVelocity, time, view);
    p.matchByAttribute = valueAt<KnobBool, bool>(_matchByAttribute, p.matchByAttribute, time, view);
    p.attributeToMatch = valueAt<KnobString, std::string>(_attributeToMatch, p.attributeToMatch, time, view);

    return p;
}

FramesNeededMap
GeoTrail::getFramesNeeded(double time,
                          ViewIdx view)
{
    FramesNeededMap frames;
    std::vector<RangeD>& ranges = frames[0][view];
    for (double f : geoTrailFrames(readParams(time, view), time)) {
        RangeD range;
        range.min = range.max = f;
        ranges.push_back(range);
    }

    return frames;
}

StatusEnum
GeoTrail::renderGeometry(const GeoRenderActionArgs& args,
                         GeoDetailConstPtr* outputDetail,
                         std::string* errorMessage)
{
    const GeoTrailParams params = readParams(args.time, args.view);
    GeoTrailInputs inputs;
    for (double f : geoTrailFrames(params, args.time)) {
        inputs[f] = args.getInputDetail(0, f);
    }
    if (!inputs[args.time]) {
        *outputDetail = std::make_shared<const GeoDetail>();
        clearPersistentMessage(false);

        return eStatusOK;
    }
    const double fps = getApp() ? getApp()->getProjectFrameRate() : kDefaultFramesPerSecond;
    std::vector<std::string> warnings;
    _frameStore.setCapacity((std::size_t)std::max(0, GeoAttribOps::valueAt<KnobInt, int>(_cacheSize, 100, args.time, args.view)));
    if (!geoTrail(params, args.time, fps, inputs, outputDetail, &warnings, errorMessage, &_frameStore)) {
        return eStatusFailed;
    }
    if (warnings.empty()) {
        clearPersistentMessage(false);
    } else {
        std::string text;
        for (const std::string& w : warnings) {
            text += (text.empty() ? "" : "\n") + w;
        }
        setPersistentMessage(eMessageTypeWarning, text);
    }

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
