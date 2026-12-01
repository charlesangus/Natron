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

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numbers>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoTimeShift.h"
#include "Engine/Nodes/Geometry/GeoTrail.h"

NATRON_NAMESPACE_USING

static_assert(GeoTrail::kNodeSpec.outputKind == eDataKindGeometry, "GeoTrail produces geometry");
static_assert(GeoTimeShift::kNodeSpec.outputKind == eDataKindGeometry, "GeoTimeShift produces geometry");

namespace {
constexpr double kTolerance = 1e-4;

// count points at y = 0, 1, 2..., each at x = frame.
GeoDetailConstPtr
movingPoints(double frame,
             std::size_t count)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)count);
    for (std::size_t i = 0; i < count; ++i) {
        b.setPointPosition(first + (GeoOffset)i, frame, (double)i, 0.);
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

GeoTrailInputs
movingInputs(const GeoTrailParams& p,
             double time,
             std::size_t count)
{
    GeoTrailInputs inputs;
    for (double f : geoTrailFrames(p, time)) {
        inputs[f] = movingPoints(f, count);
    }

    return inputs;
}

std::array<float, 3>
vectorAt(const GeoAttribute& a,
         std::size_t offset)
{
    std::array<float, 3> v;
    a.getTuple<float>(offset, std::span<float>(v.data(), 3));

    return v;
}
} // anonymous namespace

TEST(GeoTrail, CentralDifferenceVelocityIsUnitsPerSecond)
{
    GeoTrailParams p;
    p.resultType = eGeoTrailResultComputeVelocity;
    p.velocityApproximation = eGeoTrailVelocityCentral;
    const std::vector<double> frames = geoTrailFrames(p, 10.);
    ASSERT_EQ(frames, (std::vector<double> { 9., 10., 11. }));

    GeoDetailConstPtr out;
    std::vector<std::string> warnings;
    std::string error;
    ASSERT_TRUE(geoTrail(p, 10., 24., movingInputs(p, 10., 3), &out, &warnings, &error)) << error;
    ASSERT_NE(out, nullptr);
    EXPECT_TRUE(warnings.empty());
    ASSERT_EQ(out->pointCount(), (GeoIndex)3);
    const GeoAttribute* v = out->findAttribute(eGeoAttribClassPoint, "v");
    ASSERT_NE(v, nullptr);
    EXPECT_EQ(v->storage(), eGeoStorageFloat32);
    EXPECT_EQ(v->tupleSize(), 3);
    EXPECT_EQ(v->typeInfo(), eGeoTypeInfoVector);
    for (std::size_t off : geoLiveOffsets(out->pointMap())) {
        const std::array<float, 3> vel = vectorAt(*v, off);
        EXPECT_NEAR(vel[0], 24., kTolerance);
        EXPECT_NEAR(vel[1], 0., kTolerance);
        EXPECT_NEAR(vel[2], 0., kTolerance);
    }
}

TEST(GeoTrail, BackwardDifferenceAndScale)
{
    GeoTrailParams p;
    p.resultType = eGeoTrailResultComputeVelocity;
    p.velocityApproximation = eGeoTrailVelocityBackward;
    p.velocityScale = 0.5;
    EXPECT_EQ(geoTrailFrames(p, 5.), (std::vector<double> { 4., 5. }));

    GeoDetailConstPtr out;
    std::string error;
    ASSERT_TRUE(geoTrail(p, 5., 30., movingInputs(p, 5., 2), &out, nullptr, &error)) << error;
    const GeoAttribute* v = out->findAttribute(eGeoAttribClassPoint, "v");
    ASSERT_NE(v, nullptr);
    for (std::size_t off : geoLiveOffsets(out->pointMap())) {
        EXPECT_NEAR(vectorAt(*v, off)[0], 15., kTolerance);
    }
}

