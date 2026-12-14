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

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Time/GeoTimeBlend.h"

NATRON_NAMESPACE_USING

namespace {

constexpr double kTolerance = 1e-6;

GeoDetailConstPtr
share(GeoDetailBuilder& b)
{
    return std::make_shared<const GeoDetail>(b.finish());
}

void
translatePoints(GeoDetailBuilder& b,
                double dx)
{
    const GeoOffset n = b.detail().pointMap().offsetSize();
    for (GeoOffset p = 0; p < n; ++p) {
        const std::array<double, 3> pos = b.detail().pointPosition(p);
        b.setPointPosition(p, pos[0] + dx, pos[1], pos[2]);
    }
}

void
fillPointFloat(GeoDetailBuilder& b,
               const char* name,
               float value)
{
    GeoAttribute& a = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { name, eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
    a.fill<float>(0, a.size(), std::span<const float>(&value, 1));
}

void
fillPointInt(GeoDetailBuilder& b,
             const char* name,
             std::int32_t value)
{
    GeoAttribute& a = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { name, eGeoStorageInt32, 1, eGeoTypeInfoNone, false });
    a.fill<std::int32_t>(0, a.size(), std::span<const std::int32_t>(&value, 1));
}

GeoDetailConstPtr
movedBox(double dx,
         float temperature,
         std::int32_t id)
{
    GeoShapeParams params;
    params.shape = eGeoShapeCube;
    GeoDetailBuilder b;
    buildGeoShape(params, b);
    translatePoints(b, dx);
    fillPointFloat(b, "temperature", temperature);
    fillPointInt(b, "id", id);

    return share(b);
}

GeoDetailConstPtr
quad(double dx,
     GeoPrimitiveTypeEnum type,
     int extraPoints = 0)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(4 + extraPoints);
    const std::array<std::array<double, 2>, 4> corners = { { { 0., 0. }, { 1., 0. }, { 1., 1. }, { 0., 1. } } };
    for (int i = 0; i < 4; ++i) {
        b.setPointPosition(first + i, corners[i][0] + dx, corners[i][1], 0.);
    }
    const std::array<GeoOffset, 4> points = { first, first + 1, first + 2, first + 3 };
    b.appendPrimitive(type, points);

    return share(b);
}

std::vector<GeoTimeBlendFrame>
twoFrames(const GeoDetailConstPtr& a,
          const GeoDetailConstPtr& b)
{
    return { GeoTimeBlendFrame { a, 0.25 }, GeoTimeBlendFrame { b, 0.75 } };
}

void
expectHeavierFrame(const GeoDetailConstPtr& result,
                   const GeoDetailConstPtr& heavier)
{
    ASSERT_NE(nullptr, result);
    EXPECT_EQ(heavier.get(), result.get());
    EXPECT_EQ(heavier->contentHash(), result->contentHash());
}

} // anonymous namespace

TEST(GeoTimeBlend, MovingBoxLerpsPositionAndFloatAttribute)
{
    const GeoDetailConstPtr a = movedBox(0., 1.f, 1);
    const GeoDetailConstPtr b = movedBox(4., 5.f, 2);
    const std::vector<GeoTimeBlendFrame> frames = twoFrames(a, b);
    const GeoDetailConstPtr out = geoTimeBlend(frames);
    ASSERT_NE(nullptr, out);
    ASSERT_EQ(a->pointCount(), out->pointCount());

    const GeoAttribute* temperature = out->findAttribute(eGeoAttribClassPoint, "temperature");
    ASSERT_NE(nullptr, temperature);
    const GeoOffset n = out->pointMap().offsetSize();
    for (GeoOffset p = 0; p < n; ++p) {
        const std::array<double, 3> pa = a->pointPosition(p);
        const std::array<double, 3> pb = b->pointPosition(p);
        const std::array<double, 3> po = out->pointPosition(p);
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(pa[c] * 0.25 + pb[c] * 0.75, po[c], kTolerance);
        }
        EXPECT_NEAR(4., temperature->get<float>(std::size_t(p)), kTolerance);
    }
}

