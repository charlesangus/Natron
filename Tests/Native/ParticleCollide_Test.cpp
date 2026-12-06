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
#include <span>
#include <sstream>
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
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/Geo/GeoSdfCollide.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Loop/GeoSolverBegin.h"
#include "Engine/Nodes/Loop/GeoSolverEnd.h"
#include "Engine/Nodes/Particles/ParticleCollide.h"
#include "Engine/Nodes/Particles/ParticleLoopBegin.h"
#include "Engine/Nodes/Particles/ParticleLoopEnd.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kGravity = -9.8;
const double kFps = 24.;
const double kStartFrame = 1.;
const double kVoxel = 0.05;
const double kObliqueAngle = M_PI / 6.;
const std::array<double, 3> kObliqueStart = { 0., 0.6, 0. };
const std::array<double, 3> kObliqueVelocity = { 1., -3., 0. };

typedef std::array<double, 3> Vec;

// An axis-aligned box of six outward-facing quads.
GeoDetail
box(const Vec& lo,
    const Vec& hi)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(8);

    for (int i = 0; i < 8; ++i) {
        builder.setPointPosition(first + i, (i & 1) ? hi[0] : lo[0], (i & 2) ? hi[1] : lo[1], (i & 4) ? hi[2] : lo[2]);
    }
    const int faces[6][4] = { { 0, 4, 6, 2 }, { 1, 3, 7, 5 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 2, 3, 1 }, { 4, 5, 7, 6 } };
    for (const auto& face : faces) {
        const GeoOffset points[4] = { first + face[0], first + face[1], first + face[2], first + face[3] };
        builder.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(points, 4));
    }

    return builder.finish();
}

// The box turned by angle radians about the y axis.
GeoDetail
turned(const GeoDetail& source,
       double angle)
{
    GeoDetailBuilder builder(source);
    const double c = std::cos(angle);
    const double s = std::sin(angle);

    source.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        const Vec p = source.pointPosition(point);
        builder.setPointPosition(point, c * p[0] + s * p[2], p[1], -s * p[0] + c * p[2]);
    });

    return builder.finish();
}

// source turned by angle radians about the x axis, which takes the normal (0, 1, 0) to
// (0, cos, sin).
GeoDetail
tippedAboutX(const GeoDetail& source,
             double angle)
{
    GeoDetailBuilder builder(source);
    const double c = std::cos(angle);
    const double s = std::sin(angle);

    source.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        const Vec p = source.pointPosition(point);
        builder.setPointPosition(point, p[0], c * p[1] - s * p[2], s * p[1] + c * p[2]);
    });

    return builder.finish();
}

std::shared_ptr<const GeoSdfField>
fieldOf(const GeoDetail& collider)
{
    std::string info;
    std::string error;
    std::shared_ptr<const GeoSdfField> field = geoBuildSdfField(collider, kVoxel, &info, &error);

    EXPECT_TRUE(field != NULL) << info << error;

    return field;
}

// Live particles at positions, moving at velocities.
void
addParticles(GeoDetailBuilder& builder,
             const std::vector<Vec>& positions,
             const std::vector<Vec>& velocities)
{
    const GeoOffset first = builder.appendPoints((GeoIndex)positions.size());

    for (std::size_t i = 0; i < positions.size(); ++i) {
        builder.setPointPosition(first + (GeoOffset)i, positions[i][0], positions[i][1], positions[i][2]);
    }
    GeoParticles::prepare(builder);
    GeoAttribute* v = builder.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrVelocity);
    ASSERT_TRUE(v != NULL);
    for (std::size_t i = 0; i < velocities.size(); ++i) {
        const float value[3] = { (float)velocities[i][0], (float)velocities[i][1], (float)velocities[i][2] };
        v->setTuple<float>((std::size_t)(first + (GeoOffset)i), std::span<const float>(value, 3));
    }
}

void
setGravity(GeoDetailBuilder& builder)
{
    GeoAttribute* force = builder.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrForce);

    ASSERT_TRUE(force != NULL);
    const float value[3] = { 0.f, (float)kGravity, 0.f };
    builder.detail().pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        force->setTuple<float>((std::size_t)point, std::span<const float>(value, 3));
    });
}

Vec
pointVec(const GeoDetail& detail,
         const char* name,
         GeoOffset point)
{
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, name);
    std::array<float, 3> value = { 0.f, 0.f, 0.f };

    if (a) {
        a->getTuple<float>((std::size_t)point, std::span<float>(value));
    }

    return { value[0], value[1], value[2] };
}

int
pointInt(const GeoDetail& detail,
         const char* name,
         GeoOffset point)
{
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, name);

    return a ? (int)a->get<std::int32_t>((std::size_t)point) : 0;
}

// A static collider stepped as a solver at substeps per frame does: collide, then integrate.
GeoSdfCollideStep
staticStep(const std::shared_ptr<const GeoSdfField>& field,
           int substeps,
           int k)
{
    GeoSdfCollideStep step;

    step.seconds = 1. / (kFps * substeps);
    step.frames = 1. / substeps;
    step.startFrame = kStartFrame + k * step.frames;
    step.before.field = field;

    return step;
}

// Frame A's collider and frame B's, a frame later, for the first of substeps.
GeoSdfCollideStep
movingStep(const GeoDetail& a,
           const GeoDetail& b,
           int substeps)
{
    GeoSdfCollideStep step = staticStep(fieldOf(a), substeps, 0);

    step.after.field = fieldOf(b);
    if (step.before.field && step.after.field) {
        step.before.velocity = geoBuildSdfVelocity(a, *step.before.field, geoColliderPointVelocities(a, &b, 1. / kFps));
        step.after.velocity = geoBuildSdfVelocity(b, *step.after.field, geoColliderPointVelocities(b, &a, -1. / kFps));
    }
    step.weightEnd = 1. / substeps;

    return step;
}

// first moved on to substep k of substeps.
GeoSdfCollideStep
atSubstep(const GeoSdfCollideStep& first,
          int substeps,
          int k)
{
    GeoSdfCollideStep step = first;

    step.startFrame = kStartFrame + k * step.frames;
    step.weightStart = (double)k / substeps;
    step.weightEnd = (double)(k + 1) / substeps;

    return step;
}

bool
collideAndStep(GeoDetailBuilder& particles,
               const GeoSdfCollideParams& params,
               const GeoSdfCollideStep& step,
               GeoSdfCollideResult* result)
{
    std::string error;

    setGravity(particles);
    const bool ok = geoSdfCollide(particles, params, step, result, &error);
    EXPECT_TRUE(ok) << error;
    geoSdfCollideEndStep(particles);
    GeoParticles::step(particles, step.integrator, (float)step.seconds);

    return ok;
}