TEST(GeoTrail, PreserveOriginalKeepsCopiesWithTrailFrame)
{
    GeoTrailParams p;
    p.resultType = eGeoTrailResultPreserveOriginal;
    p.trailLength = 3;
    EXPECT_EQ(geoTrailFrames(p, 10.), (std::vector<double> { 7., 8., 9., 10. }));

    GeoDetailConstPtr out;
    std::string error;
    ASSERT_TRUE(geoTrail(p, 10., 24., movingInputs(p, 10., 5), &out, nullptr, &error)) << error;
    ASSERT_NE(out, nullptr);
    ASSERT_EQ(out->pointCount(), (GeoIndex)20);
    const GeoAttribute* trailFrame = out->findAttribute(eGeoAttribClassPoint, kGeoTrailFrameAttr);
    ASSERT_NE(trailFrame, nullptr);
    ASSERT_EQ(trailFrame->storage(), eGeoStorageInt32);
    const std::vector<std::array<double, 3>> positions = geoPointPositions(*out);
    std::array<int, 4> perCopy = { 0, 0, 0, 0 };
    for (std::size_t off : geoLiveOffsets(out->pointMap())) {
        const std::int32_t k = trailFrame->get<std::int32_t>(off);
        ASSERT_GE(k, 0);
        ASSERT_LE(k, 3);
        ++perCopy[(std::size_t)k];
        EXPECT_NEAR(positions[off][0], 10. - (double)k, kTolerance);
    }
    EXPECT_EQ(perCopy, (std::array<int, 4> { 5, 5, 5, 5 }));
}

TEST(GeoTrail, ConnectMakesOnePolylinePerPoint)
{
    GeoTrailParams p;
    p.resultType = eGeoTrailResultConnectAsPolylines;
    p.trailLength = 3;

    GeoDetailConstPtr out;
    std::string error;
    ASSERT_TRUE(geoTrail(p, 10., 24., movingInputs(p, 10., 4), &out, nullptr, &error)) << error;
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(out->primitiveCount(), (GeoIndex)4);
    EXPECT_EQ(out->pointCount(), (GeoIndex)16);
    for (std::size_t prim : geoLiveOffsets(out->primitiveMap())) {
        EXPECT_EQ(out->primitiveType((GeoOffset)prim), eGeoPrimitivePolyline);
        EXPECT_EQ(out->primitiveVertices((GeoOffset)prim).count, (GeoOffset)4);
    }
}

TEST(GeoTrail, ChangingPointCountWithoutIdWarnsAndZeroesUnmatched)
{
    GeoTrailParams p;
    p.resultType = eGeoTrailResultComputeVelocity;
    p.velocityApproximation = eGeoTrailVelocityBackward;
    GeoTrailInputs inputs;
    inputs[4.] = movingPoints(4., 2);
    inputs[5.] = movingPoints(5., 3);

    GeoDetailConstPtr out;
    std::vector<std::string> warnings;
    std::string error;
    ASSERT_TRUE(geoTrail(p, 5., 24., inputs, &out, &warnings, &error)) << error;
    ASSERT_EQ(warnings.size(), (std::size_t)1);
    EXPECT_NE(warnings[0].find("point number"), std::string::npos);
    const GeoAttribute* v = out->findAttribute(eGeoAttribClassPoint, "v");
    ASSERT_NE(v, nullptr);
    const std::vector<std::size_t> live = geoLiveOffsets(out->pointMap());
    ASSERT_EQ(live.size(), (std::size_t)3);
    EXPECT_NEAR(vectorAt(*v, live[0])[0], 24., kTolerance);
    EXPECT_NEAR(vectorAt(*v, live[1])[0], 24., kTolerance);
    const std::array<float, 3> unmatched = vectorAt(*v, live[2]);
    EXPECT_EQ(unmatched[0], 0.f);
    EXPECT_EQ(unmatched[1], 0.f);
    EXPECT_EQ(unmatched[2], 0.f);
}