TEST(GeoTimeBlend, IntAttributeComesFromTheHeavierFrame)
{
    const GeoDetailConstPtr a = movedBox(0., 1.f, 1);
    const GeoDetailConstPtr b = movedBox(4., 5.f, 2);
    const std::vector<GeoTimeBlendFrame> frames = twoFrames(a, b);
    const GeoDetailConstPtr out = geoTimeBlend(frames);
    ASSERT_NE(nullptr, out);
    const GeoAttribute* id = out->findAttribute(eGeoAttribClassPoint, "id");
    ASSERT_NE(nullptr, id);
    for (GeoOffset p = 0; p < out->pointMap().offsetSize(); ++p) {
        EXPECT_EQ(2, id->get<std::int32_t>(std::size_t(p)));
    }
    EXPECT_EQ(b->topology().contentHash(), out->topology().contentHash());
}

TEST(GeoTimeBlend, EqualWeightsTakeTheEarlierFrameAsBase)
{
    const GeoDetailConstPtr a = movedBox(0., 1.f, 1);
    const GeoDetailConstPtr b = movedBox(4., 5.f, 2);
    const std::vector<GeoTimeBlendFrame> frames = { GeoTimeBlendFrame { a, 0.5 }, GeoTimeBlendFrame { b, 0.5 } };
    const GeoDetailConstPtr out = geoTimeBlend(frames);
    ASSERT_NE(nullptr, out);
    EXPECT_EQ(1, out->findAttribute(eGeoAttribClassPoint, "id")->get<std::int32_t>(0));
}

TEST(GeoTimeBlend, NormalsStayUnit)
{
    GeoShapeParams params;
    params.shape = eGeoShapeCube;
    GeoDetailBuilder ba;
    buildGeoShape(params, ba);
    const GeoDetailConstPtr a = share(ba);

    GeoDetailBuilder bb(*a);
    translatePoints(bb, 1.);
    GeoAttribute* normals = bb.attributeForWriting(eGeoAttribClassVertex, "N");
    ASSERT_NE(nullptr, normals);
    ASSERT_EQ(eGeoTypeInfoNormal, normals->typeInfo());
    for (std::size_t v = 0; v < normals->size(); ++v) {
        std::array<float, 3> n;
        normals->getTuple<float>(v, std::span<float>(n.data(), 3));
        const std::array<float, 3> rotated = { n[2], n[1], -n[0] };
        normals->setTuple<float>(v, std::span<const float>(rotated.data(), 3));
    }
    const GeoDetailConstPtr b = share(bb);

    const std::vector<GeoTimeBlendFrame> frames = twoFrames(a, b);
    const GeoDetailConstPtr out = geoTimeBlend(frames);
    ASSERT_NE(nullptr, out);
    const GeoAttribute* blended = out->findAttribute(eGeoAttribClassVertex, "N");
    ASSERT_NE(nullptr, blended);
    bool sawBlend = false;
    for (std::size_t v = 0; v < blended->size(); ++v) {
        std::array<float, 3> n;
        blended->getTuple<float>(v, std::span<float>(n.data(), 3));
        EXPECT_NEAR(1., std::sqrt(double(n[0]) * n[0] + double(n[1]) * n[1] + double(n[2]) * n[2]), kTolerance);
        sawBlend = sawBlend || (std::abs(n[0]) > 0.1f && std::abs(n[2]) > 0.1f);
    }
    EXPECT_TRUE(sawBlend);
}

TEST(GeoTimeBlend, OppositeQuaternionsBlendToTheSameRotation)
{
    const auto frame = [](float w, double dx) {
        GeoDetailBuilder b;
        b.appendPoints(1);
        b.setPointPosition(0, dx, 0., 0.);
        GeoAttribute& q = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "orient", eGeoStorageFloat32, 4, eGeoTypeInfoQuaternion, false });
        const std::array<float, 4> value = { 0.f, 0.f, 0.f, w };
        q.setTuple<float>(0, std::span<const float>(value.data(), 4));

        return share(b);
    };
    const std::vector<GeoTimeBlendFrame> frames = twoFrames(frame(1.f, 0.), frame(-1.f, 1.));
    const GeoDetailConstPtr out = geoTimeBlend(frames);
    ASSERT_NE(nullptr, out);
    std::array<float, 4> q;
    out->findAttribute(eGeoAttribClassPoint, "orient")->getTuple<float>(0, std::span<float>(q.data(), 4));
    EXPECT_NEAR(1., std::abs(q[3]), kTolerance);
}