// collideAndStep() in 2D, without gravity.
bool
collideAndStepIn2D(GeoDetailBuilder& particles,
                   const GeoSdfCollideParams& params,
                   GeoSdfCollideStep step,
                   GeoSdfCollideResult* result)
{
    std::string error;

    step.planar = true;
    const bool ok = geoSdfCollide(particles, params, step, result, &error);
    EXPECT_TRUE(ok) << error;
    geoSdfCollideEndStep(particles);
    GeoParticles::step(particles, step.integrator, (float)step.seconds, true);

    return ok;
}

// One open quad across x and z in [-1, 1] at height y.
GeoDetail
openPlane(double y)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(4);
    const double corners[4][2] = { { -1., -1. }, { 1., -1. }, { 1., 1. }, { -1., 1. } };

    for (int i = 0; i < 4; ++i) {
        builder.setPointPosition(first + i, corners[i][0], y, corners[i][1]);
    }
    const GeoOffset points[4] = { first, first + 1, first + 2, first + 3 };
    builder.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(points, 4));

    return builder.finish();
}

void
setPointInt(GeoDetailBuilder& builder,
            const char* name,
            GeoOffset point,
            std::int32_t value)
{
    GeoAttribute* a = builder.attributeForWriting(eGeoAttribClassPoint, name);

    if (!a) {
        const GeoAttributeDesc desc { name, eGeoStorageInt32, 1, eGeoTypeInfoNone, false };
        a = &builder.addAttribute(eGeoAttribClassPoint, desc);
    }
    a->set<std::int32_t>((std::size_t)point, value);
}

// How far a particle starting along the ground plane at 2 units per second slides with
// friction 0.2 before it stops, at substeps per frame.
double
slideDistance(int substeps)
{
    GeoSdfCollideParams params;
    params.response = eGeoSdfCollideResponseSlide;
    params.friction = 0.2;
    params.groundPlane = true;
    GeoDetailBuilder particles;
    addParticles(particles, { { 0., 1e-4, 0. } }, { { 2., 0., 0. } });

    for (int k = 0; k < 36 * substeps; ++k) {
        if (!collideAndStep(particles, params, staticStep(std::shared_ptr<const GeoSdfField>(), substeps, k), nullptr)) {
            return -1.;
        }
    }
    EXPECT_NEAR(0., pointVec(particles.detail(), kGeoParticleAttrVelocity, 0)[0], 1e-6) << substeps << " substeps";
    EXPECT_NEAR(1e-4, particles.detail().pointPosition(0)[1], 1e-5) << substeps << " substeps";

    return particles.detail().pointPosition(0)[0];
}
} // namespace

class ParticleCollideTest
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

    // One cube point -> ParticleLoopBegin -> gravity -> ParticleCollide -> ParticleLoopEnd.
    NodePtr fallingOnto(NodePtr* collide)
    {
        NodePtr cube = add(PLUGINID_NATRON_GEOPRIMITIVE);
        if (!cube) {
            return NodePtr();
        }
        setChoice(cube, kGeoPrimitiveParamType, (int)eGeoShapeCube);
        NodePtr point = wrangle(cube, "if (@ptnum != 0) { int r = removepoint(0, @ptnum); }");
        NodePtr begin = add(PLUGINID_NATRON_PARTICLELOOPBEGIN);
        if (!point || !begin) {
            return NodePtr();
        }
        connectNodes(point, begin, 0, true);
        setChoice(begin, kGeoSolverBeginParamMethod, (int)eGeoSolverBeginPrevFrame);
        NodePtr forces = wrangle(begin, "v@force = {0, -9.8, 0};");
        *collide = add(PLUGINID_NATRON_PARTICLECOLLIDE);
        NodePtr end = add(PLUGINID_NATRON_PARTICLELOOPEND);
        if (!forces || !*collide || !end) {
            return NodePtr();
        }
        connectNodes(forces, *collide, 0, true);
        connectNodes(*collide, end, 0, true);
        setInt(end, kGeoSolverEndParamSubsteps, 4);

        return end;
    }

    // A particle moving at kObliqueVelocity in the z = 0 plane, without force, from
    // kObliqueStart -> ParticleLoopBegin -> ParticleCollide -> ParticleLoopEnd in 2D, colliding
    // with a slab whose top face is the plane y = 0 turned by kObliqueAngle about the x axis: it
    // meets z = 0 along y = 0, where its normal is (0, cos, sin).
    NodePtr obliqueStream(NodePtr* collide)
    {
        NodePtr cube = add(PLUGINID_NATRON_GEOPRIMITIVE);
        if (!cube) {
            return NodePtr();
        }
        setChoice(cube, kGeoPrimitiveParamType, (int)eGeoShapeCube);
        std::ostringstream source;
        source.precision(17);
        source << "if (@ptnum != 0) { int r = removepoint(0, @ptnum); } @P.x = " << kObliqueStart[0] << "; @P.y = " << kObliqueStart[1]
               << "; @P.z = 0.0; v@v = {" << kObliqueVelocity[0] << ", " << kObliqueVelocity[1] << ", 0.0};";
        NodePtr point = wrangle(cube, source.str());
        NodePtr begin = add(PLUGINID_NATRON_PARTICLELOOPBEGIN);
        if (!point || !begin) {
            return NodePtr();
        }
        connectNodes(point, begin, 0, true);
        setChoice(begin, kGeoSolverBeginParamMethod, (int)eGeoSolverBeginPrevFrame);
        *collide = add(PLUGINID_NATRON_PARTICLECOLLIDE);
        NodePtr end = add(PLUGINID_NATRON_PARTICLELOOPEND);
        if (!*collide || !end) {
            return NodePtr();
        }
        connectNodes(begin, *collide, 0, true);
        connectNodes(*collide, end, 0, true);
        setInt(end, kGeoSolverEndParamSubsteps, 4);
        setChoice(end, kParticleLoopEndParamSpace, (int)eGeoParticleSpace2D);

        // The unit cube made four units across and one deep below y = 0, then turned.
        NodePtr slab = add(PLUGINID_NATRON_GEOPRIMITIVE);
        if (!slab) {
            return NodePtr();
        }
        setChoice(slab, kGeoPrimitiveParamType, (int)eGeoShapeCube);
        std::ostringstream turn;
        turn.precision(17);
        turn << "float x = 4.0 * @P.x; float y = @P.y - 0.5; float z = 4.0 * @P.z; @P.x = x; @P.y = "
             << std::cos(kObliqueAngle) << " * y - " << std::sin(kObliqueAngle) << " * z; @P.z = "
             << std::sin(kObliqueAngle) << " * y + " << std::cos(kObliqueAngle) << " * z;";
        NodePtr turned = wrangle(slab, turn.str());
        if (!turned) {
            return NodePtr();
        }
        connectNodes(turned, *collide, 1, true);
        setDouble(*collide, kParticleCollideParamVoxelSize, kVoxel, 0);

        return end;
    }

    // Pulls the stream of obliqueStream() over half a second and checks it against a particle
    // that moves at kObliqueVelocity until it reaches y = 0, then at after from there.
    void expectObliqueStream(const NodePtr& sim,
                             const Vec& after)
    {
        const double fps = getApp()->getProjectFrameRate();
        ASSERT_GT(fps, 0.);
        const double hitTime = -kObliqueStart[1] / kObliqueVelocity[1];
        const Vec hitPos = { kObliqueStart[0] + kObliqueVelocity[0] * hitTime, 0., 0. };
        // GeoSdfCollide.cpp's surface offset.
        const double offset = 0.01 * kVoxel;
        bool hitSeen = false;

        for (int k = 1; k <= 12; ++k) {
            const double frame = kStartFrame + k;
            const double t = k / fps;
            const GeoDetailConstPtr result = pull(sim, frame);
            ASSERT_TRUE(result != NULL);
            ASSERT_EQ(1, (int)result->pointCount()) << "frame " << frame;
            result->pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
                const Vec p = result->pointPosition(point);
                const Vec v = pointVec(*result, kGeoParticleAttrVelocity, point);
                EXPECT_EQ(0., p[2]) << "frame " << frame;
                EXPECT_EQ(0., v[2]) << "frame " << frame;
                if (t < hitTime) {
                    EXPECT_NEAR(kObliqueStart[0] + kObliqueVelocity[0] * t, p[0], 1e-4) << "frame " << frame;
                    EXPECT_NEAR(kObliqueStart[1] + kObliqueVelocity[1] * t, p[1], 1e-4) << "frame " << frame;
                    EXPECT_NEAR(kObliqueVelocity[0], v[0], 1e-4) << "frame " << frame;
                    EXPECT_NEAR(kObliqueVelocity[1], v[1], 1e-4) << "frame " << frame;

                    return;
                }
                EXPECT_NEAR(after[0], v[0], 2e-3) << "frame " << frame;
                EXPECT_NEAR(after[1], v[1], 2e-3) << "frame " << frame;
                EXPECT_NEAR(hitPos[0] + after[0] * (t - hitTime), p[0], 2e-3) << "frame " << frame;
                EXPECT_NEAR(offset + after[1] * (t - hitTime), p[1], 2e-3) << "frame " << frame;
                if (pointInt(*result, kGeoParticleAttrHitNum, point) != 0) {
                    hitSeen = true;
                    const Vec hitN = pointVec(*result, kGeoParticleAttrHitN, point);
                    EXPECT_NEAR(0., hitN[0], 1e-3) << "frame " << frame;
                    EXPECT_NEAR(1., hitN[1], 1e-3) << "frame " << frame;
                    EXPECT_EQ(0., hitN[2]) << "frame " << frame;
                }
            });
        }
        EXPECT_TRUE(hitSeen);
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
                          int dimension)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value, ViewSpec::all(), dimension);
    }

    GeoDetailConstPtr pull(const NodePtr& node,
                           double time)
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
        GeoDetailConstPtr detail;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), true), &detail, &error))
            << error;

        return detail;
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(ParticleCollideTest, PluginIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_PARTICLECOLLIDE, 1, "ParticleCollide");
}

