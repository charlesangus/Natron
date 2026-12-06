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
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "NativePluginIdentity.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoHashGrid.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Loop/GeoSolverBegin.h"
#include "Engine/Nodes/Loop/GeoSolverEnd.h"
#include "Engine/Nodes/Particles/ParticleEmit.h"
#include "Engine/Nodes/Particles/ParticleForceCommon.h"
#include "Engine/Nodes/Particles/ParticleInteract.h"
#include "Engine/Nodes/Particles/ParticleLoopBegin.h"
#include "Engine/Nodes/Particles/ParticleLoopEnd.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TLSHolder.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::array<double, 3> Vec3;

const double kStartFrame = 1.;

// Particles at rest at the given positions, with a mass attribute when masses is not empty.
void
cloud(GeoDetailBuilder& b,
      const std::vector<Vec3>& positions,
      const std::vector<double>& masses = std::vector<double>())
{
    const GeoOffset first = b.appendPoints((GeoIndex)positions.size());

    for (std::size_t i = 0; i < positions.size(); ++i) {
        b.setPointPosition(first + (GeoOffset)i, positions[i][0], positions[i][1], positions[i][2]);
    }
    if (!masses.empty()) {
        GeoAttributeDesc mDesc { kGeoParticleAttrMass, eGeoStorageFloat32, 1, eGeoTypeInfoNone, false };
        GeoAttribute& m = b.addAttribute(eGeoAttribClassPoint, mDesc);
        for (std::size_t i = 0; i < masses.size(); ++i) {
            m.set<float>((std::size_t)(first + (GeoOffset)i), (float)masses[i]);
        }
    }
}

// A float point attribute of one component.
void
addScalar(GeoDetailBuilder& b,
          const char* name,
          const std::vector<double>& values)
{
    GeoAttributeDesc desc { name, eGeoStorageFloat32, 1, eGeoTypeInfoNone, false };
    GeoAttribute& a = b.addAttribute(eGeoAttribClassPoint, desc);

    for (std::size_t i = 0; i < values.size(); ++i) {
        a.set<float>(i, (float)values[i]);
    }
}

// The named float vector of every live point, in point order.
std::vector<Vec3>
vectors(const GeoDetail& detail,
        const char* name)
{
    std::vector<Vec3> out;
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, name);

    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        Vec3 value = { 0., 0., 0. };
        for (int c = 0; a && c < 3; ++c) {
            value[(std::size_t)c] = a->get<float>(std::size_t(offset), c);
        }
        out.push_back(value);
    });

    return out;
}

// The force attribute of every live point as stored, in point order.
std::vector<float>
rawForces(const GeoDetail& detail)
{
    std::vector<float> out;
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrForce);

    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        for (int c = 0; a && c < 3; ++c) {
            out.push_back(a->get<float>(std::size_t(offset), c));
        }
    });

    return out;
}

std::vector<Vec3>
positions(const GeoDetail& detail)
{
    std::vector<Vec3> out;
    const GeoAttribute& p = detail.position();

    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        Vec3 value;
        for (int c = 0; c < 3; ++c) {
            value[(std::size_t)c] = p.get<float>(std::size_t(offset), c);
        }
        out.push_back(value);
    });

    return out;
}

double
length(const Vec3& v)
{
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

double
distance(const Vec3& a,
         const Vec3& b)
{
    return length({ a[0] - b[0], a[1] - b[1], a[2] - b[2] });
}

void
expectVec(const Vec3& expected,
          const Vec3& actual,
          double tolerance,
          const std::string& what)
{
    for (std::size_t c = 0; c < 3; ++c) {
        EXPECT_NEAR(expected[c], actual[c], tolerance) << what << " component " << c;
    }
}

// count values in [lo, hi) by a fixed sequence.
std::vector<double>
sequence(int count,
         double lo,
         double hi,
         std::uint32_t seed)
{
    std::vector<double> out;
    std::uint32_t state = seed;

    for (int i = 0; i < count; ++i) {
        state = state * 1664525u + 1013904223u;
        out.push_back(lo + (hi - lo) * (double)(state >> 8) / (double)(1u << 24));
    }

    return out;
}

// count positions spread over [-extent, extent]^3 by a fixed sequence.
std::vector<Vec3>
scattered(int count,
          double extent)
{
    const std::vector<double> values = sequence(3 * count, -extent, extent, 12345u);
    std::vector<Vec3> out((std::size_t)count);

    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = { values[3 * i], values[3 * i + 1], values[3 * i + 2] };
    }

    return out;
}