TEST(GeoTimeBlend, ChangedPointCountReturnsTheHeavierFrame)
{
    const GeoDetailConstPtr a = quad(0., eGeoPrimitivePolygon);
    const GeoDetailConstPtr b = quad(1., eGeoPrimitivePolygon, 1);
    const std::vector<GeoTimeBlendFrame> frames = twoFrames(a, b);
    expectHeavierFrame(geoTimeBlend(frames), b);
}

TEST(GeoTimeBlend, ChangedPrimitiveTypeReturnsTheHeavierFrame)
{
    const GeoDetailConstPtr a = quad(0., eGeoPrimitivePolygon);
    const GeoDetailConstPtr b = quad(1., eGeoPrimitivePolyline);
    const std::vector<GeoTimeBlendFrame> frames = twoFrames(a, b);
    expectHeavierFrame(geoTimeBlend(frames), b);
}

TEST(GeoTimeBlend, AttributeInOneFrameOnlyReturnsTheHeavierFrame)
{
    const GeoDetailConstPtr a = quad(0., eGeoPrimitivePolygon);
    GeoDetailBuilder bb(*quad(1., eGeoPrimitivePolygon));
    fillPointFloat(bb, "extra", 2.f);
    const GeoDetailConstPtr b = share(bb);
    const std::vector<GeoTimeBlendFrame> frames = twoFrames(a, b);
    expectHeavierFrame(geoTimeBlend(frames), b);
}

TEST(GeoTimeBlend, VolumeReturnsTheHeavierFrame)
{
    geoInitializeOpenVDB();
    const openvdb::FloatGrid::Ptr sphere = openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(1.f, openvdb::Vec3f(0.f, 0.f, 0.f), 0.1f);
    const auto frame = [&](double dx) {
        GeoDetailBuilder b;
        geoAppendVDB(b, sphere, "density");
        b.setPointPosition(0, dx, 0., 0.);

        return share(b);
    };
    const GeoDetailConstPtr a = frame(0.);
    const GeoDetailConstPtr b = frame(1.);
    const std::vector<GeoTimeBlendFrame> frames = twoFrames(a, b);
    expectHeavierFrame(geoTimeBlend(frames), b);
}

TEST(GeoTimeBlend, BoxOverThirtyOneFramesGivesTheMeanPosition)
{
    std::vector<GeoTimeBlendFrame> frames;
    for (int f = 0; f < 31; ++f) {
        GeoDetailBuilder b;
        b.appendPoints(1);
        b.setPointPosition(0, double(f), 2., -1.);
        frames.push_back(GeoTimeBlendFrame { share(b), 1. });
    }
    const GeoDetailConstPtr out = geoTimeBlend(frames);
    ASSERT_NE(nullptr, out);
    const std::array<double, 3> p = out->pointPosition(0);
    EXPECT_NEAR(15., p[0], kTolerance);
    EXPECT_NEAR(2., p[1], kTolerance);
    EXPECT_NEAR(-1., p[2], kTolerance);
}

TEST(GeoTimeBlend, IdenticalFramesReturnTheBaseFrame)
{
    const GeoDetailConstPtr a = movedBox(0., 1.f, 1);
    const std::vector<GeoTimeBlendFrame> frames = twoFrames(a, a);
    expectHeavierFrame(geoTimeBlend(frames), a);
}

namespace {

GeoDetailConstPtr
pointLine(std::size_t count,
          float dx)
{
    std::vector<float> positions(count * 3);
    for (std::size_t i = 0; i < count; ++i) {
        positions[i * 3] = float(i) * 1e-3f + dx;
        positions[i * 3 + 1] = 0.f;
        positions[i * 3 + 2] = 0.f;
    }
    GeoDetailBuilder b;
    b.appendPoints(GeoIndex(count));
    GeoAttribute* p = b.attributeForWriting(eGeoAttribClassPoint, GeoDetail::kPositionName);
    p->scatterDense<float>(0, count, std::span<const float>(positions));

    return share(b);
}

} // anonymous namespace