// Dropped from rest one unit above a floor, a particle bounces back to restitution squared of
// the height it fell from.
TEST_F(ParticleCollideTest, BouncesToTheHeightRestitutionGives)
{
    const std::shared_ptr<const GeoSdfField> floor = fieldOf(box({ -2., -1., -2. }, { 2., 0., 2. }));
    ASSERT_TRUE(floor != NULL);
    EXPECT_FALSE(geoSdfFieldIsUnsigned(*floor));
    EXPECT_NEAR(0., geoSdfFieldDistance(*floor, { 0., 0., 0. }), 0.1 * kVoxel);

    GeoSdfCollideParams params;
    params.restitution = 0.5;
    GeoDetailBuilder particles;
    addParticles(particles, { { 0.1, 1., 0.1 } }, { { 0., 0., 0. } });

    const int substeps = 10;
    int hits = 0;
    double peak = -1.;
    double lowest = 1.;
    for (int k = 0; (k < 40 * substeps) && (hits < 2); ++k) {
        GeoSdfCollideResult result;
        ASSERT_TRUE(collideAndStep(particles, params, staticStep(floor, substeps, k), &result));
        hits += (int)result.hits;
        const double y = particles.detail().pointPosition(0)[1];
        lowest = std::min(lowest, y);
        if (hits == 1) {
            peak = std::max(peak, y);
        }
    }
    EXPECT_EQ(2, hits);
    EXPECT_GE(lowest, -1e-4);
    EXPECT_NEAR(params.restitution * params.restitution, peak, 0.02);
}

// In one step a particle moves 80 times the thickness of a one-voxel wall, and still bounces
// off its near side.
TEST_F(ParticleCollideTest, FastParticleDoesNotTunnelThroughThinWall)
{
    const std::shared_ptr<const GeoSdfField> wall = fieldOf(box({ 0.01, -1., -1. }, { 0.01 + kVoxel, 1., 1. }));
    ASSERT_TRUE(wall != NULL);

    GeoSdfCollideParams params;
    params.restitution = 1.;
    GeoDetailBuilder particles;
    addParticles(particles, { { -0.5, 0., 0. } }, { { 96., 0., 0. } });
    GeoSdfCollideStep step = staticStep(wall, 1, 0);
    step.integrator = eGeoParticleIntegratorEuler;
    std::string error;
    GeoSdfCollideResult result;

    ASSERT_TRUE(geoSdfCollide(particles, params, step, &result, &error)) << error;
    geoSdfCollideEndStep(particles);
    GeoParticles::step(particles, step.integrator, (float)step.seconds);

    EXPECT_EQ(1, (int)result.hits);
    const Vec p = particles.detail().pointPosition(0);
    const Vec v = pointVec(particles.detail(), kGeoParticleAttrVelocity, 0);
    EXPECT_LT(p[0], 0.01);
    EXPECT_NEAR(-96., v[0], 1e-3);
    const Vec hitPos = pointVec(particles.detail(), kGeoParticleAttrHitPos, 0);
    EXPECT_NEAR(0.01, hitPos[0], 0.5 * kVoxel);
}

// Kill sets dead on the hit and the solver's step removes the particle; the one that misses lives.
TEST_F(ParticleCollideTest, KillRemovesTheParticle)
{
    const std::shared_ptr<const GeoSdfField> floor = fieldOf(box({ -1., -1., -1. }, { 1., 0., 1. }));
    ASSERT_TRUE(floor != NULL);

    GeoSdfCollideParams params;
    params.response = eGeoSdfCollideResponseKill;
    GeoDetailBuilder particles;
    addParticles(particles, { { 0., 0.01, 0. }, { 5., 0.01, 0. } }, { { 0., -10., 0. }, { 0., -10., 0. } });
    GeoSdfCollideResult result;

    ASSERT_TRUE(collideAndStep(particles, params, staticStep(floor, 1, 0), &result));
    EXPECT_EQ(1, (int)result.hits);
    EXPECT_EQ(1, (int)result.killed);
    ASSERT_EQ(1, (int)particles.detail().pointCount());
    particles.detail().pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        EXPECT_NEAR(5., particles.detail().pointPosition(point)[0], 1e-5);
    });
}

