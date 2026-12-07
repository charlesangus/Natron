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
#include <cmath>
#include <cstddef>
#include <cstdint>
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
#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Loop/GeoSolverBegin.h"
#include "Engine/Nodes/Loop/GeoSolverEnd.h"
#include "Engine/Nodes/Particles/ParticleAttract.h"
#include "Engine/Nodes/Particles/ParticleAxisForce.h"
#include "Engine/Nodes/Particles/ParticleCurlNoise.h"
#include "Engine/Nodes/Particles/ParticleDrag.h"
#include "Engine/Nodes/Particles/ParticleEmit.h"
#include "Engine/Nodes/Particles/ParticleForce.h"
#include "Engine/Nodes/Particles/ParticleForceCommon.h"
#include "Engine/Nodes/Particles/ParticleLoopBegin.h"
#include "Engine/Nodes/Particles/ParticleLoopEnd.h"
#include "Engine/Nodes/Particles/ParticleSpeedLimit.h"
#include "Engine/Nodes/Particles/ParticleWind.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::array<double, 3> Vec3;

const double kStartFrame = 1.;

// Particles at the given positions with the given velocities, and a mass attribute when
// masses is not empty.
void
cloud(GeoDetailBuilder& b,
      const std::vector<Vec3>& positions,
      const std::vector<Vec3>& velocities,
      const std::vector<double>& masses = std::vector<double>())
{
    const GeoOffset first = b.appendPoints((GeoIndex)positions.size());
    GeoAttributeDesc vDesc { kGeoParticleAttrVelocity, eGeoStorageFloat32, 3, eGeoTypeInfoVector, false };
    GeoAttribute& v = b.addAttribute(eGeoAttribClassPoint, vDesc);

    for (std::size_t i = 0; i < positions.size(); ++i) {
        const GeoOffset p = first + (GeoOffset)i;
        b.setPointPosition(p, positions[i][0], positions[i][1], positions[i][2]);
        for (int c = 0; c < 3; ++c) {
            v.set<float>((std::size_t)p, (float)velocities[i][(std::size_t)c], c);
        }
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

const std::vector<Vec3> kFourAtRest = { { 0., 0., 0. }, { 1., 0., 0. }, { 2., 0., 0. }, { 3., 0., 0. } };
const std::vector<Vec3> kFourVelocities = { { 1., 2., 3. }, { -2., 0., 4. }, { 0., -5., 0. }, { 0.5, 0.25, -1. } };

// Points at the given positions, with an int id attribute when ids is not empty.
GeoDetail
targetPoints(const std::vector<Vec3>& positions,
             const std::vector<int>& ids = std::vector<int>())
{
    GeoDetailBuilder b;
    if (positions.empty()) {
        return b.finish();
    }
    const GeoOffset first = b.appendPoints((GeoIndex)positions.size());

    for (std::size_t i = 0; i < positions.size(); ++i) {
        b.setPointPosition(first + (GeoOffset)i, positions[i][0], positions[i][1], positions[i][2]);
    }
    if (!ids.empty()) {
        GeoAttributeDesc desc { kGeoParticleAttrId, eGeoStorageInt32, 1, eGeoTypeInfoNone, false };
        GeoAttribute& id = b.addAttribute(eGeoAttribClassPoint, desc);
        for (std::size_t i = 0; i < ids.size(); ++i) {
            id.set<std::int32_t>((std::size_t)(first + (GeoOffset)i), (std::int32_t)ids[i]);
        }
    }

    return b.finish();
}

// count positions spread over [-extent, extent]^3 by a fixed sequence.
std::vector<Vec3>
scattered(int count,
          double extent)
{
    std::vector<Vec3> out;
    std::uint32_t state = 12345u;

    for (int i = 0; i < count; ++i) {
        Vec3 p;
        for (std::size_t c = 0; c < 3; ++c) {
            state = state * 1664525u + 1013904223u;
            p[c] = extent * (2. * (double)(state >> 8) / (double)(1u << 24) - 1.);
        }
        out.push_back(p);
    }

    return out;
}

double
distance(const Vec3& a,
         const Vec3& b)
{
    return length({ a[0] - b[0], a[1] - b[1], a[2] - b[2] });
}

// The curl noise field at each position: the force it gives particles of mass 1 at rest.
std::vector<Vec3>
curlField(const std::vector<Vec3>& at,
          const ParticleCurlNoiseParams& params)
{
    GeoDetailBuilder b;
    cloud(b, at, std::vector<Vec3>(at.size(), Vec3 { 0., 0., 0. }));
    ParticleCurlNoiseParams p = params;
    p.mode = eParticleCurlNoiseModeForce;
    p.amplitude = 1.;
    std::string error;

    EXPECT_TRUE(ParticleCurlNoise::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;

    return vectors(b.detail(), kGeoParticleAttrForce);
}
} // namespace

class ParticleForcesTest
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

    // The first point of a cube, alone.
    NodePtr onePoint()
    {
        NodePtr cube = add(PLUGINID_NATRON_GEOPRIMITIVE);

        if (!cube) {
            return cube;
        }
        setChoice(cube, kGeoPrimitiveParamType, (int)eGeoShapeCube);

        return wrangle(cube, "if (@ptnum != 0) { int r = removepoint(0, @ptnum); }");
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

    static void setInt(const NodePtr& node,
                       const char* name,
                       int value)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));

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

    double fps()
    {
        return getApp()->getProjectFrameRate();
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(ParticleForcesTest, PluginIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_PARTICLEFORCE, 1, "ParticleForce");
    expectNativeIdentity(PLUGINID_NATRON_PARTICLEWIND, 1, "ParticleWind");
    expectNativeIdentity(PLUGINID_NATRON_PARTICLEDRAG, 1, "ParticleDrag");
    expectNativeIdentity(PLUGINID_NATRON_PARTICLESPEEDLIMIT, 1, "ParticleSpeedLimit");
    expectNativeIdentity(PLUGINID_NATRON_PARTICLECURLNOISE, 1, "ParticleCurlNoise");
    expectNativeIdentity(PLUGINID_NATRON_PARTICLEATTRACT, 1, "ParticleAttract");
    expectNativeIdentity(PLUGINID_NATRON_PARTICLEAXISFORCE, 1, "ParticleAxisForce");
}

TEST_F(ParticleForcesTest, ForceAddsMassTimesGravityPlusTheForce)
{
    GeoDetailBuilder b;
    cloud(b, { { 0., 0., 0. }, { 1., 0., 0. }, { 2., 0., 0. } }, { { 0., 0., 0. }, { 0., 0., 0. }, { 0., 0., 0. } }, { 1., 2., 0.5 });
    ParticleForceParams p;
    p.gravity = { 0., -9.8, 1. };
    p.force = { 1., 2., 3. };
    ParticleForceResult result;
    std::string error;

    ASSERT_TRUE(ParticleForce::apply(b, ParticleForceCommonParams(), p, &result, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    ASSERT_EQ(3u, force.size());
    expectVec({ 1., 2. - 9.8, 3. + 1. }, force[0], 1e-5, "mass 1");
    expectVec({ 1., 2. - 19.6, 3. + 2. }, force[1], 1e-5, "mass 2");
    expectVec({ 1., 2. - 4.9, 3. + 0.5 }, force[2], 1e-5, "mass 0.5");
    EXPECT_EQ(0, result.massless);
}

TEST_F(ParticleForcesTest, ForceAddsToTheForceAlreadyThere)
{
    GeoDetailBuilder b;
    cloud(b, { { 0., 0., 0. } }, { { 0., 0., 0. } });
    ParticleForceParams p;
    p.gravity = { 0., -1., 0. };
    std::string error;

    ASSERT_TRUE(ParticleForce::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
    ASSERT_TRUE(ParticleForce::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
    // No mass attribute is a mass of 1.
    expectVec({ 0., -2., 0. }, vectors(b.detail(), kGeoParticleAttrForce)[0], 1e-6, "twice");
}

TEST_F(ParticleForcesTest, ParticlesWithoutPositiveMassTakeNoForceAndAreCounted)
{
    GeoDetailBuilder b;
    cloud(b, { { 0., 0., 0. }, { 1., 0., 0. }, { 2., 0., 0. } }, { { 1., 0., 0. }, { 1., 0., 0. }, { 1., 0., 0. } }, { 1., 0., -1. });
    ParticleWindParams p;
    p.wind = { 0., 0., 0. };
    ParticleForceResult result;
    std::string error;

    ASSERT_TRUE(ParticleWind::apply(b, ParticleForceCommonParams(), p, &result, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    expectVec({ -1., 0., 0. }, force[0], 1e-6, "mass 1");
    expectVec({ 0., 0., 0. }, force[1], 0., "mass 0");
    expectVec({ 0., 0., 0. }, force[2], 0., "mass -1");
    EXPECT_EQ(2, result.massless);
}

TEST_F(ParticleForcesTest, WindAddsAirResistanceTimesTheVelocityDifference)
{
    GeoDetailBuilder b;
    cloud(b, kFourAtRest, kFourVelocities);
    ParticleWindParams p;
    p.wind = { 2., -1., 0.5 };
    p.airResistance = 3.;
    std::string error;

    ASSERT_TRUE(ParticleWind::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    ASSERT_EQ(4u, force.size());
    for (std::size_t i = 0; i < 4; ++i) {
        const Vec3& v = kFourVelocities[i];
        expectVec({ 3. * (2. - v[0]), 3. * (-1. - v[1]), 3. * (0.5 - v[2]) }, force[i], 1e-5, "point " + std::to_string(i));
    }
}

TEST_F(ParticleForcesTest, DragOpposesTheVelocity)
{
    GeoDetailBuilder b;
    cloud(b, kFourAtRest, kFourVelocities);
    ParticleDragParams p;
    p.drag = 0.5;
    std::string error;

    ASSERT_TRUE(ParticleDrag::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    ASSERT_EQ(4u, force.size());
    for (std::size_t i = 0; i < 4; ++i) {
        const Vec3& v = kFourVelocities[i];
        expectVec({ -0.5 * v[0], -0.5 * v[1], -0.5 * v[2] }, force[i], 1e-6, "point " + std::to_string(i));
    }
}

TEST_F(ParticleForcesTest, SpeedLimitClampsTheSpeedAndKeepsTheDirection)
{
    GeoDetailBuilder b;
    cloud(b, kFourAtRest, { { 0., 0., 0. }, { 0.3, 0., 0.4 }, { 0., 3., 4. }, { 12., 0., -16. } });
    ParticleSpeedLimitParams p;
    p.minimumSpeed = 1.;
    p.maximumSpeed = 10.;
    std::string error;

    ASSERT_TRUE(ParticleSpeedLimit::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
    const std::vector<Vec3> v = vectors(b.detail(), kGeoParticleAttrVelocity);
    ASSERT_EQ(4u, v.size());
    // At rest stays at rest; 0.5 is raised to 1; 5 is left; 20 is lowered to 10.
    expectVec({ 0., 0., 0. }, v[0], 0., "at rest");
    expectVec({ 0.6, 0., 0.8 }, v[1], 1e-5, "too slow");
    expectVec({ 0., 3., 4. }, v[2], 0., "inside");
    expectVec({ 6., 0., -8. }, v[3], 1e-5, "too fast");
    // Velocity limits do not touch force.
    expectVec({ 0., 0., 0. }, vectors(b.detail(), kGeoParticleAttrForce)[3], 0., "force");
}

TEST_F(ParticleForcesTest, SpeedLimitLetsTheMaximumWinWhenTheLimitsCross)
{
    GeoDetailBuilder b;
    cloud(b, { { 0., 0., 0. }, { 1., 0., 0. } }, { { 1., 0., 0. }, { 0., 0., 9. } });
    ParticleSpeedLimitParams p;
    p.minimumSpeed = 5.;
    p.maximumSpeed = 2.;
    std::string error;

    ASSERT_TRUE(ParticleSpeedLimit::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
    const std::vector<Vec3> v = vectors(b.detail(), kGeoParticleAttrVelocity);
    EXPECT_NEAR(2., length(v[0]), 1e-5);
    EXPECT_NEAR(2., length(v[1]), 1e-5);
}

TEST_F(ParticleForcesTest, GroupRestrictsTheParticlesThatTakeTheForce)
{
    GeoDetailBuilder b;
    cloud(b, kFourAtRest, kFourVelocities);
    ParticleForceCommonParams common;
    common.group = "0 2";
    ParticleDragParams p;
    std::string error;

    ASSERT_TRUE(ParticleDrag::apply(b, common, p, NULL, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    ASSERT_EQ(4u, force.size());
    expectVec({ -1., -2., -3. }, force[0], 1e-6, "point 0");
    expectVec({ 0., 0., 0. }, force[1], 0., "point 1");
    expectVec({ 0., 5., 0. }, force[2], 1e-6, "point 2");
    expectVec({ 0., 0., 0. }, force[3], 0., "point 3");
}

TEST_F(ParticleForcesTest, GroupRestrictsTheSpeedLimit)
{
    GeoDetailBuilder b;
    cloud(b, { { 0., 0., 0. }, { 1., 0., 0. } }, { { 0., 20., 0. }, { 0., 20., 0. } });
    ParticleForceCommonParams common;
    common.group = "1";
    std::string error;

    ASSERT_TRUE(ParticleSpeedLimit::apply(b, common, ParticleSpeedLimitParams(), NULL, &error)) << error;
    const std::vector<Vec3> v = vectors(b.detail(), kGeoParticleAttrVelocity);
    expectVec({ 0., 20., 0. }, v[0], 0., "outside the group");
    expectVec({ 0., 10., 0. }, v[1], 1e-5, "in the group");
}

TEST_F(ParticleForcesTest, ScaleAttributeMultipliesTheForceParticleByParticle)
{
    GeoDetailBuilder b;
    cloud(b, { { 0., 0., 0. }, { 1., 0., 0. }, { 2., 0., 0. } }, { { 0., 0., 0. }, { 0., 0., 0. }, { 0., 0., 0. } });
    addScalar(b, "falloff", { 0., 0.5, 2. });
    ParticleForceCommonParams common;
    common.scaleAttribute = " falloff ";
    ParticleForceParams p;
    p.gravity = { 0., 0., 0. };
    p.force = { 2., 0., -4. };
    std::string error;

    ASSERT_TRUE(ParticleForce::apply(b, common, p, NULL, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    expectVec({ 0., 0., 0. }, force[0], 0., "scale 0");
    expectVec({ 1., 0., -2. }, force[1], 1e-6, "scale 0.5");
    expectVec({ 4., 0., -8. }, force[2], 1e-6, "scale 2");
}

TEST_F(ParticleForcesTest, ScaleAttributeBlendsTowardTheSpeedLimits)
{
    GeoDetailBuilder b;
    // Too fast for the maximum of 10, and too slow for a minimum of 4.
    cloud(b, { { 0., 0., 0. }, { 1., 0., 0. }, { 2., 0., 0. }, { 3., 0., 0. }, { 4., 0., 0. }, { 5., 0., 0. } },
          { { 0., 0., 20. }, { 0., 0., 20. }, { 0., 0., 20. }, { 0., 0., 20. }, { 0., 0., 20. }, { 0., 2., 0. } });
    addScalar(b, "limit", { 1., 0.5, 0., -1., 2., 0.5 });
    ParticleForceCommonParams common;
    common.scaleAttribute = "limit";
    ParticleSpeedLimitParams p;
    p.minimumSpeed = 4.;
    p.maximumSpeed = 10.;
    std::string error;

    ASSERT_TRUE(ParticleSpeedLimit::apply(b, common, p, NULL, &error)) << error;
    const std::vector<Vec3> v = vectors(b.detail(), kGeoParticleAttrVelocity);
    ASSERT_EQ(6u, v.size());
    expectVec({ 0., 0., 10. }, v[0], 1e-5, "scale 1");
    expectVec({ 0., 0., 15. }, v[1], 1e-5, "scale 0.5 halfway down");
    expectVec({ 0., 0., 20. }, v[2], 0., "scale 0 is off");
    expectVec({ 0., 0., 20. }, v[3], 0., "a negative scale is off");
    expectVec({ 0., 0., 10. }, v[4], 1e-5, "scale 2 is full");
    expectVec({ 0., 3., 0. }, v[5], 1e-5, "scale 0.5 halfway up");
}

TEST_F(ParticleForcesTest, AMissingOrVectorScaleAttributeIsAnError)
{
    GeoDetailBuilder b;
    cloud(b, kFourAtRest, kFourVelocities);
    ParticleForceCommonParams common;
    std::string error;

    common.scaleAttribute = "nothing";
    EXPECT_FALSE(ParticleDrag::apply(b, common, ParticleDragParams(), NULL, &error));
    EXPECT_NE(std::string::npos, error.find("nothing")) << error;

    error.clear();
    common.scaleAttribute = kGeoParticleAttrVelocity;
    EXPECT_FALSE(ParticleDrag::apply(b, common, ParticleDragParams(), NULL, &error));
    EXPECT_FALSE(error.empty());
}

TEST_F(ParticleForcesTest, DisabledLeavesTheParticlesAlone)
{
    GeoDetailBuilder b;
    cloud(b, kFourAtRest, kFourVelocities);
    ParticleForceCommonParams common;
    common.enable = false;
    std::string error;

    ASSERT_TRUE(ParticleSpeedLimit::apply(b, common, ParticleSpeedLimitParams { 100., 200. }, NULL, &error)) << error;
    const std::vector<Vec3> v = vectors(b.detail(), kGeoParticleAttrVelocity);
    for (std::size_t i = 0; i < 4; ++i) {
        expectVec(kFourVelocities[i], v[i], 0., "point " + std::to_string(i));
    }
}

TEST_F(ParticleForcesTest, WindConvergesTheVelocityToTheWind)
{
    GeoDetailBuilder b;
    cloud(b, kFourAtRest, kFourVelocities, { 0.5, 1., 2., 1.5 });
    ParticleWindParams p;
    p.wind = { 3., 0., -1. };
    p.airResistance = 2.;
    const float dt = 0.01f;
    std::string error;

    // 15 seconds is at least 15 time constants of mass / air resistance for every particle.
    for (int n = 0; n < 1500; ++n) {
        ASSERT_TRUE(ParticleWind::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
        GeoParticles::step(b, eGeoParticleIntegratorSymplecticEuler, dt);
    }
    const std::vector<Vec3> v = vectors(b.detail(), kGeoParticleAttrVelocity);
    ASSERT_EQ(4u, v.size());
    for (std::size_t i = 0; i < 4; ++i) {
        expectVec(p.wind, v[i], 1e-3, "point " + std::to_string(i));
    }
}

TEST_F(ParticleForcesTest, AParticleForceInASolverFallsUnderItsDefaultGravity)
{
    NodePtr point = onePoint();
    ASSERT_TRUE(point != NULL);
    const std::vector<Vec3> start = pullPositions(point, kStartFrame);
    ASSERT_EQ(1u, start.size());

    NodePtr force;
    NodePtr sim = particleLoop(point, PLUGINID_NATRON_PARTICLEFORCE, &force);
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 2);

    const double frame = 13.;
    const std::vector<Vec3> p = pullPositions(sim, frame);
    ASSERT_EQ(1u, p.size());
    ASSERT_GT(fps(), 0.);
    const double dt = 1. / (fps() * 2.);
    const int n = (int)((frame - kStartFrame) * 2.);
    // Symplectic Euler from rest: y0 + g dt^2 n (n + 1) / 2.
    EXPECT_NEAR(start[0][1] - 9.8 * dt * dt * n * (n + 1) / 2., p[0][1], 1e-3);
    EXPECT_FLOAT_EQ((float)start[0][0], (float)p[0][0]);
    EXPECT_FLOAT_EQ((float)start[0][2], (float)p[0][2]);
}

TEST_F(ParticleForcesTest, PixelGravityUsedIn2DOnly)
{
    GeoDetailBuilder spatial;
    cloud(spatial, { { 0., 0., 0. } }, { { 0., 0., 0. } });
    GeoDetailBuilder planar;
    cloud(planar, { { 0., 0., 0. } }, { { 0., 0., 0. } });
    ParticleForceParams p;
    std::string error;

    ASSERT_TRUE(ParticleForce::apply(spatial, ParticleForceCommonParams(), p, NULL, &error)) << error;
    p.planar = true;
    ASSERT_TRUE(ParticleForce::apply(planar, ParticleForceCommonParams(), p, NULL, &error)) << error;
    expectVec({ 0., -9.8, 0. }, vectors(spatial.detail(), kGeoParticleAttrForce)[0], 1e-5, "3D");
    expectVec({ 0., -200., 0. }, vectors(planar.detail(), kGeoParticleAttrForce)[0], 1e-4, "2D");

    NodePtr point = onePoint();
    ASSERT_TRUE(point != NULL);
    const std::vector<Vec3> start = pullPositions(point, kStartFrame);
    ASSERT_EQ(1u, start.size());
    NodePtr force;
    NodePtr sim = particleLoop(point, PLUGINID_NATRON_PARTICLEFORCE, &force);
    ASSERT_TRUE(sim != NULL);
    ASSERT_TRUE(force != NULL);
    const double frame = 13.;
    ASSERT_GT(fps(), 0.);
    const double dt = 1. / fps();
    const int n = (int)(frame - kStartFrame);
    const double fall = dt * dt * n * (n + 1) / 2.;

    const std::vector<Vec3> inSpace = pullPositions(sim, frame);
    ASSERT_EQ(1u, inSpace.size());
    EXPECT_NEAR(start[0][1] - 9.8 * fall, inSpace[0][1], 1e-3);

    const U64 forceHash = force->getEffectInstance()->getHash();
    setChoice(sim, kParticleLoopEndParamSpace, (int)eGeoParticleSpace2D);
    EXPECT_NE(forceHash, force->getEffectInstance()->getHash());
    const std::vector<Vec3> inPlane = pullPositions(sim, frame);
    ASSERT_EQ(1u, inPlane.size());
    EXPECT_NEAR(start[0][1] - 200. * fall, inPlane[0][1], 1e-2);
}

namespace {
// Positions a few units from the origin and velocities of tens to hundreds per second, so speed
// limits, radii and noise frequencies at either scale tell the results apart.
const std::vector<Vec3> kTwinPositions = { { 0.5, 0., 0. }, { 2., 1., 0. }, { 0., 2.5, 0. }, { -4., 0.5, 0. } };
const std::vector<Vec3> kTwinVelocities = { { 5., 0., 0. }, { 0., -60., 0. }, { 150., 150., 0. }, { -400., 0., 0. } };

// Runs apply on the twin cloud and returns its force and v, one after the other.
template <typename Apply>
std::vector<Vec3>
twinResult(const Apply& apply)
{
    GeoDetailBuilder b;
    cloud(b, kTwinPositions, kTwinVelocities);
    std::string error;
    EXPECT_TRUE(apply(b, &error)) << error;
    std::vector<Vec3> out = vectors(b.detail(), kGeoParticleAttrForce);
    const std::vector<Vec3> v = vectors(b.detail(), kGeoParticleAttrVelocity);
    out.insert(out.end(), v.begin(), v.end());

    return out;
}

void
expectSameVectors(const std::vector<Vec3>& expected,
                  const std::vector<Vec3>& actual,
                  const std::string& what)
{
    ASSERT_EQ(expected.size(), actual.size()) << what;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        expectVec(expected[i], actual[i], 1e-4 * (1. + std::fabs(expected[i][0]) + std::fabs(expected[i][1])), what + " " + std::to_string(i));
    }
}

bool
anyDifferent(const std::vector<Vec3>& a,
             const std::vector<Vec3>& b)
{
    if (a.size() != b.size()) {
        return true;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        for (std::size_t c = 0; c < 3; ++c) {
            if (std::fabs(a[i][c] - b[i][c]) > 1e-3) {
                return true;
            }
        }
    }

    return false;
}

// planar must give what the 3D form gives with the pixel controls in the 3D controls' place,
// and something other than the 3D controls give.
template <typename Params, typename Apply>
void
expectPixelTwins(const Params& spatial,
                 const Params& asPixels,
                 const Apply& apply,
                 const std::string& what)
{
    Params planar = spatial;
    planar.planar = true;
    const std::vector<Vec3> inSpace = twinResult([&](GeoDetailBuilder& b, std::string* e) { return apply(b, spatial, e); });
    const std::vector<Vec3> inPlane = twinResult([&](GeoDetailBuilder& b, std::string* e) { return apply(b, planar, e); });
    const std::vector<Vec3> reference = twinResult([&](GeoDetailBuilder& b, std::string* e) { return apply(b, asPixels, e); });

    expectSameVectors(reference, inPlane, what + " 2D");
    EXPECT_TRUE(anyDifferent(inSpace, inPlane)) << what << ": the pixel controls change nothing";
}
} // namespace

TEST_F(ParticleForcesTest, PixelTwinsUsedIn2DOnly)
{
    {
        ParticleWindParams spatial;
        spatial.wind = { 1., 0., 0. };
        spatial.pixelWind = { 100., -20., 0. };
        ParticleWindParams asPixels = spatial;
        asPixels.wind = spatial.pixelWind;
        expectPixelTwins(spatial, asPixels, [](GeoDetailBuilder& b, const ParticleWindParams& p, std::string* e) { return ParticleWind::apply(b, ParticleForceCommonParams(), p, NULL, e); }, "ParticleWind");
    }
    {
        ParticleSpeedLimitParams spatial;
        spatial.maximumSpeed = 10.;
        spatial.pixelMaximumSpeed = 100.;
        spatial.minimumSpeed = 0.;
        spatial.pixelMinimumSpeed = 2.;
        ParticleSpeedLimitParams asPixels = spatial;
        asPixels.maximumSpeed = spatial.pixelMaximumSpeed;
        asPixels.minimumSpeed = spatial.pixelMinimumSpeed;
        expectPixelTwins(spatial, asPixels, [](GeoDetailBuilder& b, const ParticleSpeedLimitParams& p, std::string* e) { return ParticleSpeedLimit::apply(b, ParticleForceCommonParams(), p, NULL, e); }, "ParticleSpeedLimit");
    }
    for (ParticleCurlNoiseModeEnum mode : { eParticleCurlNoiseModeForce, eParticleCurlNoiseModeVelocity }) {
        ParticleCurlNoiseParams spatial;
        spatial.mode = mode;
        spatial.amplitude = 1.;
        spatial.frequency = { 1., 1., 1. };
        spatial.pixelAmplitude = 30.;
        spatial.pixelFrequency = { 0.3, 0.4, 0.5 };
        spatial.time = 0.25;
        ParticleCurlNoiseParams asPixels = spatial;
        asPixels.amplitude = spatial.pixelAmplitude;
        asPixels.frequency = spatial.pixelFrequency;
        expectPixelTwins(spatial, asPixels, [](GeoDetailBuilder& b, const ParticleCurlNoiseParams& p, std::string* e) { return ParticleCurlNoise::apply(b, ParticleForceCommonParams(), p, NULL, e); }, mode == eParticleCurlNoiseModeForce ? "ParticleCurlNoise force" : "ParticleCurlNoise velocity");
    }
    {
        ParticleAxisForceParams spatial;
        spatial.axis = { 0., 1., 0. };
        spatial.pixelAxis = { 0., 0., 1. };
        spatial.radius = 1.;
        spatial.pixelRadius = 3.;
        spatial.falloff = 0.;
        spatial.pixelFalloff = 2.;
        spatial.orbitSpeed = 1.;
        spatial.pixelOrbitSpeed = 7.;
        spatial.suctionSpeed = 0.;
        spatial.pixelSuctionSpeed = 2.;
        spatial.liftSpeed = 0.;
        spatial.pixelLiftSpeed = 3.;
        spatial.pixelCenter = { 0.2, -0.1, 0. };
        ParticleAxisForceParams asPixels = spatial;
        asPixels.axis = spatial.pixelAxis;
        asPixels.radius = spatial.pixelRadius;
        asPixels.falloff = spatial.pixelFalloff;
        asPixels.orbitSpeed = spatial.pixelOrbitSpeed;
        asPixels.suctionSpeed = spatial.pixelSuctionSpeed;
        asPixels.liftSpeed = spatial.pixelLiftSpeed;
        asPixels.center = spatial.pixelCenter;
        expectPixelTwins(spatial, asPixels, [](GeoDetailBuilder& b, const ParticleAxisForceParams& p, std::string* e) { return ParticleAxisForce::apply(b, ParticleForceCommonParams(), p, NULL, e); }, "ParticleAxisForce");
    }

    struct Twin {
        const char* pluginID;
        const char* name;
        const char* label;
        int dimension;
        double value;
    };
    const Twin twins[] = {
        { PLUGINID_NATRON_PARTICLEFORCE, kParticleForceParamPixelGravity, "Pixel Gravity", 1, -200. },
        { PLUGINID_NATRON_PARTICLEWIND, kParticleWindParamPixelWind, "Pixel Wind", 0, 100. },
        { PLUGINID_NATRON_PARTICLESPEEDLIMIT, kParticleSpeedLimitParamPixelMaximumSpeed, "Pixel Maximum Speed", 0, 1000. },
        { PLUGINID_NATRON_PARTICLECURLNOISE, kParticleCurlNoiseParamPixelAmplitude, "Pixel Amplitude", 0, 10000. },
        { PLUGINID_NATRON_PARTICLECURLNOISE, kParticleCurlNoiseParamPixelFrequency, "Pixel Frequency", 2, 0.01 },
        { PLUGINID_NATRON_PARTICLEAXISFORCE, kParticleAxisForceParamPixelAxis, "Pixel Axis", 2, 1. },
        { PLUGINID_NATRON_PARTICLEAXISFORCE, kParticleAxisForceParamPixelRadius, "Pixel Radius", 0, 100. },
        { PLUGINID_NATRON_PARTICLEAXISFORCE, kParticleAxisForceParamPixelCenter, "Pixel Center", 1, 0. },
        { PLUGINID_NATRON_PARTICLEAXISFORCE, kParticleAxisForceParamPixelFalloff, "Pixel Falloff", 0, 100. },
        { PLUGINID_NATRON_PARTICLEAXISFORCE, kParticleAxisForceParamPixelOrbitSpeed, "Pixel Orbit Speed", 0, 100. },
        { PLUGINID_NATRON_PARTICLEAXISFORCE, kParticleAxisForceParamPixelSuctionSpeed, "Pixel Suction Speed", 0, 0. },
        { PLUGINID_NATRON_PARTICLEAXISFORCE, kParticleAxisForceParamPixelLiftSpeed, "Pixel Lift Speed", 0, 0. },
        { PLUGINID_NATRON_PARTICLESPEEDLIMIT, kParticleSpeedLimitParamPixelMinimumSpeed, "Pixel Minimum Speed", 0, 0. },
    };
    for (const Twin& twin : twins) {
        NodePtr node = add(twin.pluginID);
        ASSERT_TRUE(node != NULL) << twin.pluginID;
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(twin.name));
        ASSERT_TRUE(knob != NULL) << twin.pluginID << " " << twin.name;
        EXPECT_EQ(twin.label, knob->getLabel());
        EXPECT_DOUBLE_EQ(twin.value, knob->getValue(twin.dimension)) << twin.name;
    }
}

TEST_F(ParticleForcesTest, SpeedLimitDoesNotClampDefault2DMotion)
{
    // The fastest the default fountain goes: the speed it is born at.
    const ParticleEmitParams birth;
    const double speed = std::fabs(birth.pixelInitialVelocity[1]);
    ASSERT_GT(speed, 10.);
    ParticleSpeedLimitParams p;
    p.planar = true;
    ASSERT_GT(p.pixelMaximumSpeed, speed);

    GeoDetailBuilder b;
    cloud(b, { { 0., 0., 0. }, { 10., 0., 0. } }, { { 0., speed, 0. }, { speed * 0.6, -speed * 0.8, 0. } });
    std::string error;
    ASSERT_TRUE(ParticleSpeedLimit::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
    const std::vector<Vec3> v = vectors(b.detail(), kGeoParticleAttrVelocity);
    ASSERT_EQ(2u, v.size());
    expectVec({ 0., speed, 0. }, v[0], 1e-3, "straight up");
    expectVec({ speed * 0.6, -speed * 0.8, 0. }, v[1], 1e-3, "slanted");

    // The 3D limit would have clamped them.
    p.planar = false;
    GeoDetailBuilder spatial;
    cloud(spatial, { { 0., 0., 0. } }, { { 0., speed, 0. } });
    ASSERT_TRUE(ParticleSpeedLimit::apply(spatial, ParticleForceCommonParams(), p, NULL, &error)) << error;
    expectVec({ 0., p.maximumSpeed, 0. }, vectors(spatial.detail(), kGeoParticleAttrVelocity)[0], 1e-3, "3D");
}

TEST_F(ParticleForcesTest, AGroupThatSelectsNothingLeavesTheSolverAlone)
{
    NodePtr point = onePoint();
    ASSERT_TRUE(point != NULL);
    const std::vector<Vec3> start = pullPositions(point, kStartFrame);
    ASSERT_EQ(1u, start.size());

    NodePtr force;
    NodePtr sim = particleLoop(point, PLUGINID_NATRON_PARTICLEFORCE, &force);
    ASSERT_TRUE(sim != NULL);
    setString(force, kParticleForceParamGroup, "nobody");

    const std::vector<Vec3> p = pullPositions(sim, 6.);
    ASSERT_EQ(1u, p.size());
    expectVec(start[0], p[0], 1e-6, "unselected");
}

TEST_F(ParticleForcesTest, CurlNoiseIsDivergenceFree)
{
    // A step this small keeps the finite-difference error down to float rounding.
    const double h = 0.01;
    const std::vector<Vec3> centers = scattered(24, 0.9);
    std::vector<Vec3> stencil;
    for (const Vec3& c : centers) {
        for (std::size_t axis = 0; axis < 3; ++axis) {
            for (double sign : { 1., -1. }) {
                Vec3 p = c;
                p[axis] += sign * h;
                stencil.push_back(p);
            }
        }
    }
    ParticleCurlNoiseParams params;
    params.octaves = 2;
    params.time = 0.37;
    const std::vector<Vec3> field = curlField(stencil, params);
    ASSERT_EQ(stencil.size(), field.size());

    double total = 0.;
    for (std::size_t i = 0; i < centers.size(); ++i) {
        double divergence = 0.;
        double magnitude = 0.;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const Vec3& plus = field[6 * i + 2 * axis];
            const Vec3& minus = field[6 * i + 2 * axis + 1];
            const double d = (plus[axis] - minus[axis]) / (2. * h);
            divergence += d;
            magnitude += std::fabs(d);
        }
        total += magnitude;
        EXPECT_LE(std::fabs(divergence), 0.01 * magnitude + 0.02) << "center " << i << ", |partials| " << magnitude;
    }
    // A field without variation would pass trivially.
    EXPECT_GT(total / (double)centers.size(), 0.5);
}

TEST_F(ParticleForcesTest, CurlNoiseAnimatesContinuouslyInTime)
{
    const std::vector<Vec3> at = scattered(32, 2.);
    ParticleCurlNoiseParams params;
    params.time = 1.;
    const std::vector<Vec3> now = curlField(at, params);
    params.time = 1. + 1e-4;
    const std::vector<Vec3> soon = curlField(at, params);
    params.time = 1.5;
    const std::vector<Vec3> later = curlField(at, params);
    ASSERT_EQ(at.size(), now.size());

    double size = 0.;
    double step = 0.;
    double change = 0.;
    for (std::size_t i = 0; i < at.size(); ++i) {
        size += length(now[i]);
        step += distance(now[i], soon[i]);
        change += distance(now[i], later[i]);
    }
    EXPECT_GT(size, 0.);
    EXPECT_LT(step, 0.01 * size);
    EXPECT_GT(change, 0.1 * size);
}

TEST_F(ParticleForcesTest, CurlNoiseScalesTheFieldIntoForceOrBlendsTheVelocity)
{
    const std::vector<Vec3> at = { { 0.1, 0.2, 0.3 }, { -0.4, 0.5, 0.25 } };
    const std::vector<Vec3> v0 = { { 1., 0., 0. }, { 0., -2., 1. } };
    ParticleCurlNoiseParams params;
    params.time = 0.5;
    const std::vector<Vec3> field = curlField(at, params);
    ASSERT_EQ(2u, field.size());
    std::string error;

    {
        GeoDetailBuilder b;
        cloud(b, at, v0, { 2., 1. });
        ParticleCurlNoiseParams p = params;
        p.amplitude = 3.;
        ASSERT_TRUE(ParticleCurlNoise::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
        const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
        for (std::size_t i = 0; i < 2; ++i) {
            expectVec({ 3. * field[i][0], 3. * field[i][1], 3. * field[i][2] }, force[i], 1e-5, "force " + std::to_string(i));
        }
        // The sampled field does not stay on the particles.
        EXPECT_EQ((GeoIndex)2, b.detail().pointCount());
        EXPECT_TRUE(b.detail().findAttribute(eGeoAttribClassPoint, "__particleCurlNoiseField") == NULL);
    }
    {
        GeoDetailBuilder b;
        cloud(b, at, v0);
        ParticleCurlNoiseParams p = params;
        p.mode = eParticleCurlNoiseModeVelocity;
        p.amplitude = 2.;
        p.blend = 0.25;
        ASSERT_TRUE(ParticleCurlNoise::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
        const std::vector<Vec3> v = vectors(b.detail(), kGeoParticleAttrVelocity);
        for (std::size_t i = 0; i < 2; ++i) {
            Vec3 expected;
            for (std::size_t c = 0; c < 3; ++c) {
                expected[c] = v0[i][c] + (2. * field[i][c] - v0[i][c]) * 0.25;
            }
            expectVec(expected, v[i], 1e-5, "velocity " + std::to_string(i));
        }
    }
}

// A particle from start under ParticleCurlNoise in velocity mode, sampling the field at each of times
// (seconds) and integrating each substep over dt, as a solver body does.
static Vec3
replayCurlNoise(const Vec3& start,
                const ParticleCurlNoiseParams& params,
                const std::vector<double>& times,
                float dt)
{
    GeoDetailBuilder b;
    cloud(b, { start }, { { 0., 0., 0. } });
    std::string error;

    for (double t : times) {
        ParticleCurlNoiseParams p = params;
        p.time = t;
        EXPECT_TRUE(ParticleCurlNoise::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
        GeoParticles::step(b, eGeoParticleIntegratorSymplecticEuler, dt);
    }

    return positions(b.detail())[0];
}

TEST_F(ParticleForcesTest, CurlNoiseInASolverSamplesTheFieldAtEachSubstepsTime)
{
    NodePtr point = onePoint();
    ASSERT_TRUE(point != NULL);
    const std::vector<Vec3> start = pullPositions(point, kStartFrame);
    ASSERT_EQ(1u, start.size());

    // v is set to the field every substep, so the path depends only on where and when the field
    // is read; a fast animation makes half a frame matter.
    ParticleCurlNoiseParams params;
    params.mode = eParticleCurlNoiseModeVelocity;
    params.amplitude = 4.;
    params.blend = 1.;
    params.animationSpeed = 30.;

    NodePtr curl;
    NodePtr sim = particleLoop(point, PLUGINID_NATRON_PARTICLECURLNOISE, &curl);
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 2);
    setChoice(curl, kParticleCurlNoiseParamMode, (int)eParticleCurlNoiseModeVelocity);
    setDouble(curl, kParticleCurlNoiseParamAmplitude, params.amplitude);
    setDouble(curl, kParticleCurlNoiseParamBlend, params.blend);
    setDouble(curl, kParticleCurlNoiseParamAnimationSpeed, params.animationSpeed);

    const std::vector<Vec3> p = pullPositions(sim, kStartFrame + 2.);
    ASSERT_EQ(1u, p.size());
    ASSERT_GT(fps(), 0.);
    const float dt = (float)(0.5 / fps());
    // Frames 2 and 3, two substeps each, end at frame - 1 + (k + 1) / 2.
    const std::vector<double> substepTimes = { 1.5 / fps(), 2. / fps(), 2.5 / fps(), 3. / fps() };
    const std::vector<double> frameTimes = { 2. / fps(), 2. / fps(), 3. / fps(), 3. / fps() };
    const Vec3 fractional = replayCurlNoise(start[0], params, substepTimes, dt);
    const Vec3 whole = replayCurlNoise(start[0], params, frameTimes, dt);

    // Sampling at whole frames would land somewhere else.
    const double apart = distance(fractional, whole);
    ASSERT_GT(apart, 1e-3);
    EXPECT_GT(distance(start[0], p[0]), 1e-3);
    expectVec(fractional, p[0], 1e-5, "substep times");
    EXPECT_GT(distance(whole, p[0]), 0.5 * apart);
}

TEST_F(ParticleForcesTest, AttractToAGoalIsADampedSpring)
{
    GeoDetailBuilder b;
    cloud(b, { { 1., 2., 3. }, { -1., 0., 0.5 } }, { { 0.5, 0., -1. }, { 0., 0., 0. } });
    ParticleAttractParams p;
    p.goal = { 0., 1., 0. };
    p.strength = 3.;
    p.damping = 2.;
    std::string error;

    ASSERT_TRUE(ParticleAttract::apply(b, ParticleForceCommonParams(), p, NULL, NULL, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    expectVec({ 3. * -1. - 2. * 0.5, 3. * -1., 3. * -3. + 2. }, force[0], 1e-5, "moving");
    expectVec({ 3., 3., -1.5 }, force[1], 1e-5, "at rest");
}

TEST_F(ParticleForcesTest, AttractConvergesOnTheTargetsWithTheSameId)
{
    const std::vector<Vec3> start = scattered(5, 3.);
    const std::vector<Vec3> goals = { { 0., 0., 0. }, { 1., 1., 1. }, { -2., 0., 1. }, { 0., 3., -1. }, { 2., -1., 0. } };
    // Target k carries id 4 - k, so particle i goes to goals[4 - i].
    const GeoDetail targets = targetPoints(goals, { 4, 3, 2, 1, 0 });
    GeoDetailBuilder b;
    cloud(b, start, std::vector<Vec3>(5, Vec3 { 0., 0., 0. }));
    ParticleAttractParams p;
    p.mode = eParticleAttractModeTargets;
    p.match = eParticleAttractMatchId;
    std::string error;

    // Strength 4 and damping 4 settle a mass of 1 critically, about one unit of time per e-fold.
    for (int n = 0; n < 1000; ++n) {
        ASSERT_TRUE(ParticleAttract::apply(b, ParticleForceCommonParams(), p, &targets, NULL, &error)) << error;
        GeoParticles::step(b, eGeoParticleIntegratorSymplecticEuler, 0.01f);
    }
    const std::vector<Vec3> at = positions(b.detail());
    ASSERT_EQ(5u, at.size());
    for (std::size_t i = 0; i < 5; ++i) {
        EXPECT_LT(distance(goals[4 - i], at[i]), 1e-3) << "particle " << i;
    }
}

TEST_F(ParticleForcesTest, AttractConvergesOnTheNearestTargets)
{
    const std::vector<Vec3> goals = { { 0., 0., 0. }, { 4., 0., 0. }, { 0., 4., 0. }, { 0., 0., 4. } };
    const std::vector<Vec3> start = { { 0.5, 0.3, -0.2 }, { 4.2, -0.6, 0.1 }, { -0.4, 3.5, 0.3 }, { 0.2, 0.1, 4.6 } };
    const GeoDetail targets = targetPoints(goals);
    GeoDetailBuilder b;
    // Listed in another order, so a match by point number would be wrong.
    cloud(b, { start[3], start[1], start[0], start[2] }, std::vector<Vec3>(4, Vec3 { 0., 0., 0. }));
    ParticleAttractParams p;
    p.mode = eParticleAttractModeTargets;
    p.match = eParticleAttractMatchNearest;
    std::string error;

    for (int n = 0; n < 1000; ++n) {
        ASSERT_TRUE(ParticleAttract::apply(b, ParticleForceCommonParams(), p, &targets, NULL, &error)) << error;
        GeoParticles::step(b, eGeoParticleIntegratorSymplecticEuler, 0.01f);
    }
    const std::vector<Vec3> at = positions(b.detail());
    ASSERT_EQ(4u, at.size());
    EXPECT_LT(distance(goals[3], at[0]), 1e-3);
    EXPECT_LT(distance(goals[1], at[1]), 1e-3);
    EXPECT_LT(distance(goals[0], at[2]), 1e-3);
    EXPECT_LT(distance(goals[2], at[3]), 1e-3);
}

TEST_F(ParticleForcesTest, AttractWithoutTargetPointsDoesNothingAndSaysSo)
{
    GeoDetailBuilder b;
    cloud(b, kFourAtRest, kFourVelocities);
    ParticleAttractParams p;
    p.mode = eParticleAttractModeTargets;
    const GeoDetail empty = targetPoints(std::vector<Vec3>());
    std::string error;

    for (const GeoDetail* targets : { (const GeoDetail*)NULL, &empty }) {
        ParticleForceResult result;
        ASSERT_TRUE(ParticleAttract::apply(b, ParticleForceCommonParams(), p, targets, &result, &error)) << error;
        EXPECT_FALSE(result.info.empty());
        EXPECT_EQ(0, result.massless);
    }
    const std::vector<Vec3> v = vectors(b.detail(), kGeoParticleAttrVelocity);
    for (std::size_t i = 0; i < 4; ++i) {
        expectVec(kFourVelocities[i], v[i], 0., "point " + std::to_string(i));
    }
    EXPECT_TRUE(b.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrForce) == NULL);
}

TEST_F(ParticleForcesTest, AttractLeavesParticlesWithoutAMatchingIdAlone)
{
    GeoDetailBuilder b;
    cloud(b, { { 1., 0., 0. }, { 2., 0., 0. } }, { { 0., 0., 0. }, { 0., 0., 0. } });
    const GeoDetail targets = targetPoints({ { 0., 5., 0. } }, { 1 });
    ParticleAttractParams p;
    p.mode = eParticleAttractModeTargets;
    p.strength = 1.;
    std::string error;

    ASSERT_TRUE(ParticleAttract::apply(b, ParticleForceCommonParams(), p, &targets, NULL, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    expectVec({ 0., 0., 0. }, force[0], 0., "id 0");
    expectVec({ -2., 5., 0. }, force[1], 1e-6, "id 1");
}

TEST_F(ParticleForcesTest, AxisForcePullsTowardTheSwirlingAir)
{
    GeoDetailBuilder b;
    // Distances 1, 1.5 and 3 from the axis, and one point on it.
    cloud(b, { { 2., 0., 5. }, { 1., 1.5, -2. }, { 1., -3., 0. }, { 1., 0., 7. } },
          { { 0., 0., 0. }, { 0., 0., 0. }, { 1., 1., 1. }, { 0., 0., 0. } });
    ParticleAxisForceParams p;
    p.center = { 1., 0., 0. };
    p.axis = { 0., 0., 2. };
    p.radius = 1.;
    p.falloff = 1.;
    p.orbitSpeed = 2.;
    p.suctionSpeed = 0.5;
    p.liftSpeed = 3.;
    p.airResistance = 4.;
    std::string error;

    ASSERT_TRUE(ParticleAxisForce::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    ASSERT_EQ(4u, force.size());
    // Outward +x: around the z axis is +y.
    expectVec({ 4. * -0.5, 4. * 2., 4. * 3. }, force[0], 1e-5, "inside the radius");
    // Outward +y, around -x; halfway through the falloff the smoothstep is 0.5.
    expectVec({ 4. * 0.5 * -2., 4. * 0.5 * -0.5, 4. * 0.5 * 3. }, force[1], 1e-5, "in the falloff");
    // Beyond the falloff the node does nothing, even to a moving particle.
    expectVec({ 0., 0., 0. }, force[2], 0., "outside");
    // On the axis only the lift is defined.
    expectVec({ 0., 0., 12. }, force[3], 1e-5, "on the axis");
}

TEST_F(ParticleForcesTest, AxisForceLeavesParticlesBeyondTheFalloffAlone)
{
    GeoDetailBuilder b;
    // Just beyond radius + falloff, and far away, both moving.
    cloud(b, { { 2.001, 0., 0. }, { 0., 5., 50. } }, { { 3., -2., 1. }, { 0., -9., 0. } });
    ParticleAxisForceParams p;
    p.radius = 1.;
    p.falloff = 1.;
    p.orbitSpeed = 2.;
    p.suctionSpeed = 1.;
    p.liftSpeed = 3.;
    p.airResistance = 5.;
    std::string error;

    ASSERT_TRUE(ParticleAxisForce::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
    const std::vector<Vec3> force = vectors(b.detail(), kGeoParticleAttrForce);
    ASSERT_EQ(2u, force.size());
    expectVec({ 0., 0., 0. }, force[0], 0., "just beyond");
    expectVec({ 0., 0., 0. }, force[1], 0., "far away");

    // A hard edge leaves the particle just past Radius alone too.
    p.falloff = 0.;
    GeoDetailBuilder hard;
    cloud(hard, { { 1.001, 0., 0. } }, { { 3., -2., 1. } });
    ASSERT_TRUE(ParticleAxisForce::apply(hard, ParticleForceCommonParams(), p, NULL, &error)) << error;
    expectVec({ 0., 0., 0. }, vectors(hard.detail(), kGeoParticleAttrForce)[0], 0., "hard edge");
}

TEST_F(ParticleForcesTest, AxisForceWithAZeroAxisIsAnError)
{
    GeoDetailBuilder b;
    cloud(b, kFourAtRest, kFourVelocities);
    ParticleAxisForceParams p;
    p.axis = { 0., 0., 0. };
    std::string error;

    EXPECT_FALSE(ParticleAxisForce::apply(b, ParticleForceCommonParams(), p, NULL, &error));
    EXPECT_FALSE(error.empty());
}

TEST_F(ParticleForcesTest, AxisForceMovesParticlesInCirclesOfTheirRadius)
{
    const double speed = 1.;
    // Starting on the orbit at radius 1 and 1.5 about the y axis, both inside the full-strength radius.
    GeoDetailBuilder b;
    cloud(b, { { 1., 0., 0. }, { 0., 0.5, 1.5 } }, { { 0., 0., -speed }, { speed, 0., 0. } });
    ParticleAxisForceParams p;
    p.radius = 2.;
    p.falloff = 0.;
    p.orbitSpeed = speed;
    // Strong air keeps the particles on the air's circles; the substep is short against it.
    p.airResistance = 1000.;
    const float dt = 1.f / 2000.f;
    const double turn = 2. * std::acos(-1.) / speed;
    const int steps = (int)std::lround(turn / dt);
    std::string error;

    for (int n = 1; n <= steps; ++n) {
        ASSERT_TRUE(ParticleAxisForce::apply(b, ParticleForceCommonParams(), p, NULL, &error)) << error;
        GeoParticles::step(b, eGeoParticleIntegratorSymplecticEuler, dt);
        if ((n % 250 == 0) || (n == steps)) {
            const std::vector<Vec3> at = positions(b.detail());
            ASSERT_EQ(2u, at.size());
            EXPECT_NEAR(1., std::hypot(at[0][0], at[0][2]), 0.01) << "step " << n;
            EXPECT_NEAR(1.5, std::hypot(at[1][0], at[1][2]), 0.015) << "step " << n;
            EXPECT_NEAR(0., at[0][1], 1e-4) << "step " << n;
            EXPECT_NEAR(0.5, at[1][1], 1e-4) << "step " << n;
        }
    }
    // One full turn at radius 1 brings the first particle back to where it started.
    const std::vector<Vec3> at = positions(b.detail());
    EXPECT_LT(distance({ 1., 0., 0. }, at[0]), 0.06);
}