TEST(GeoTimeBlend, CancelReturnsPromptly)
{
    constexpr std::size_t kPoints = 2000000;
    const std::vector<GeoTimeBlendFrame> frames = twoFrames(pointLine(kPoints, 0.f), pointLine(kPoints, 1.f));

    int total = 0;
    const GeoDetailConstPtr complete = geoTimeBlend(frames, [&]() {
        ++total;

        return false;
    });
    ASSERT_NE(nullptr, complete);
    // Three float components of two million points, summed then written, poll once per million.
    EXPECT_GE(total, 12);

    const int flagAt = total / 2;
    int polls = 0;
    std::chrono::steady_clock::time_point flaggedAt;
    const std::function<bool()> aborted = [&]() {
        ++polls;
        if (polls == flagAt) {
            flaggedAt = std::chrono::steady_clock::now();
        }

        return polls >= flagAt;
    };
    const GeoDetailConstPtr out = geoTimeBlend(frames, aborted);
    const auto elapsed = std::chrono::steady_clock::now() - flaggedAt;
    EXPECT_EQ(nullptr, out);
    ASSERT_GE(polls, flagAt);
    EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(), 100);
}

TEST(GeoTimeBlend, AccumulatorKeepsNoAddedFrame)
{
    const GeoDetailConstPtr base = movedBox(0., 1.f, 1);
    GeoTimeBlendAccumulator accumulator(base, 1.);
    std::weak_ptr<const GeoDetail> added;
    for (int f = 1; f <= 3; ++f) {
        GeoDetailConstPtr frame = movedBox(double(f), 1.f + float(f), 1);
        added = frame;
        ASSERT_TRUE(accumulator.add(*frame, 1.));
        frame.reset();
        EXPECT_TRUE(added.expired()) << "frame " << f;
    }
    EXPECT_TRUE(accumulator.blending());
    const GeoDetailConstPtr out = accumulator.result();
    ASSERT_NE(nullptr, out);
    const GeoAttribute* temperature = out->findAttribute(eGeoAttribClassPoint, "temperature");
    ASSERT_NE(nullptr, temperature);
    for (GeoOffset p = 0; p < out->pointMap().offsetSize(); ++p) {
        EXPECT_NEAR(base->pointPosition(p)[0] + 1.5, out->pointPosition(p)[0], kTolerance);
        EXPECT_NEAR(2.5, temperature->get<float>(std::size_t(p)), kTolerance);
    }
}

TEST(GeoTimeBlend, AccumulatorMatchesTheBlendInAnyOrder)
{
    std::vector<GeoTimeBlendFrame> frames;
    for (int f = 0; f < 5; ++f) {
        frames.push_back(GeoTimeBlendFrame { movedBox(double(f) * double(f), float(f), 1), 1. + double(f % 3) });
    }
    const GeoDetailConstPtr blended = geoTimeBlend(frames);
    ASSERT_NE(nullptr, blended);

    // Frame 2 weighs most, so it is the base.
    GeoTimeBlendAccumulator accumulator(frames[2].detail, frames[2].weight);
    for (int f : { 4, 0, 3, 1 }) {
        ASSERT_TRUE(accumulator.add(*frames[f].detail, frames[f].weight));
    }
    const GeoDetailConstPtr streamed = accumulator.result();
    ASSERT_NE(nullptr, streamed);
    for (GeoOffset p = 0; p < blended->pointMap().offsetSize(); ++p) {
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(blended->pointPosition(p)[c], streamed->pointPosition(p)[c], kTolerance);
        }
    }
}

TEST(GeoTimeBlend, AccumulatorStopsAtAnIncompatibleFrame)
{
    const GeoDetailConstPtr base = quad(0., eGeoPrimitivePolygon);
    GeoTimeBlendAccumulator accumulator(base, 1.);
    ASSERT_TRUE(accumulator.add(*quad(1., eGeoPrimitivePolygon), 1.));
    EXPECT_TRUE(accumulator.blending());
    ASSERT_TRUE(accumulator.add(*quad(2., eGeoPrimitivePolygon, 1), 1.));
    EXPECT_FALSE(accumulator.blending());
    ASSERT_TRUE(accumulator.add(*quad(3., eGeoPrimitivePolygon), 1.));
    expectHeavierFrame(accumulator.result(), base);
}

TEST(GeoTimeBlend, AnAbortedAccumulatorReturnsNothing)
{
    GeoTimeBlendAccumulator accumulator(movedBox(0., 1.f, 1), 1.);
    EXPECT_FALSE(accumulator.add(*movedBox(1., 2.f, 1), 1., []() { return true; }));
    EXPECT_FALSE(accumulator.add(*movedBox(2., 3.f, 1), 1.));
    EXPECT_EQ(nullptr, accumulator.result());
}