// hitnum, hittime, hitpos, hitN and hitv hold the hit on the substep it happens and are zero
// on the substeps before and after it.
TEST_F(ParticleCollideTest, HitAttributesOnlyOnTheHitSubstep)
{
    const std::shared_ptr<const GeoSdfField> floor = fieldOf(box({ -1., -1., -1. }, { 1., 0., 1. }));
    ASSERT_TRUE(floor != NULL);

    GeoSdfCollideParams params;
    params.restitution = 1.;
    GeoDetailBuilder particles;
    addParticles(particles, { { 0.2, 0.3, -0.1 } }, { { 0., 0., 0. } });

    const int substeps = 4;
    int hitSubstep = -1;
    std::vector<int> hitnums;
    for (int k = 0; k < 12 * substeps; ++k) {
        GeoSdfCollideResult result;
        const GeoSdfCollideStep step = staticStep(floor, substeps, k);
        ASSERT_TRUE(collideAndStep(particles, params, step, &result));
        const GeoDetail& d = particles.detail();
        hitnums.push_back(pointInt(d, kGeoParticleAttrHitNum, 0));
        if (hitnums.back() != 0) {
            if (hitSubstep < 0) {
                hitSubstep = k;
            }
            const float hittime = d.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrHitTime)->get<float>(0);
            EXPECT_GE(hittime, step.startFrame - 1e-4);
            EXPECT_LE(hittime, step.startFrame + step.frames + 1e-4);
            const Vec hitPos = pointVec(d, kGeoParticleAttrHitPos, 0);
            EXPECT_NEAR(0., hitPos[1], 0.1 * kVoxel);
            EXPECT_NEAR(0.2, hitPos[0], 1e-4);
            const Vec hitN = pointVec(d, kGeoParticleAttrHitN, 0);
            EXPECT_NEAR(1., hitN[1], 1e-3);
            const Vec hitV = pointVec(d, kGeoParticleAttrHitV, 0);
            EXPECT_EQ(0., hitV[0]);
            EXPECT_EQ(0., hitV[1]);
            EXPECT_EQ(0., hitV[2]);
        } else {
            EXPECT_EQ(0., pointVec(d, kGeoParticleAttrHitPos, 0)[1]) << "substep " << k;
            EXPECT_EQ(0., pointVec(d, kGeoParticleAttrHitN, 0)[1]) << "substep " << k;
            EXPECT_EQ(0.f, d.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrHitTime)->get<float>(0)) << "substep " << k;
        }
    }
    ASSERT_GT(hitSubstep, 0);
    ASSERT_LT(hitSubstep + 1, (int)hitnums.size());
    EXPECT_EQ(0, hitnums[hitSubstep - 1]);
    EXPECT_EQ(1, hitnums[hitSubstep]);
    EXPECT_EQ(0, hitnums[hitSubstep + 1]);
}

// A floor rising at one unit per second carries the particles resting on it up with it.
TEST_F(ParticleCollideTest, MovingPlanePushesRestingParticles)
{
    const double speed = 1.;
    const GeoDetail a = box({ -2., -1., -2. }, { 2., 0., 2. });
    const GeoDetail b = box({ -2., -1. + speed / kFps, -2. }, { 2., speed / kFps, 2. });

    GeoSdfCollideParams params;
    params.response = eGeoSdfCollideResponseSlide;
    GeoDetailBuilder particles;
    addParticles(particles, { { 0., 0.001, 0. }, { 0.7, 0.001, -0.4 } }, { { 0., -0.5, 0. }, { 0., -0.5, 0. } });

    const int substeps = 8;
    const GeoSdfCollideStep first = movingStep(a, b, substeps);
    ASSERT_TRUE(first.before.velocity != NULL);
    for (int k = 0; k < substeps; ++k) {
        ASSERT_TRUE(collideAndStep(particles, params, atSubstep(first, substeps, k), nullptr));
    }
    const GeoDetail& d = particles.detail();
    d.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        EXPECT_NEAR(speed / kFps, d.pointPosition(point)[1], 0.1 * kVoxel) << "point " << point;
        EXPECT_NEAR(speed, pointVec(d, kGeoParticleAttrVelocity, point)[1], 0.1 * speed) << "point " << point;
    });
}

// A box turning about y gives a particle landing on its top the surface's velocity there, with
// friction high enough to stop all slip. The collider is known only at whole frames and its points move in straight lines
// between them, so a point at radius r turned by theta over a frame moves along the chord:
// (R - I) p per frame, (r (cos theta - 1), 0, -r sin theta) for p = (r, 0, 0). That has a
// centripetal part of r (1 - cos theta) per frame against the radius beside the tangential one.
// The frame-end field holds the chord velocity at the frame-end positions, (I - R^-1) p, whose
// radial part has the opposite sign, so blending the two by weight w gives
// r (cos theta - 1) (1 - 2 w) per frame along x. The velocity is rasterised from the surface into
// voxels, each the mean of the samples inside it, which can sit up to half a voxel from its centre;
// across the top the velocity changes by about omega per unit, so the tolerance is
// omega * voxel / 2.
TEST_F(ParticleCollideTest, RotatingBoxFlingsParticlesTangentially)
{
    const double omega = M_PI;
    const GeoDetail a = box({ -1., -1., -1. }, { 1., 0., 1. });
    const GeoDetail b = turned(a, omega / kFps);

    GeoSdfCollideParams params;
    params.response = eGeoSdfCollideResponseSlide;
    params.friction = 100.;
    GeoDetailBuilder particles;
    const double radius = 0.5;
    addParticles(particles, { { radius, 0.001, 0. } }, { { 0., -1., 0. } });
    GeoSdfCollideResult result;

    ASSERT_TRUE(collideAndStep(particles, params, movingStep(a, b, 8), &result));
    EXPECT_EQ(1, (int)result.hits);
    const GeoDetail& d = particles.detail();
    // On the first substep the weight of the frame-end field is the hit time's fraction of the frame.
    const double w = d.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrHitTime)->get<float>(0) - kStartFrame;
    EXPECT_GE(w, 0.);
    EXPECT_LE(w, 1. / 8. + 1e-4);
    const double theta = omega / kFps;
    // Turning by +angle about y takes x towards -z.
    const double tangential = -kFps * radius * std::sin(theta);
    const double radial = kFps * radius * (std::cos(theta) - 1.) * (1. - 2. * w);
    const double tolerance = 0.5 * omega * kVoxel;
    const Vec v = pointVec(d, kGeoParticleAttrVelocity, 0);
    EXPECT_NEAR(tangential, v[2], tolerance);
    EXPECT_NEAR(radial, v[0], tolerance);
    const Vec hitV = pointVec(d, kGeoParticleAttrHitV, 0);
    EXPECT_NEAR(tangential, hitV[2], tolerance);
    EXPECT_NEAR(radial, hitV[0], tolerance);
}