// A detail of count scattered particles with pscale in [0.5, 1.5).
GeoDetail
scatteredCloud(int count,
               double extent)
{
    GeoDetailBuilder b;

    cloud(b, scattered(count, extent));
    addScalar(b, kGeoParticleAttrPscale, sequence(count, 0.5, 1.5, 777u));

    return b.finish();
}

ParticleInteractParams
pushOnly(double radius,
         double separation)
{
    ParticleInteractParams p;

    p.radius = radius;
    p.separation = separation;
    p.attraction = 0.;
    p.usePscale = false;

    return p;
}
} // namespace

class ParticleInteractTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        BaseTest::TearDown();
    }

    NodePtr add(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(node != NULL) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    NodePtr wrangle(const NodePtr& input,
                    const std::string& snippet)
    {
        NodePtr node = add(PLUGINID_NATRON_GEOWRANGLE);

        if (!node) {
            return node;
        }
        if (input) {
            connectNodes(input, node, 0, true);
        }
        setString(node, kGeoWrangleParamSnippet, snippet);
        setChoice(node, kGeoWrangleParamRunOver, 0);

        return node;
    }

    // The first two points of a cube.
    NodePtr twoPoints()
    {
        NodePtr cube = add(PLUGINID_NATRON_GEOPRIMITIVE);

        if (!cube) {
            return cube;
        }
        setChoice(cube, kGeoPrimitiveParamType, (int)eGeoShapeCube);

        return wrangle(cube, "if (@ptnum > 1) { int r = removepoint(0, @ptnum); }");
    }

    // source -> ParticleLoopBegin -> body -> ParticleLoopEnd, the body a node of pluginID.
    NodePtr particleLoop(const NodePtr& source,
                         const char* pluginID,
                         NodePtr* body)
    {
        NodePtr begin = add(PLUGINID_NATRON_PARTICLELOOPBEGIN);
        NodePtr force = add(pluginID);
        NodePtr end = add(PLUGINID_NATRON_PARTICLELOOPEND);

        if (!begin || !force || !end) {
            return NodePtr();
        }
        connectNodes(source, begin, 0, true);
        setChoice(begin, kGeoSolverBeginParamMethod, (int)eGeoSolverBeginPrevFrame);
        connectNodes(begin, force, 0, true);
        connectNodes(force, end, 0, true);
        if (body) {
            *body = force;
        }

        return end;
    }

    static void setString(const NodePtr& node,
                          const char* name,
                          const std::string& value)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value,
                          int dimension = 0)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value, ViewSpec::all(), dimension);
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error)
    {
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 AbortableRenderInfo::create(true, 0),
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), true), detail, error);
    }

    std::vector<Vec3> pullPositions(const NodePtr& node,
                                    double time)
    {
        GeoDetailConstPtr result;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, time, &result, &error)) << error;
        EXPECT_TRUE(result != NULL);

        return result ? positions(*result) : std::vector<Vec3>();
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(ParticleInteractTest, PluginIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_PARTICLEINTERACT, 1, "ParticleInteract");
}

