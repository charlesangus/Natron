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
#include "Engine/Nodes/Particles/ParticleSolverBegin.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/Nodes/Particles/PopCollide.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kGravity = -9.8;
const double kFps = 24.;
const double kStartFrame = 1.;
const double kVoxel = 0.05;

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
    GeoParticles::step(particles, step.integrator, (float)step.seconds);

    return ok;
}
} // namespace

class PopCollideTest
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

    // One cube point -> ParticleSolverBegin -> gravity -> PopCollide -> ParticleSolverEnd.
    NodePtr fallingOnto(NodePtr* collide)
    {
        NodePtr cube = add(PLUGINID_NATRON_GEOPRIMITIVE);
        if (!cube) {
            return NodePtr();
        }
        setChoice(cube, kGeoPrimitiveParamType, (int)eGeoShapeCube);
        NodePtr point = wrangle(cube, "if (@ptnum != 0) { int r = removepoint(0, @ptnum); }");
        NodePtr begin = add(PLUGINID_NATRON_PARTICLESOLVERBEGIN);
        if (!point || !begin) {
            return NodePtr();
        }
        connectNodes(point, begin, 0, true);
        setChoice(begin, kGeoSolverBeginParamMethod, (int)eGeoSolverBeginPrevFrame);
        NodePtr forces = wrangle(begin, "v@force = {0, -9.8, 0};");
        *collide = add(PLUGINID_NATRON_POPCOLLIDE);
        NodePtr end = add(PLUGINID_NATRON_PARTICLESOLVEREND);
        if (!forces || !*collide || !end) {
            return NodePtr();
        }
        connectNodes(forces, *collide, 0, true);
        connectNodes(*collide, end, 0, true);
        setInt(end, kGeoSolverEndParamSubsteps, 4);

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

TEST_F(PopCollideTest, PluginIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_POPCOLLIDE, 1, "PopCollide");
}

// Dropped from rest one unit above a floor, a particle bounces back to restitution squared of
// the height it fell from.
TEST_F(PopCollideTest, BouncesToTheHeightRestitutionGives)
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
TEST_F(PopCollideTest, FastParticleDoesNotTunnelThroughThinWall)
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
TEST_F(PopCollideTest, KillRemovesTheParticle)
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
TEST_F(PopCollideTest, HitAttributesOnlyOnTheHitSubstep)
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
TEST_F(PopCollideTest, MovingPlanePushesRestingParticles)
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
// full friction. The collider is known only at whole frames and its points move in straight lines
// between them, so a point at radius r turned by theta over a frame moves along the chord:
// (R - I) p per frame, (r (cos theta - 1), 0, -r sin theta) for p = (r, 0, 0). That has a
// centripetal part of r (1 - cos theta) per frame against the radius beside the tangential one.
// The frame-end field holds the chord velocity at the frame-end positions, (I - R^-1) p, whose
// radial part has the opposite sign, so blending the two by weight w gives
// r (cos theta - 1) (1 - 2 w) per frame along x. The velocity is rasterised from the surface into
// voxels, each the mean of the samples inside it, which can sit up to half a voxel from its centre;
// across the top the velocity changes by about omega per unit, so the tolerance is
// omega * voxel / 2.
TEST_F(PopCollideTest, RotatingBoxFlingsParticlesTangentially)
{
    const double omega = M_PI;
    const GeoDetail a = box({ -1., -1., -1. }, { 1., 0., 1. });
    const GeoDetail b = turned(a, omega / kFps);

    GeoSdfCollideParams params;
    params.response = eGeoSdfCollideResponseSlide;
    params.friction = 1.;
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

// Inside a solver, a particle falling onto the ground plane bounces and stays above it.
TEST_F(PopCollideTest, SolverBouncesOffGroundPlane)
{
    NodePtr collide;
    NodePtr sim = fallingOnto(&collide);
    ASSERT_TRUE(sim != NULL);
    setBool(collide, kPopCollideParamGroundPlane, true);
    setDouble(collide, kPopCollideParamGroundPosition, -1., 1);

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
TEST_F(PopCollideTest, SolverKillsOnGroundPlane)
{
    NodePtr collide;
    NodePtr sim = fallingOnto(&collide);
    ASSERT_TRUE(sim != NULL);
    setChoice(collide, kPopCollideParamResponse, (int)eGeoSdfCollideResponseKill);
    setBool(collide, kPopCollideParamGroundPlane, true);
    setDouble(collide, kPopCollideParamGroundPosition, -1., 1);

    const GeoDetailConstPtr early = pull(sim, kStartFrame + 2.);
    ASSERT_TRUE(early != NULL);
    EXPECT_EQ(1, (int)early->pointCount());
    const GeoDetailConstPtr late = pull(sim, kStartFrame + 24.);
    ASSERT_TRUE(late != NULL);
    EXPECT_EQ(0, (int)late->pointCount());
}

// The enclosing solver's integrator is part of the collide node's hash.
TEST_F(PopCollideTest, HashFollowsSolverIntegrator)
{
    NodePtr collide;
    NodePtr sim = fallingOnto(&collide);
    ASSERT_TRUE(sim != NULL);
    setChoice(sim, kParticleSolverEndParamIntegrator, (int)eGeoParticleIntegratorEuler);
    const U64 before = collide->getHashValue();
    setChoice(sim, kParticleSolverEndParamIntegrator, (int)eGeoParticleIntegratorSymplecticEuler);
    EXPECT_NE(before, collide->getHashValue());
}