// An open plane half a voxel off the voxel grid still stops particles from both sides: its shell
// is a voxel thick each way, so they come to rest about a voxel from the plane on their own side.
TEST_F(ParticleCollideTest, OpenPlaneOffTheGridStopsParticlesFromBothSides)
{
    const double plane = 0.5 * kVoxel;
    const std::shared_ptr<const GeoSdfField> field = fieldOf(openPlane(plane));
    ASSERT_TRUE(field != NULL);
    EXPECT_TRUE(geoSdfFieldIsUnsigned(*field));

    GeoSdfCollideParams params;
    params.response = eGeoSdfCollideResponseSlide;
    GeoDetailBuilder particles;
    addParticles(particles, { { 0.1, 0.5, 0.1 }, { 0.3, -0.5, -0.2 } }, { { 0., 0., 0. }, { 0., 8., 0. } });

    const int substeps = 4;
    int hits = 0;
    double lowestAbove = 1.;
    double highestBelow = -1.;
    for (int k = 0; k < 24 * substeps; ++k) {
        GeoSdfCollideResult result;
        ASSERT_TRUE(collideAndStep(particles, params, staticStep(field, substeps, k), &result));
        hits += (int)result.hits;
        lowestAbove = std::min(lowestAbove, particles.detail().pointPosition(0)[1]);
        highestBelow = std::max(highestBelow, particles.detail().pointPosition(1)[1]);
    }
    EXPECT_GE(hits, 2);
    EXPECT_GT(lowestAbove, plane);
    EXPECT_LT(highestBelow, plane);
    EXPECT_NEAR(plane + kVoxel, particles.detail().pointPosition(0)[1], 0.25 * kVoxel);
}

// Friction takes the same speed off a sliding particle per second whatever the substeps, so it
// stops in the same distance: v^2 / (2 friction g) = 1.0204 here. Each step moves the particle at
// its speed before that step's friction, which overshoots by about half a step's travel, 0.04 at
// one substep and 0.005 at eight.
TEST_F(ParticleCollideTest, FrictionSlideDistanceDoesNotDependOnSubsteps)
{
    const double expected = 4. / (2. * 0.2 * -kGravity);
    const double one = slideDistance(1);
    const double eight = slideDistance(8);

    EXPECT_NEAR(expected, eight, 0.02);
    EXPECT_NEAR(eight, one, 0.05);
}

// Two colliders in one substep: the hits of the first survive the second, and the second sees the
// particle where the step really starts, not where the first moved P for the integrator.
TEST_F(ParticleCollideTest, ChainedCollidersKeepEachOthersHits)
{
    const std::shared_ptr<const GeoSdfField> floor = fieldOf(box({ -1., -1., -1. }, { 1., 0., 1. }));
    ASSERT_TRUE(floor != NULL);

    GeoSdfCollideParams first;
    first.colliderId = 1;
    GeoSdfCollideParams ground;
    ground.colliderId = 2;
    ground.groundPlane = true;
    ground.groundOrigin = { 0., -0.1, 0. };
    const GeoSdfCollideStep fieldStep = staticStep(floor, 1, 0);
    const GeoSdfCollideStep groundStep = staticStep(std::shared_ptr<const GeoSdfField>(), 1, 0);

    // The first particle bounces off the floor so fast that the P written for the integrator lies
    // below the ground plane; the second misses the floor and falls through the ground plane.
    GeoDetailBuilder particles;
    addParticles(particles, { { 0.1, 0.5, 0.1 }, { 5., -0.05, 0. } }, { { 0., -24., 0. }, { 0., -2., 0. } });
    GeoDetailBuilder alone;
    addParticles(alone, { { 0.1, 0.5, 0.1 } }, { { 0., -24., 0. } });
    std::string error;

    setGravity(particles);
    GeoSdfCollideResult fieldResult;
    ASSERT_TRUE(geoSdfCollide(particles, first, fieldStep, &fieldResult, &error)) << error;
    GeoSdfCollideResult groundResult;
    ASSERT_TRUE(geoSdfCollide(particles, ground, groundStep, &groundResult, &error)) << error;
    EXPECT_EQ(1, (int)fieldResult.hits);
    EXPECT_EQ(1, (int)groundResult.hits);
    const GeoDetail& d = particles.detail();
    EXPECT_EQ(1, pointInt(d, kGeoParticleAttrHitNum, 0));
    EXPECT_NEAR(0., pointVec(d, kGeoParticleAttrHitPos, 0)[1], 0.1 * kVoxel);
    EXPECT_EQ(1, pointInt(d, kGeoParticleAttrHitNum, 1));
    EXPECT_NEAR(-0.1, pointVec(d, kGeoParticleAttrHitPos, 1)[1], 1e-3);
    geoSdfCollideEndStep(particles);
    EXPECT_TRUE(particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrCollideShift) == NULL);
    GeoParticles::step(particles, fieldStep.integrator, (float)fieldStep.seconds);

    ASSERT_TRUE(collideAndStep(alone, first, fieldStep, nullptr));
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(alone.detail().pointPosition(0)[c], particles.detail().pointPosition(0)[c], 1e-5) << "axis " << c;
    }
    EXPECT_GT(particles.detail().pointPosition(1)[1], -0.1);

    // The next substep's first collider clears the hits; neither particle hits again yet.
    const GeoSdfCollideStep nextField = staticStep(floor, 1, 1);
    const GeoSdfCollideStep nextGround = staticStep(std::shared_ptr<const GeoSdfField>(), 1, 1);
    setGravity(particles);
    ASSERT_TRUE(geoSdfCollide(particles, first, nextField, &fieldResult, &error)) << error;
    ASSERT_TRUE(geoSdfCollide(particles, ground, nextGround, &groundResult, &error)) << error;
    EXPECT_EQ(0, (int)fieldResult.hits);
    EXPECT_EQ(0, (int)groundResult.hits);
    EXPECT_EQ(0, pointInt(particles.detail(), kGeoParticleAttrHitNum, 0));
    EXPECT_EQ(0, pointInt(particles.detail(), kGeoParticleAttrHitNum, 1));
}