TEST_F(ParticleInteractTest, HashGridVisitsEveryPositionWithinItsCell)
{
    const double radius = 0.3;
    std::vector<Vec3> at = scattered(3000, 2.);
    // Cell (0, 0, 0), the cell 2^21 cells along x whose key is the same, and a coordinate past
    // the clamp, whose clamped cell coordinate masks to 0 too.
    const std::uint32_t nearEntry = (std::uint32_t)at.size();
    at.push_back({ 0.1, 0.2, 0.15 });
    at.push_back({ 0.1 + 2097152. * radius, 0.2, 0.15 });
    at.push_back({ 1e300, 0.2, 0.15 });
    at.push_back({ std::numeric_limits<double>::quiet_NaN(), 0., 0. });
    at.push_back({ std::numeric_limits<double>::infinity(), 0., 0. });
    const GeoHashGrid grid(at, radius);
    EXPECT_EQ(at.size() - 2, grid.size());
    ASSERT_EQ(grid.cellKeys().size() + 1, grid.cellStarts().size());
    EXPECT_EQ(grid.cellOf(at[nearEntry])[0] + 2097152, grid.cellOf(at[nearEntry + 1])[0]);

    // Each of the three shares a key with the others, so a query at any of them visits all three,
    // once each, and a distance test is what tells them apart.
    for (std::uint32_t q = nearEntry; q < nearEntry + 3; ++q) {
        std::vector<std::uint32_t> found;
        grid.forEachNear(at[q], [&](std::uint32_t entry) { found.push_back(entry); });
        for (std::uint32_t e = nearEntry; e < nearEntry + 3; ++e) {
            EXPECT_EQ(1, std::count(found.begin(), found.end(), e)) << "query at " << q << " visits " << e;
        }
        std::vector<std::uint32_t> unique = found;
        std::sort(unique.begin(), unique.end());
        EXPECT_TRUE(std::adjacent_find(unique.begin(), unique.end()) == unique.end()) << "query at " << q << " visits an entry twice";
    }

    std::vector<Vec3> queries = scattered(200, 2.5);
    queries.push_back(at[nearEntry]);
    queries.push_back(at[nearEntry + 1]);
    queries.push_back(at[nearEntry + 2]);
    for (std::size_t q = 0; q < queries.size(); ++q) {
        std::vector<std::uint32_t> found;
        grid.forEachNear(queries[q], [&](std::uint32_t entry) { found.push_back(entry); });
        for (std::size_t i = 0; i + 2 < at.size(); ++i) {
            if (distance(queries[q], at[i]) <= radius) {
                EXPECT_TRUE(std::find(found.begin(), found.end(), (std::uint32_t)i) != found.end())
                    << "query " << q << " misses " << i;
            }
        }
        std::vector<std::uint32_t> unique = found;
        std::sort(unique.begin(), unique.end());
        EXPECT_TRUE(std::adjacent_find(unique.begin(), unique.end()) == unique.end()) << "query " << q << " visits an entry twice";
    }
}