TEST(GeoTrail, MissingInputFrameFails)
{
    GeoTrailParams p;
    p.resultType = eGeoTrailResultComputeVelocity;
    GeoTrailInputs inputs;
    inputs[5.] = movingPoints(5., 1);
    GeoDetailConstPtr out;
    std::string error;
    EXPECT_FALSE(geoTrail(p, 5., 24., inputs, &out, nullptr, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoTimeShift, OffsetMinusOneReadsThePreviousFrame)
{
    GeoTimeShiftParams p;
    p.method = eGeoTimeShiftMethodByOffset;
    p.offset = -1.;
    EXPECT_EQ(geoTimeShiftFrame(p, 10., 24.), 9.);
    EXPECT_EQ(geoTimeShiftFrame(p, 1., 24.), 0.);
}

TEST(GeoTimeShift, ClampHoldsTheBoundaryFrame)
{
    GeoTimeShiftParams p;
    p.method = eGeoTimeShiftMethodByOffset;
    p.offset = 0.;
    p.startFrame = 5.;
    p.endFrame = 20.;
    p.clamp = eGeoTimeShiftClampBoth;
    EXPECT_EQ(geoTimeShiftFrame(p, 1., 24.), 5.);
    EXPECT_EQ(geoTimeShiftFrame(p, 12., 24.), 12.);
    EXPECT_EQ(geoTimeShiftFrame(p, 30., 24.), 20.);
    p.clamp = eGeoTimeShiftClampFirst;
    EXPECT_EQ(geoTimeShiftFrame(p, 30., 24.), 30.);
    p.clamp = eGeoTimeShiftClampLast;
    EXPECT_EQ(geoTimeShiftFrame(p, 1., 24.), 1.);
}

TEST(GeoTimeShift, ByFrameRoundsAndByTimeUsesTheFrameRate)
{
    GeoTimeShiftParams p;
    p.method = eGeoTimeShiftMethodByFrame;
    p.frame = 7.4;
    EXPECT_EQ(geoTimeShiftFrame(p, 100., 24.), 7.);
    p.integerFrame = false;
    EXPECT_DOUBLE_EQ(geoTimeShiftFrame(p, 100., 24.), 7.4);
    p.method = eGeoTimeShiftMethodByTime;
    p.time = 2.;
    EXPECT_DOUBLE_EQ(geoTimeShiftFrame(p, 100., 25.), 50.);
    p.clamp = eGeoTimeShiftClampLast;
    p.endTime = 1.;
    EXPECT_DOUBLE_EQ(geoTimeShiftFrame(p, 100., 25.), 25.);
}

namespace {
GeoDetailConstPtr
trailMesh(GeoTrailParams p,
          std::size_t count,
          double time = 10.)
{
    p.resultType = eGeoTrailResultConnectAsMesh;
    GeoDetailConstPtr out;
    std::vector<std::string> warnings;
    std::string error;
    EXPECT_TRUE(geoTrail(p, time, 24., movingInputs(p, time, count), &out, &warnings, &error)) << error;

    return out;
}

std::size_t
countPrimitives(const GeoDetail& d,
                GeoPrimitiveTypeEnum type)
{
    std::size_t n = 0;
    for (std::size_t off : geoLiveOffsets(d.primitiveMap())) {
        if (d.primitiveType((GeoOffset)off) == type) {
            ++n;
        }
    }

    return n;
}
} // namespace

TEST(GeoTrail, MeshQuadsCoverEveryPointAndFrameCell)
{
    GeoTrailParams p;
    p.trailLength = 3;
    p.connectivity = eGeoTrailConnectivityQuads;
    const GeoDetailConstPtr out = trailMesh(p, 5);
    ASSERT_TRUE(static_cast<bool>(out));
    EXPECT_EQ(countPrimitives(*out, eGeoPrimitivePolygon), std::size_t(4 * 3));
    EXPECT_EQ(out->pointCount(), (GeoIndex)(5 * 4));
}

TEST(GeoTrail, MeshTrianglesDoubleTheCells)
{
    GeoTrailParams p;
    p.trailLength = 3;
    p.connectivity = eGeoTrailConnectivityTriangles;
    const GeoDetailConstPtr out = trailMesh(p, 5);
    ASSERT_TRUE(static_cast<bool>(out));
    EXPECT_EQ(countPrimitives(*out, eGeoPrimitivePolygon), std::size_t(4 * 3 * 2));
}

TEST(GeoTrail, CloseRowsAddsTheWrapAroundCells)
{
    GeoTrailParams p;
    p.trailLength = 3;
    p.connectivity = eGeoTrailConnectivityQuads;
    p.closeRows = true;
    const GeoDetailConstPtr out = trailMesh(p, 5);
    ASSERT_TRUE(static_cast<bool>(out));
    EXPECT_EQ(countPrimitives(*out, eGeoPrimitivePolygon), std::size_t(5 * 3));
}

TEST(GeoTrail, MeshRowsAndColumnsMakePolylines)
{
    GeoTrailParams p;
    p.trailLength = 3;
    p.connectivity = eGeoTrailConnectivityRowsAndColumns;
    GeoDetailConstPtr out = trailMesh(p, 5);
    ASSERT_TRUE(static_cast<bool>(out));
    EXPECT_EQ(countPrimitives(*out, eGeoPrimitivePolyline), std::size_t(4 + 5));
    EXPECT_EQ(countPrimitives(*out, eGeoPrimitivePolygon), std::size_t(0));

    p.connectivity = eGeoTrailConnectivityRows;
    out = trailMesh(p, 5);
    EXPECT_EQ(countPrimitives(*out, eGeoPrimitivePolyline), std::size_t(4));

    p.connectivity = eGeoTrailConnectivityColumns;
    out = trailMesh(p, 5);
    EXPECT_EQ(countPrimitives(*out, eGeoPrimitivePolyline), std::size_t(5));
}

TEST(GeoTrail, VelocityScalesWithTheFrameRate)
{
    GeoTrailParams p;
    p.resultType = eGeoTrailResultComputeVelocity;
    const GeoTrailInputs inputs = movingInputs(p, 10., 2);
    float vx[2] = { 0.f, 0.f };
    const double rates[2] = { 24., 48. };
    for (int i = 0; i < 2; ++i) {
        GeoDetailConstPtr out;
        std::vector<std::string> warnings;
        std::string error;
        ASSERT_TRUE(geoTrail(p, 10., rates[i], inputs, &out, &warnings, &error)) << error;
        const GeoAttribute* v = out->findAttribute(eGeoAttribClassPoint, "v");
        ASSERT_NE(v, nullptr);
        vx[i] = vectorAt(*v, geoLiveOffsets(out->pointMap())[0])[0];
    }
    EXPECT_NEAR(vx[1], 2.f * vx[0], kTolerance);
    EXPECT_GT(vx[0], 0.f);
}

TEST(GeoTrail, FrameStoreKeepsOnlyItsCapacityAndMatchesUncachedOutput)
{
    GeoTrailParams p;
    p.trailLength = 6;
    p.connectivity = eGeoTrailConnectivityQuads;
    p.resultType = eGeoTrailResultConnectAsMesh;
    const GeoTrailInputs inputs = movingInputs(p, 10., 4);
    GeoTrailFrameStore store;
    store.setCapacity(3);

    GeoDetailConstPtr cached;
    GeoDetailConstPtr plain;
    std::vector<std::string> warnings;
    std::string error;
    ASSERT_TRUE(geoTrail(p, 10., 24., inputs, &cached, &warnings, &error, &store)) << error;
    EXPECT_EQ(store.size(), std::size_t(3));
    ASSERT_TRUE(geoTrail(p, 10., 24., inputs, &plain, &warnings, &error)) << error;
    EXPECT_EQ(cached->primitiveCount(), plain->primitiveCount());
    EXPECT_EQ(cached->pointCount(), plain->pointCount());

    store.clear();
    EXPECT_EQ(store.size(), std::size_t(0));
    store.setCapacity(0);
    ASSERT_TRUE(geoTrail(p, 10., 24., inputs, &cached, &warnings, &error, &store)) << error;
    EXPECT_EQ(store.size(), std::size_t(0));
}

namespace {
// Points with the given ids at y = id, each at x = frame, optionally all carrying normal n.
GeoDetailConstPtr
idPoints(double frame,
         const std::vector<int>& ids,
         const std::array<float, 3>* n = nullptr)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)ids.size());
    GeoAttribute& id = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "id", eGeoStorageInt32, 1, eGeoTypeInfoNone, false });
    GeoAttribute* normal = n ? &b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "N", eGeoStorageFloat32, 3, eGeoTypeInfoNormal, false }) : nullptr;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const GeoOffset o = first + (GeoOffset)i;
        b.setPointPosition(o, frame, (double)ids[i], 0.);
        id.set<std::int32_t>((std::size_t)o, ids[i]);
        if (normal) {
            normal->setTuple<float>((std::size_t)o, std::span<const float>(n->data(), 3));
        }
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