// A particle stuck to one collider is left alone by another; one stuck with no collider recorded
// is taken over by the next that sees it.
TEST_F(ParticleCollideTest, StuckParticleBelongsToItsCollider)
{
    GeoSdfCollideParams params;
    params.response = eGeoSdfCollideResponseStick;
    params.colliderId = 2;
    params.groundPlane = true;
    params.groundOrigin = { 0., -0.1, 0. };
    GeoDetailBuilder particles;
    addParticles(particles, { { 5., 0.3, 0. }, { 6., 0.3, 0. } }, { { 1., 0., 0. }, { 1., 0., 0. } });
    setPointInt(particles, kGeoParticleAttrStuck, 0, 1);
    setPointInt(particles, kGeoParticleAttrStuck, 1, 1);
    setPointInt(particles, kGeoParticleAttrStuckId, 0, 1);
    setPointInt(particles, kGeoParticleAttrStuckId, 1, 0);
    GeoSdfCollideResult result;

    ASSERT_TRUE(collideAndStep(particles, params, staticStep(std::shared_ptr<const GeoSdfField>(), 1, 0), &result));
    EXPECT_EQ(1, (int)result.stuck);
    const GeoDetail& d = particles.detail();
    // Left to the integrator: gravity and its own velocity move it.
    EXPECT_NEAR(5. + 1. / kFps, d.pointPosition(0)[0], 1e-5);
    EXPECT_NEAR(0.3 + kGravity / (kFps * kFps), d.pointPosition(0)[1], 1e-5);
    EXPECT_EQ(1, pointInt(d, kGeoParticleAttrStuckId, 0));
    // Taken over: it moves with the ground, which stands still.
    EXPECT_NEAR(6., d.pointPosition(1)[0], 1e-5);
    EXPECT_NEAR(0.3, d.pointPosition(1)[1], 1e-5);
    EXPECT_EQ(2, pointInt(d, kGeoParticleAttrStuckId, 1));
}

// Stick holds a particle on a wall against gravity; clearing stuck lets it fall along the wall.
TEST_F(ParticleCollideTest, ClearingStuckReleasesTheParticle)
{
    const std::shared_ptr<const GeoSdfField> wall = fieldOf(box({ 0., -1., -1. }, { 0.2, 1., 1. }));
    ASSERT_TRUE(wall != NULL);

    GeoSdfCollideParams params;
    params.response = eGeoSdfCollideResponseStick;
    params.colliderId = 7;
    GeoDetailBuilder particles;
    addParticles(particles, { { -0.2, 0., 0.1 } }, { { 10., 0., 0. } });

    const int substeps = 4;
    int k = 0;
    for (; k < 4; ++k) {
        ASSERT_TRUE(collideAndStep(particles, params, staticStep(wall, substeps, k), nullptr));
    }
    ASSERT_EQ(1, pointInt(particles.detail(), kGeoParticleAttrStuck, 0));
    EXPECT_EQ(7, pointInt(particles.detail(), kGeoParticleAttrStuckId, 0));
    const Vec held = particles.detail().pointPosition(0);
    EXPECT_NEAR(0., held[0], 0.1 * kVoxel);
    for (; k < 8; ++k) {
        ASSERT_TRUE(collideAndStep(particles, params, staticStep(wall, substeps, k), nullptr));
    }
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(held[c], particles.detail().pointPosition(0)[c], 1e-5) << "axis " << c;
    }

    setPointInt(particles, kGeoParticleAttrStuck, 0, 0);
    int hits = 0;
    for (const int last = k + 6 * substeps; k < last; ++k) {
        GeoSdfCollideResult result;
        ASSERT_TRUE(collideAndStep(particles, params, staticStep(wall, substeps, k), &result));
        hits += (int)result.hits;
    }
    EXPECT_EQ(0, hits);
    EXPECT_EQ(0, pointInt(particles.detail(), kGeoParticleAttrStuck, 0));
    // A quarter of a second of free fall.
    EXPECT_LT(particles.detail().pointPosition(0)[1], held[1] - 0.25);
    EXPECT_NEAR(held[0], particles.detail().pointPosition(0)[0], 1e-4);
}

// A particle that starts a voxel inside a collider is pushed out through the nearest surface.
TEST_F(ParticleCollideTest, ParticleStartingInsideIsPushedOut)
{
    const std::shared_ptr<const GeoSdfField> floor = fieldOf(box({ -1., -1., -1. }, { 1., 0., 1. }));
    ASSERT_TRUE(floor != NULL);

    GeoSdfCollideParams params;
    GeoDetailBuilder particles;
    addParticles(particles, { { 0.2, -kVoxel, 0.1 } }, { { 0., 0., 0. } });
    GeoSdfCollideResult result;

    ASSERT_TRUE(collideAndStep(particles, params, staticStep(floor, 1, 0), &result));
    EXPECT_EQ(1, (int)result.hits);
    const Vec p = particles.detail().pointPosition(0);
    EXPECT_GE(p[1], 0.);
    EXPECT_LT(p[1], 0.1 * kVoxel);
    EXPECT_NEAR(0.2, p[0], 1e-4);
    EXPECT_NEAR(1., pointVec(particles.detail(), kGeoParticleAttrHitN, 0)[1], 1e-3);
}

// Geometry with no polygons gives no field and says why.
TEST_F(ParticleCollideTest, PointsOnlyColliderGivesNoFieldAndSaysWhy)
{
    GeoDetailBuilder builder;
    const GeoOffset point = builder.appendPoints(1);
    builder.setPointPosition(point, 0., 0., 0.);
    const GeoDetail points = builder.finish();
    std::string info;
    std::string error;

    EXPECT_TRUE(geoBuildSdfField(points, kVoxel, &info, &error) == NULL);
    EXPECT_TRUE(error.empty()) << error;
    EXPECT_NE(std::string::npos, info.find("nothing to collide with")) << info;
}

// Inside a solver, a particle falling onto a box whose top rises at 1.2 units per second rides
// it up at that speed.
TEST_F(ParticleCollideTest, SolverParticleRidesRisingCollisionGeometry)
{
    NodePtr cube = add(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(cube != NULL);
    setChoice(cube, kGeoPrimitiveParamType, (int)eGeoShapeCube);
    NodePtr point = wrangle(cube, "if (@ptnum != 0) { int r = removepoint(0, @ptnum); } @P.x = 0.1; @P.y = 0.5; @P.z = 0.1;");
    NodePtr begin = add(PLUGINID_NATRON_PARTICLELOOPBEGIN);
    ASSERT_TRUE(point != NULL);
    ASSERT_TRUE(begin != NULL);
    connectNodes(point, begin, 0, true);
    setChoice(begin, kGeoSolverBeginParamMethod, (int)eGeoSolverBeginPrevFrame);
    NodePtr forces = wrangle(begin, "v@force = {0, -9.8, 0};");
    NodePtr collide = add(PLUGINID_NATRON_PARTICLECOLLIDE);
    NodePtr end = add(PLUGINID_NATRON_PARTICLELOOPEND);
    ASSERT_TRUE(forces != NULL);
    ASSERT_TRUE(collide != NULL);
    ASSERT_TRUE(end != NULL);
    connectNodes(forces, collide, 0, true);
    connectNodes(collide, end, 0, true);
    setInt(end, kGeoSolverEndParamSubsteps, 4);

    // The unit cube stretched to four units across, its top at 0.05 (frame - 1).
    NodePtr collisionCube = add(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(collisionCube != NULL);
    setChoice(collisionCube, kGeoPrimitiveParamType, (int)eGeoShapeCube);
    NodePtr rising = wrangle(collisionCube, "@P.x = 4.0 * @P.x; @P.z = 4.0 * @P.z; @P.y = 0.05 * (@Frame - 1.0) + 2.0 * (@P.y - 0.5);");
    ASSERT_TRUE(rising != NULL);
    connectNodes(rising, collide, 1, true);
    setChoice(collide, kParticleCollideParamResponse, (int)eGeoSdfCollideResponseSlide);
    const double voxel = 0.1;
    setDouble(collide, kParticleCollideParamVoxelSize, voxel, 0);

    const double frame = kStartFrame + 29.;
    const GeoDetailConstPtr result = pull(end, frame);
    ASSERT_TRUE(result != NULL);
    ASSERT_EQ(1, (int)result->pointCount());
    result->pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset p) {
        EXPECT_NEAR(0.05 * (frame - 1.), result->pointPosition(p)[1], 0.5 * voxel);
        EXPECT_NEAR(1.2, pointVec(*result, kGeoParticleAttrVelocity, p)[1], 0.12);
    });
}