TEST_F(ParticleInteractTest, TwoCloseParticlesTakeEqualAndOppositePushes)
{
    GeoDetailBuilder b;
    cloud(b, { { 0., 0., 0. }, { 0.05, 0., 0. } });
    ParticleForceResult result;
    std::string error;

    ASSERT_TRUE(ParticleInteract::apply(b, ParticleForceCommonParams(), pushOnly(0.1, 10.), &result, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    ASSERT_EQ(2u, force.size());
    // 10 * (1 - 0.05 / 0.1).
    expectVec({ -5., 0., 0. }, force[0], 1e-5, "first");
    expectVec({ 5., 0., 0. }, force[1], 1e-5, "second");
    EXPECT_EQ(0, result.massless);
}

TEST_F(ParticleInteractTest, ParticlesFartherThanTheRadiusTakeNoPush)
{
    GeoDetailBuilder b;
    cloud(b, { { 0., 0., 0. }, { 0.1, 0., 0. }, { 0.3, 0., 0. } });
    std::string error;

    ASSERT_TRUE(ParticleInteract::apply(b, ParticleForceCommonParams(), pushOnly(0.1, 10.), NULL, &error)) << error;
    for (const Vec3& f : vectors(b.detail(), kGeoParticleAttrForce)) {
        expectVec({ 0., 0., 0. }, f, 0., "apart");
    }
}

TEST_F(ParticleInteractTest, TwoCloseParticlesSeparateSymmetrically)
{
    GeoDetailBuilder b;
    cloud(b, { { -0.025, 0.5, 0. }, { 0.025, 0.5, 0. } });
    const ParticleInteractParams p = pushOnly(0.1, 10.);
    const float dt = 1.f / 24.f;
    std::string error;

    for (int step = 0; step < 24; ++step) {
        ASSERT_TRUE(ParticleInteract::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
        GeoParticles::step(b, eGeoParticleIntegratorSymplecticEuler, dt);
    }
    const std::vector<Vec3> at = positions(b.detail());
    ASSERT_EQ(2u, at.size());
    EXPECT_GT(distance(at[0], at[1]), 0.1);
    // Equal and opposite in float: the second mirrors the first exactly.
    EXPECT_EQ(0., at[0][0] + at[1][0]);
    EXPECT_FLOAT_EQ(0.5f, (float)at[0][1]);
    EXPECT_FLOAT_EQ(0.5f, (float)at[1][1]);
    EXPECT_EQ(0., at[0][2]);
    EXPECT_EQ(0., at[1][2]);
    const std::vector<Vec3> v = vectors(b.detail(), kGeoParticleAttrVelocity);
    EXPECT_LT(v[0][0], 0.);
    EXPECT_EQ(0., v[0][0] + v[1][0]);
}

TEST_F(ParticleInteractTest, CoincidentParticlesPartInOppositeDirections)
{
    GeoDetailBuilder b;
    cloud(b, { { 1., 1., 1. }, { 1., 1., 1. } });
    std::string error;

    ASSERT_TRUE(ParticleInteract::apply(b, ParticleForceCommonParams(), pushOnly(0.1, 10.), NULL, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    ASSERT_EQ(2u, force.size());
    EXPECT_NEAR(10., length(force[0]), 1e-5);
    for (std::size_t c = 0; c < 3; ++c) {
        EXPECT_EQ(0., force[0][c] + force[1][c]) << "component " << c;
    }
}

TEST_F(ParticleInteractTest, AttractionPullsPairsInTheBandTogether)
{
    GeoDetailBuilder b;
    // 0.15 apart: halfway across the band from 0.1 to 0.2, where the pull peaks; 0.125 is a quarter of the way.
    cloud(b, { { 0., 0., 0. }, { 0.15, 0., 0. }, { 10., 0., 0. }, { 10.125, 0., 0. } });
    ParticleInteractParams p = pushOnly(0.1, 10.);
    p.attraction = 4.;
    p.attractionRadius = 0.2;
    std::string error;

    ASSERT_TRUE(ParticleInteract::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    ASSERT_EQ(4u, force.size());
    expectVec({ 4., 0., 0. }, force[0], 1e-5, "peak, first");
    expectVec({ -4., 0., 0. }, force[1], 1e-5, "peak, second");
    expectVec({ 2., 0., 0. }, force[2], 1e-5, "quarter, first");
    expectVec({ -2., 0., 0. }, force[3], 1e-5, "quarter, second");
}

TEST_F(ParticleInteractTest, PscaleScalesTheRadiusByThePairsMean)
{
    const std::vector<Vec3> at = { { 0., 0., 0. }, { 0.15, 0., 0. } };
    std::string error;
    {
        GeoDetailBuilder b;
        cloud(b, at);
        addScalar(b, kGeoParticleAttrPscale, { 1., 3. });
        ParticleInteractParams p = pushOnly(0.1, 10.);
        p.usePscale = true;
        ASSERT_TRUE(ParticleInteract::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
        // r = 0.1 * 2: 10 * (1 - 0.15 / 0.2).
        expectVec({ -2.5, 0., 0. }, vectors(b.detail(), kGeoParticleAttrForce)[0], 1e-5, "with pscale");
    }
    {
        GeoDetailBuilder b;
        cloud(b, at);
        addScalar(b, kGeoParticleAttrPscale, { 1., 3. });
        ASSERT_TRUE(ParticleInteract::apply(b, ParticleForceCommonParams(), pushOnly(0.1, 10.), NULL, &error)) << error;
        expectVec({ 0., 0., 0. }, vectors(b.detail(), kGeoParticleAttrForce)[0], 0., "Use Pscale off");
    }
}

TEST_F(ParticleInteractTest, ScaleAttributeTakesThePairsMean)
{
    GeoDetailBuilder b;
    cloud(b, { { 0., 0., 0. }, { 0.05, 0., 0. } });
    addScalar(b, "strength", { 0., 3. });
    ParticleForceCommonParams common;
    common.scaleAttribute = "strength";
    std::string error;

    ASSERT_TRUE(ParticleInteract::apply(b, common, pushOnly(0.1, 10.), NULL, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    expectVec({ -7.5, 0., 0. }, force[0], 1e-5, "first");
    expectVec({ 7.5, 0., 0. }, force[1], 1e-5, "second");
}

TEST_F(ParticleInteractTest, ParticlesOutsideTheGroupNeitherPushNorArePushed)
{
    GeoDetailBuilder b;
    cloud(b, { { 0., 0., 0. }, { 0.05, 0., 0. }, { 0.025, 0.01, 0. } });
    ParticleForceCommonParams common;
    common.group = "0-1";
    std::string error;

    ASSERT_TRUE(ParticleInteract::apply(b, common, pushOnly(0.1, 10.), NULL, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    ASSERT_EQ(3u, force.size());
    expectVec({ -5., 0., 0. }, force[0], 1e-5, "first");
    expectVec({ 5., 0., 0. }, force[1], 1e-5, "second");
    expectVec({ 0., 0., 0. }, force[2], 0., "outside the group");
}

TEST_F(ParticleInteractTest, MasslessParticlesNeitherPushNorArePushedAndAreCounted)
{
    GeoDetailBuilder b;
    cloud(b, { { 0., 0., 0. }, { 0.05, 0., 0. }, { -0.05, 0., 0. } }, { 1., 0., 1. });
    ParticleForceResult result;
    std::string error;

    ASSERT_TRUE(ParticleInteract::apply(b, ParticleForceCommonParams(), pushOnly(0.1, 10.), &result, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    ASSERT_EQ(3u, force.size());
    expectVec({ 5., 0., 0. }, force[0], 1e-5, "first, pushed by the third only");
    expectVec({ 0., 0., 0. }, force[1], 0., "massless");
    expectVec({ -5., 0., 0. }, force[2], 1e-5, "third");
    EXPECT_EQ(1, result.massless);
}

TEST_F(ParticleInteractTest, DisabledOrZeroRadiusLeavesTheForceAlone)
{
    std::string error;
    {
        GeoDetailBuilder b;
        cloud(b, { { 0., 0., 0. }, { 0.05, 0., 0. } });
        ParticleForceCommonParams common;
        common.enable = false;
        ASSERT_TRUE(ParticleInteract::apply(b, common, pushOnly(0.1, 10.), NULL, &error)) << error;
        EXPECT_TRUE(b.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrForce) == NULL);
    }
    {
        GeoDetailBuilder b;
        cloud(b, { { 0., 0., 0. }, { 0.05, 0., 0. } });
        ASSERT_TRUE(ParticleInteract::apply(b, ParticleForceCommonParams(), pushOnly(0., 10.), NULL, &error)) << error;
        for (const Vec3& f : vectors(b.detail(), kGeoParticleAttrForce)) {
            expectVec({ 0., 0., 0. }, f, 0., "zero radius");
        }
    }
}

TEST_F(ParticleInteractTest, AnAbortStopsTheGatherBeforeAnyForceIsWritten)
{
    // A crowded cloud: every particle has thousands of neighbours.
    const int count = 5000;
    GeoDetailBuilder start;
    cloud(start, scattered(count, 0.01));
    GeoAttributeDesc fDesc { kGeoParticleAttrForce, eGeoStorageFloat32, 3, eGeoTypeInfoVector, false };
    GeoAttribute& f = start.addAttribute(eGeoAttribClassPoint, fDesc);
    for (std::size_t i = 0; i < (std::size_t)count; ++i) {
        f.set<float>(i, 1.f, 0);
        f.set<float>(i, 2.f, 1);
        f.set<float>(i, 3.f, 2);
    }
    const GeoDetail before = start.finish();
    const ParticleInteractParams p = pushOnly(0.1, 10.);
    std::string error;

    {
        AppTLS::ThreadBudgetScope budget(1);
        GeoDetailBuilder b(before);
        std::atomic<int> calls { 0 };
        const ParticleInteract::AbortFunc stop = [&calls]() {
            ++calls;

            return true;
        };
        EXPECT_FALSE(ParticleInteract::apply(b, ParticleForceCommonParams(), p, NULL, &error, stop));
        // The first check stops it.
        EXPECT_EQ(1, calls.load());
        const std::vector<float> forces = rawForces(b.detail());
        ASSERT_EQ(3u * count, forces.size());
        std::size_t changed = 0;
        for (std::size_t i = 0; i < forces.size(); ++i) {
            if (forces[i] != (float)(1 + i % 3)) {
                ++changed;
            }
        }
        EXPECT_EQ(0u, changed);
    }
    {
        // A callback that never stops is asked before every 256 particles, even within one
        // crowded cell, and changes nothing.
        GeoDetailBuilder b(before);
        std::atomic<int> calls { 0 };
        const ParticleInteract::AbortFunc never = [&calls]() {
            ++calls;

            return false;
        };
        ASSERT_TRUE(ParticleInteract::apply(b, ParticleForceCommonParams(), p, NULL, &error, never)) << error;
        EXPECT_EQ((count + 255) / 256, calls.load());
        GeoDetailBuilder plain(before);
        ASSERT_TRUE(ParticleInteract::apply(plain, ParticleForceCommonParams(), p, NULL, &error)) << error;
        EXPECT_TRUE(rawForces(b.detail()) == rawForces(plain.detail()));
    }
}

TEST_F(ParticleInteractTest, AHundredThousandParticlesKeepTheirTotalMomentum)
{
    GeoDetailBuilder b(scatteredCloud(100000, 3.));
    ParticleInteractParams p;
    p.radius = 0.1;
    p.separation = 10.;
    p.attraction = 3.;
    p.attractionRadius = 0.2;
    p.usePscale = true;
    std::string error;

    ASSERT_TRUE(ParticleInteract::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    ASSERT_EQ(100000u, force.size());
    Vec3 total = { 0., 0., 0. };
    double size = 0.;
    for (const Vec3& f : force) {
        for (std::size_t c = 0; c < 3; ++c) {
            total[c] += f[c];
        }
        size += length(f);
    }
    // Every pair cancels before float rounding, which is about 1e-7 of each particle's force.
    EXPECT_GT(size, 1000.);
    for (std::size_t c = 0; c < 3; ++c) {
        EXPECT_LE(std::abs(total[c]), 1e-6 * size) << "component " << c;
    }
}

// A million particles in a cube of side 6 with a radius of 0.1 give about 19 neighbours each.
TEST_F(ParticleInteractTest, AMillionParticlesTimeOneSubstep)
{
    const int count = 1000000;
    GeoDetailBuilder b(scatteredCloud(count, 3.));
    ParticleInteractParams p;
    p.radius = 0.1;
    p.separation = 10.;
    p.attraction = 3.;
    p.attractionRadius = 0.2;
    p.usePscale = false;
    std::string error;

    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    const bool ok = ParticleInteract::apply(b, ParticleForceCommonParams(), p, NULL, &error);
    const std::chrono::steady_clock::time_point stop = std::chrono::steady_clock::now();

    ASSERT_TRUE(ok) << error;
    std::cout << "ParticleInteract 1M substep ms: "
              << std::chrono::duration<double, std::milli>(stop - start).count() << std::endl;

    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    ASSERT_EQ((std::size_t)count, force.size());
    bool finite = true;
    for (const Vec3& f : force) {
        finite = finite && std::isfinite(f[0]) && std::isfinite(f[1]) && std::isfinite(f[2]);
    }
    EXPECT_TRUE(finite);
}

TEST_F(ParticleInteractTest, OneAndEightThreadsGiveIdenticalForces)
{
    const GeoDetail start = scatteredCloud(50000, 2.5);
    ParticleInteractParams p;
    p.radius = 0.1;
    p.attraction = 3.;
    p.attractionRadius = 0.2;
    std::vector<float> one;
    std::vector<float> eight;
    std::string error;
    {
        AppTLS::ThreadBudgetScope budget(1);
        GeoDetailBuilder b(start);
        ASSERT_TRUE(ParticleInteract::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
        one = rawForces(b.detail());
    }
    {
        AppTLS::ThreadBudgetScope budget(8);
        GeoDetailBuilder b(start);
        ASSERT_TRUE(ParticleInteract::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
        eight = rawForces(b.detail());
    }
    ASSERT_EQ(150000u, one.size());
    ASSERT_EQ(one.size(), eight.size());
    std::size_t different = 0;
    std::size_t nonzero = 0;
    for (std::size_t i = 0; i < one.size(); ++i) {
        if (one[i] != eight[i]) {
            ++different;
        }
        if (one[i] != 0.f) {
            ++nonzero;
        }
    }
    EXPECT_EQ(0u, different);
    EXPECT_GT(nonzero, 1000u);
}

// Default ParticleInteract on particles born by a default ParticleEmit, in 3D and in 2D space: they push
// apart once they overlap, and not before.
TEST_F(ParticleInteractTest, TheDefaultsPushOverlappingParticlesBornWithTheDefaultPscale)
{
    const ParticleEmitParams born;
    for (double pscale : { born.pscale, born.pixelPscale }) {
        for (double apart : { 1.5, 2.5 }) {
            GeoDetailBuilder b;
            cloud(b, { { 0., 0., 0. }, { apart * pscale, 0., 0. } });
            addScalar(b, kGeoParticleAttrPscale, { pscale, pscale });
            std::string error;
            ASSERT_TRUE(ParticleInteract::apply(b, ParticleForceCommonParams(), ParticleInteractParams(), NULL, &error)) << error;
            const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
            ASSERT_EQ(2u, force.size());
            if (apart < 2.) {
                EXPECT_LT(force[0][0], 0.) << pscale;
                EXPECT_GT(force[1][0], 0.) << pscale;
            } else {
                EXPECT_EQ(0., length(force[0])) << pscale;
                EXPECT_EQ(0., length(force[1])) << pscale;
            }
        }
    }
}

TEST_F(ParticleInteractTest, AParticleInteractInASolverPartsTwoPointsAboutTheirMidpoint)
{
    NodePtr points = twoPoints();
    ASSERT_TRUE(points != NULL);
    const std::vector<Vec3> start = pullPositions(points, kStartFrame);
    ASSERT_EQ(2u, start.size());
    const double before = distance(start[0], start[1]);
    ASSERT_GT(before, 0.);

    NodePtr interact;
    NodePtr sim = particleLoop(points, PLUGINID_NATRON_PARTICLEINTERACT, &interact);
    ASSERT_TRUE(sim != NULL);
    setDouble(interact, kParticleInteractParamRadius, 4. * before);
    setBool(interact, kParticleInteractParamUsePscale, false);

    const std::vector<Vec3> p = pullPositions(sim, kStartFrame + 6.);
    ASSERT_EQ(2u, p.size());
    EXPECT_GT(distance(p[0], p[1]), before + 1e-3);
    for (std::size_t c = 0; c < 3; ++c) {
        EXPECT_NEAR(start[0][c] + start[1][c], p[0][c] + p[1][c], 1e-5) << "midpoint component " << c;
    }
}