std::vector<GeoOffset>
sortedVertexCounts(const GeoDetail& d,
                   GeoPrimitiveTypeEnum type)
{
    std::vector<GeoOffset> out;
    for (std::size_t off : geoLiveOffsets(d.primitiveMap())) {
        if (d.primitiveType((GeoOffset)off) == type) {
            out.push_back(d.primitiveVertices((GeoOffset)off).count);
        }
    }
    std::sort(out.begin(), out.end());

    return out;
}
} // namespace

TEST(GeoTrail, ConnectLeavesAGapWhereAPointIsMissing)
{
    GeoTrailParams p;
    p.resultType = eGeoTrailResultConnectAsPolylines;
    p.trailLength = 3;
    GeoTrailInputs inputs;
    for (double f : geoTrailFrames(p, 10.)) {
        inputs[f] = idPoints(f, f == 8. ? std::vector<int> { 0, 2 } : std::vector<int> { 0, 1, 2 });
    }
    GeoDetailConstPtr out;
    std::vector<std::string> warnings;
    std::string error;
    ASSERT_TRUE(geoTrail(p, 10., 24., inputs, &out, &warnings, &error)) << error;
    ASSERT_TRUE(static_cast<bool>(out));
    EXPECT_FALSE(warnings.empty());
    // Id 1 keeps only its run after the gap; a lone sample before it makes no line.
    EXPECT_EQ(sortedVertexCounts(*out, eGeoPrimitivePolyline), (std::vector<GeoOffset> { 2, 4, 4 }));
    const std::vector<std::array<double, 3>> positions = geoPointPositions(*out);
    for (std::size_t prim : geoLiveOffsets(out->primitiveMap())) {
        const GeoVertexRange range = out->primitiveVertices((GeoOffset)prim);
        double previous = -1.;
        for (GeoOffset v = 0; v < range.count; ++v) {
            const double x = positions[(std::size_t)out->vertexPoint(range.start + v)][0];
            if (v > 0) {
                EXPECT_NEAR(std::abs(x - previous), 1., kTolerance) << "a line skips a frame";
            }
            previous = x;
        }
    }
}