// With nothing to collide with, the node passes the particles through and says so.
TEST_F(ParticleCollideTest, NothingToCollideWithIsAnInfoMessage)
{
    NodePtr grid = add(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(grid != NULL);
    setChoice(grid, kGeoPrimitiveParamType, (int)eGeoShapeGrid);
    NodePtr collide = add(PLUGINID_NATRON_PARTICLECOLLIDE);
    ASSERT_TRUE(collide != NULL);
    connectNodes(grid, collide, 0, true);

    ASSERT_TRUE(pull(collide, kStartFrame) != NULL);
    QString message;
    int type = 0;
    collide->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.contains(QString::fromUtf8("Nothing to collide with"))) << message.toStdString();
    EXPECT_EQ((int)eMessageTypeInfo, type);
}

// Voxels far coarser than the spacing of the particles are worth a note.
TEST_F(ParticleCollideTest, CoarseVoxelsAreAnInfoMessage)
{
    // A ten by ten grid one unit across: particles about 0.1 apart.
    NodePtr grid = add(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(grid != NULL);
    setChoice(grid, kGeoPrimitiveParamType, (int)eGeoShapeGrid);
    NodePtr collisionCube = add(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(collisionCube != NULL);
    setChoice(collisionCube, kGeoPrimitiveParamType, (int)eGeoShapeCube);
    NodePtr collide = add(PLUGINID_NATRON_PARTICLECOLLIDE);
    ASSERT_TRUE(collide != NULL);
    connectNodes(grid, collide, 0, true);
    connectNodes(collisionCube, collide, 1, true);
    setDouble(collide, kParticleCollideParamVoxelSize, 0.5, 0);

    ASSERT_TRUE(pull(collide, kStartFrame) != NULL);
    QString message;
    int type = 0;
    collide->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.contains(QString::fromUtf8("much larger than the spacing of the particles"))) << message.toStdString();
    EXPECT_EQ((int)eMessageTypeInfo, type);
}

// Inside a solver, a particle falling onto the ground plane bounces and stays above it.
TEST_F(ParticleCollideTest, SolverBouncesOffGroundPlane)
{
    NodePtr collide;
    NodePtr sim = fallingOnto(&collide);
    ASSERT_TRUE(sim != NULL);
    setBool(collide, kParticleCollideParamGroundPlane, true);
    setDouble(collide, kParticleCollideParamGroundPosition, -1., 1);

    for (double frame = kStartFrame + 6.; frame <= kStartFrame + 30.; frame += 6.) {
        const GeoDetailConstPtr result = pull(sim, frame);
        ASSERT_TRUE(result != NULL);
        ASSERT_EQ(1, (int)result->pointCount()) << "frame " << frame;
        result->pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
            EXPECT_GE(result->pointPosition(point)[1], -1. - 1e-3) << "frame " << frame;
        });
    }
}

// Inside a solver, Kill removes the particle once it reaches the ground plane.
TEST_F(ParticleCollideTest, SolverKillsOnGroundPlane)
{
    NodePtr collide;
    NodePtr sim = fallingOnto(&collide);
    ASSERT_TRUE(sim != NULL);
    setChoice(collide, kParticleCollideParamResponse, (int)eGeoSdfCollideResponseKill);
    setBool(collide, kParticleCollideParamGroundPlane, true);
    setDouble(collide, kParticleCollideParamGroundPosition, -1., 1);

    const GeoDetailConstPtr early = pull(sim, kStartFrame + 2.);
    ASSERT_TRUE(early != NULL);
    EXPECT_EQ(1, (int)early->pointCount());
    const GeoDetailConstPtr late = pull(sim, kStartFrame + 24.);
    ASSERT_TRUE(late != NULL);
    EXPECT_EQ(0, (int)late->pointCount());
}

// The enclosing solver's integrator is part of the collide node's hash.
TEST_F(ParticleCollideTest, HashFollowsSolverIntegrator)
{
    NodePtr collide;
    NodePtr sim = fallingOnto(&collide);
    ASSERT_TRUE(sim != NULL);
    setChoice(sim, kParticleLoopEndParamIntegrator, (int)eGeoParticleIntegratorEuler);
    const U64 before = collide->getHashValue();
    setChoice(sim, kParticleLoopEndParamIntegrator, (int)eGeoParticleIntegratorSymplecticEuler);
    EXPECT_NE(before, collide->getHashValue());
}

// In 2D, a bounce off a surface oblique in z reflects the velocity about the normal projected into
// the plane, (0, 1, 0) here: the normal speed 3 comes back as 1.5 at restitution 0.5, and friction
// 0.2 takes 0.2 * 4.5 off the tangential speed 1. The normal itself, (0, cos 30, sin 30), would
// give about (0.57, 0.70) once z is cleared.
TEST_F(ParticleCollideTest, TwoDBounceUsesTheNormalProjectedIntoThePlane)
{
    NodePtr collide;
    NodePtr sim = obliqueStream(&collide);
    ASSERT_TRUE(sim != NULL);
    setChoice(collide, kParticleCollideParamResponse, (int)eGeoSdfCollideResponseBounce);
    setDouble(collide, kParticleCollideParamRestitution, 0.5, 0);
    setDouble(collide, kParticleCollideParamFriction, 0.2, 0);

    const double normalSpeed = -kObliqueVelocity[1];
    const double bounced = 0.5 * normalSpeed;
    const double tangential = kObliqueVelocity[0] - 0.2 * (bounced + normalSpeed);
    expectObliqueStream(sim, { tangential, bounced, 0. });
}

// In 2D, a slide along a surface oblique in z stays on the line where the surface meets the
// plane, losing friction times the normal speed from the tangential speed.
TEST_F(ParticleCollideTest, TwoDSlideUsesTheNormalProjectedIntoThePlane)
{
    NodePtr collide;
    NodePtr sim = obliqueStream(&collide);
    ASSERT_TRUE(sim != NULL);
    setChoice(collide, kParticleCollideParamResponse, (int)eGeoSdfCollideResponseSlide);
    setDouble(collide, kParticleCollideParamFriction, 0.2, 0);

    expectObliqueStream(sim, { kObliqueVelocity[0] + 0.2 * kObliqueVelocity[1], 0., 0. });
}

// The enclosing solver's space is part of the collide node's hash.
TEST_F(ParticleCollideTest, HashFollowsSolverSpace)
{
    NodePtr collide;
    NodePtr sim = fallingOnto(&collide);
    ASSERT_TRUE(sim != NULL);
    const U64 before = collide->getHashValue();
    setChoice(sim, kParticleLoopEndParamSpace, (int)eGeoParticleSpace2D);
    EXPECT_NE(before, collide->getHashValue());
}

// In 2D, a particle starting inside a steep collider is pushed out along the in-plane normal far
// enough to be outside: the slab's top face, turned 75 degrees about x, meets z = 0 along y = 0,
// and a move along y gains only cos 75 of its length in distance. Once out it stays out: a still
// particle there hits nothing on the next step.
TEST_F(ParticleCollideTest, TwoDParticleStartingInsideASteepColliderIsPushedOut)
{
    const std::shared_ptr<const GeoSdfField> slab = fieldOf(tippedAboutX(box({ -2., -1., -2. }, { 2., 0., 2. }), 75. * M_PI / 180.));
    ASSERT_TRUE(slab != NULL);

    GeoSdfCollideParams params;
    params.response = eGeoSdfCollideResponseSlide;
    GeoDetailBuilder particles;
    addParticles(particles, { { 0.2, -kVoxel, 0. } }, { { 0., 0., 0. } });
    GeoSdfCollideResult result;

    ASSERT_TRUE(collideAndStepIn2D(particles, params, staticStep(slab, 1, 0), &result));
    EXPECT_EQ(1, (int)result.hits);
    const Vec p = particles.detail().pointPosition(0);
    EXPECT_EQ(0., p[2]);
    EXPECT_GE(p[1], 0.);
    EXPECT_LT(p[1], 0.25 * kVoxel);
    EXPECT_NEAR(0.2, p[0], 1e-4);
    const Vec hitN = pointVec(particles.detail(), kGeoParticleAttrHitN, 0);
    EXPECT_NEAR(1., hitN[1], 1e-3);
    EXPECT_EQ(0., hitN[2]);

    GeoSdfCollideResult again;
    ASSERT_TRUE(collideAndStepIn2D(particles, params, staticStep(slab, 1, 1), &again));
    EXPECT_EQ(0, (int)again.hits);
    EXPECT_EQ(0., particles.detail().pointPosition(0)[2]);
}

// In 2D, a slide along a collider moving along z loses friction times the normal speed from the
// in-plane tangential speed: the collider's z velocity is no part of the slip. Taking it in would
// spread the loss over a longer tangential vector and leave v.x at about 0.73 instead of 0.4.
TEST_F(ParticleCollideTest, TwoDSlideAlongAColliderMovingInZUsesTheInPlaneFriction)
{
    const double speed = 2.;
    const GeoDetail a = box({ -2., -1., -2. }, { 2., 0., 2. });
    const GeoDetail b = box({ -2., -1., -2. + speed / kFps }, { 2., 0., 2. + speed / kFps });

    GeoSdfCollideParams params;
    params.response = eGeoSdfCollideResponseSlide;
    params.friction = 0.2;
    GeoDetailBuilder particles;
    addParticles(particles, { { 0., 0.01, 0. } }, { { 1., -3., 0. } });
    GeoSdfCollideResult result;

    const int substeps = 4;
    const GeoSdfCollideStep first = movingStep(a, b, substeps);
    ASSERT_TRUE(first.before.velocity != NULL);
    ASSERT_TRUE(collideAndStepIn2D(particles, params, first, &result));
    EXPECT_EQ(1, (int)result.hits);
    const GeoDetail& d = particles.detail();
    const Vec v = pointVec(d, kGeoParticleAttrVelocity, 0);
    EXPECT_NEAR(1. - 0.2 * 3., v[0], 1e-3);
    EXPECT_NEAR(0., v[1], 1e-3);
    EXPECT_EQ(0., v[2]);
    EXPECT_EQ(0., d.pointPosition(0)[2]);
    EXPECT_EQ(0., pointVec(d, kGeoParticleAttrHitV, 0)[2]);
}

// In 2D, a surface facing along z has no normal in the plane, so a particle inside it keeps its
// velocity and moves on as if nothing were there.
TEST_F(ParticleCollideTest, TwoDSurfaceFacingAlongZLeavesTheVelocity)
{
    const std::shared_ptr<const GeoSdfField> slab = fieldOf(box({ -2., -2., -1. }, { 2., 2., 0.5 * kVoxel }));
    ASSERT_TRUE(slab != NULL);

    GeoSdfCollideParams params;
    params.response = eGeoSdfCollideResponseBounce;
    params.restitution = 0.5;
    params.friction = 0.2;
    GeoDetailBuilder particles;
    addParticles(particles, { { 0.1, 0.2, 0. } }, { { 1., -0.5, 0. } });
    GeoSdfCollideResult result;

    const GeoSdfCollideStep step = staticStep(slab, 1, 0);
    ASSERT_TRUE(collideAndStepIn2D(particles, params, step, &result));
    EXPECT_EQ(1, (int)result.hits);
    const GeoDetail& d = particles.detail();
    const Vec p = d.pointPosition(0);
    const Vec v = pointVec(d, kGeoParticleAttrVelocity, 0);
    for (int c = 0; c < 3; ++c) {
        EXPECT_TRUE(std::isfinite(p[c])) << c;
        EXPECT_TRUE(std::isfinite(v[c])) << c;
    }
    EXPECT_NEAR(1., v[0], 1e-6);
    EXPECT_NEAR(-0.5, v[1], 1e-6);
    EXPECT_EQ(0., v[2]);
    EXPECT_NEAR(0.1 + step.seconds, p[0], 1e-6);
    EXPECT_NEAR(0.2 - 0.5 * step.seconds, p[1], 1e-6);
    EXPECT_EQ(0., p[2]);
    const Vec hitN = pointVec(d, kGeoParticleAttrHitN, 0);
    EXPECT_EQ(0., hitN[0]);
    EXPECT_EQ(0., hitN[1]);
    EXPECT_EQ(0., hitN[2]);
}

// In 2D, a particle that sticks to a surface oblique in z stops where it meets the plane's line on
// it and stays there.
TEST_F(ParticleCollideTest, TwoDStickUsesTheNormalProjectedIntoThePlane)
{
    NodePtr collide;
    NodePtr sim = obliqueStream(&collide);
    ASSERT_TRUE(sim != NULL);
    setChoice(collide, kParticleCollideParamResponse, (int)eGeoSdfCollideResponseStick);

    expectObliqueStream(sim, { 0., 0., 0. });
}