TEST(GeoTrail, RowsSplitAtAMissingColumnAndOnlyCompleteRowsClose)
{
    GeoTrailParams p;
    p.resultType = eGeoTrailResultConnectAsMesh;
    p.connectivity = eGeoTrailConnectivityRows;
    p.closeRows = true;
    p.trailLength = 3;
    GeoTrailInputs inputs;
    for (double f : geoTrailFrames(p, 10.)) {
        inputs[f] = idPoints(f, f == 8. ? std::vector<int> { 0, 2, 3 } : std::vector<int> { 0, 1, 2, 3 });
    }
    GeoDetailConstPtr out;
    std::vector<std::string> warnings;
    std::string error;
    ASSERT_TRUE(geoTrail(p, 10., 24., inputs, &out, &warnings, &error)) << error;
    ASSERT_TRUE(static_cast<bool>(out));
    EXPECT_EQ(sortedVertexCounts(*out, eGeoPrimitivePolyline), (std::vector<GeoOffset> { 2, 5, 5, 5 }));
}

TEST(GeoTrail, CollidingOutputAttributeNamesFail)
{
    GeoTrailParams p;
    p.resultType = eGeoTrailResultComputeVelocity;
    p.computeAcceleration = true;
    p.accelerationAttribute = p.velocityAttribute;
    GeoDetailConstPtr out;
    std::string error;
    EXPECT_FALSE(geoTrail(p, 10., 24., movingInputs(p, 10., 2), &out, nullptr, &error));
    EXPECT_NE(error.find(p.velocityAttribute), std::string::npos) << error;

    p.accelerationAttribute = "accel";
    p.computeAngularVelocity = true;
    p.velocityAttribute = kGeoTrailAngularVelocityAttr;
    error.clear();
    EXPECT_FALSE(geoTrail(p, 10., 24., movingInputs(p, 10., 2), &out, nullptr, &error));
    EXPECT_FALSE(error.empty());

    p.velocityAttribute = "v";
    p.accelerationAttribute = kGeoTrailAngularVelocityAttr;
    error.clear();
    EXPECT_FALSE(geoTrail(p, 10., 24., movingInputs(p, 10., 2), &out, nullptr, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoTrail, FlippedNormalGivesAHalfTurnOfAngularVelocity)
{
    GeoTrailParams p;
    p.resultType = eGeoTrailResultComputeVelocity;
    p.velocityApproximation = eGeoTrailVelocityCentral;
    p.computeAngularVelocity = true;
    const std::array<float, 3> up = { 0.f, 0.f, 1.f };
    const std::array<float, 3> down = { 0.f, 0.f, -1.f };
    GeoTrailInputs inputs;
    inputs[9.] = idPoints(9., { 0 }, &up);
    inputs[10.] = idPoints(10., { 0 }, &up);
    inputs[11.] = idPoints(11., { 0 }, &down);
    GeoDetailConstPtr out;
    std::string error;
    ASSERT_TRUE(geoTrail(p, 10., 24., inputs, &out, nullptr, &error)) << error;
    const GeoAttribute* w = out->findAttribute(eGeoAttribClassPoint, kGeoTrailAngularVelocityAttr);
    ASSERT_NE(w, nullptr);
    const std::vector<std::size_t> live = geoLiveOffsets(out->pointMap());
    ASSERT_EQ(live.size(), (std::size_t)1);
    const std::array<float, 3> turn = vectorAt(*w, live[0]);
    const double length = std::sqrt((double)turn[0] * turn[0] + (double)turn[1] * turn[1] + (double)turn[2] * turn[2]);
    // Half a turn over two frames at 24 fps.
    EXPECT_NEAR(length, std::numbers::pi * 24. / 2., 1e-3);
    EXPECT_NEAR(turn[2], 0., kTolerance);
}
