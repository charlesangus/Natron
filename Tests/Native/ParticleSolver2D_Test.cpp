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
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Loop/GeoSolverBegin.h"
#include "Engine/Nodes/Loop/GeoSolverEnd.h"
#include "Engine/Nodes/Particles/ParticleEmit.h"
#include "Engine/Nodes/Particles/ParticleEmitImage.h"
#include "Engine/Nodes/Particles/ParticleSolverBegin.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kGravity = -9.8;
const double kStartFrame = 1.;
const char kGravityBody[] = "v@force = {0, -9.8, -9.8};";

// The y, or z, of a particle starting at rest at y0 after n Symplectic Euler steps of dt under
// a constant acceleration g.
double
symplecticFall(double y0,
               double g,
               double dt,
               int n)
{
    return y0 + g * dt * dt * n * (n + 1) / 2.;
}

std::array<float, 3>
firstVector(const GeoDetail& detail,
            const char* name)
{
    std::array<float, 3> out = { 0.f, 0.f, 0.f };
    const GeoAttribute* a = (std::string(name) == GeoDetail::kPositionName) ? &detail.position()
                                                                            : detail.findAttribute(eGeoAttribClassPoint, name);
    bool found = false;

    if (!a) {
        return out;
    }
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        if (found) {
            return;
        }
        found = true;
        for (int c = 0; c < 3; ++c) {
            out[c] = a->get<float>((std::size_t)offset, c);
        }
    });

    return out;
}

std::map<std::int32_t, std::array<float, 3>>
positionsById(const GeoDetail& detail)
{
    std::map<std::int32_t, std::array<float, 3>> out;
    const GeoAttribute* id = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrId);

    if (!id) {
        return out;
    }
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        std::array<float, 3> p;
        for (int c = 0; c < 3; ++c) {
            p[c] = detail.position().get<float>((std::size_t)offset, c);
        }
        out[id->get<std::int32_t>((std::size_t)offset)] = p;
    });

    return out;
}

// The mean distance moved between a and b by the particles in both, and how many there are.
double
meanDisplacement(const GeoDetail& a,
                 const GeoDetail& b,
                 std::size_t* matched)
{
    const std::map<std::int32_t, std::array<float, 3>> from = positionsById(a);
    const std::map<std::int32_t, std::array<float, 3>> to = positionsById(b);
    double total = 0.;
    std::size_t n = 0;

    for (const auto& entry : from) {
        const auto found = to.find(entry.first);
        if (found == to.end()) {
            continue;
        }
        double d2 = 0.;
        for (int c = 0; c < 3; ++c) {
            const double d = (double)found->second[c] - (double)entry.second[c];
            d2 += d * d;
        }
        total += std::sqrt(d2);
        ++n;
    }
    *matched = n;

    return n ? total / (double)n : 0.;
}
} // namespace

class ParticleSolver2DTest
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

    // The first point of a cube, which is off the z = 0 plane.
    NodePtr onePoint()
    {
        NodePtr cube = add(PLUGINID_NATRON_GEOPRIMITIVE);

        if (!cube) {
            return cube;
        }
        setChoice(cube, kGeoPrimitiveParamType, (int)eGeoShapeCube);

        return wrangle(cube, "if (@ptnum != 0) { int r = removepoint(0, @ptnum); }");
    }

    // source -> ParticleSolverBegin -> a GeoWrangle running body -> ParticleSolverEnd.
    NodePtr particleSolver(const NodePtr& source,
                           const std::string& body)
    {
        NodePtr previous = add(PLUGINID_NATRON_PARTICLESOLVERBEGIN);

        if (!previous) {
            return previous;
        }
        connectNodes(source, previous, 0, true);
        NodePtr forces = wrangle(previous, body);
        NodePtr node = add(PLUGINID_NATRON_PARTICLESOLVEREND);
        if (node && forces) {
            connectNodes(forces, node, 0, true);
        }

        return node;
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
        EXPECT_TRUE(detail != NULL);

        return detail;
    }

    double fps()
    {
        return getApp()->getProjectFrameRate();
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(ParticleSolver2DTest, ThreeDIsTheDefaultSpace)
{
    NodePtr sim = add(PLUGINID_NATRON_PARTICLESOLVEREND);
    ASSERT_TRUE(sim != NULL);
    KnobChoicePtr space = std::dynamic_pointer_cast<KnobChoice>(sim->getKnobByName(kParticleSolverEndParamSpace));
    ASSERT_TRUE(space != NULL);
    EXPECT_EQ((int)eGeoParticleSpace3D, space->getValue());
}

TEST_F(ParticleSolver2DTest, TwoDKeepsZAtZeroUnderThreeDGravity)
{
    NodePtr point = onePoint();
    ASSERT_TRUE(point != NULL);
    const GeoDetailConstPtr source = pull(point, kStartFrame);
    ASSERT_TRUE(source != NULL);
    const std::array<float, 3> start = firstVector(*source, GeoDetail::kPositionName);
    ASSERT_NE(0.f, start[2]);

    NodePtr sim = particleSolver(point, kGravityBody);
    ASSERT_TRUE(sim != NULL);
    setChoice(sim, kParticleSolverEndParamSpace, (int)eGeoParticleSpace2D);
    const double frame = 13.;
    const GeoDetailConstPtr result = pull(sim, frame);
    ASSERT_TRUE(result != NULL);
    ASSERT_EQ((GeoIndex)1, result->pointCount());
    const std::array<float, 3> p = firstVector(*result, GeoDetail::kPositionName);
    const std::array<float, 3> v = firstVector(*result, kGeoParticleAttrVelocity);

    EXPECT_EQ(0.f, p[2]);
    EXPECT_EQ(0.f, v[2]);
    // x and y move as in 3D.
    ASSERT_GT(fps(), 0.);
    EXPECT_FLOAT_EQ(start[0], p[0]);
    EXPECT_NEAR(symplecticFall(start[1], kGravity, 1. / fps(), (int)(frame - kStartFrame)), p[1], 1e-3);
    EXPECT_LT(v[1], 0.f);
}

TEST_F(ParticleSolver2DTest, ThreeDIsUnchanged)
{
    NodePtr point = onePoint();
    ASSERT_TRUE(point != NULL);
    const GeoDetailConstPtr source = pull(point, kStartFrame);
    ASSERT_TRUE(source != NULL);
    const std::array<float, 3> start = firstVector(*source, GeoDetail::kPositionName);

    NodePtr sim = particleSolver(point, kGravityBody);
    ASSERT_TRUE(sim != NULL);
    const double frame = 13.;
    const int n = (int)(frame - kStartFrame);
    const GeoDetailConstPtr result = pull(sim, frame);
    ASSERT_TRUE(result != NULL);
    const std::array<float, 3> p = firstVector(*result, GeoDetail::kPositionName);

    ASSERT_GT(fps(), 0.);
    EXPECT_FLOAT_EQ(start[0], p[0]);
    EXPECT_NEAR(symplecticFall(start[1], kGravity, 1. / fps(), n), p[1], 1e-3);
    EXPECT_NEAR(symplecticFall(start[2], kGravity, 1. / fps(), n), p[2], 1e-3);
}

TEST_F(ParticleSolver2DTest, ChangingTheSpaceChangesTheHashAndTheResult)
{
    NodePtr point = onePoint();
    ASSERT_TRUE(point != NULL);
    NodePtr sim = particleSolver(point, kGravityBody);
    ASSERT_TRUE(sim != NULL);

    const GeoDetailConstPtr inSpace = pull(sim, 5.);
    ASSERT_TRUE(inSpace != NULL);
    const U64 hash = sim->getEffectInstance()->getHash();
    setChoice(sim, kParticleSolverEndParamSpace, (int)eGeoParticleSpace2D);
    EXPECT_NE(hash, sim->getEffectInstance()->getHash());
    const GeoDetailConstPtr inPlane = pull(sim, 5.);
    ASSERT_TRUE(inPlane != NULL);
    EXPECT_NE(inSpace->contentHash(), inPlane->contentHash());
    EXPECT_EQ(0.f, firstVector(*inPlane, GeoDetail::kPositionName)[2]);
}

TEST_F(ParticleSolver2DTest, APlanarStepIgnoresTheZOfForce)
{
    GeoDetailBuilder planar;
    const GeoOffset p = planar.appendPoints(1);
    planar.setPointPosition(p, 1., 2., 3.);
    GeoParticles::prepare(planar);
    GeoAttribute* velocity = planar.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrVelocity);
    GeoAttribute* force = planar.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrForce);
    ASSERT_TRUE(velocity != NULL);
    ASSERT_TRUE(force != NULL);
    const float v0[3] = { 1.f, 1.f, 4.f };
    const float f0[3] = { 2.f, -2.f, 50.f };
    velocity->setTuple<float>((std::size_t)p, std::span<const float>(v0, 3));
    force->setTuple<float>((std::size_t)p, std::span<const float>(f0, 3));
    GeoDetailBuilder spatial { planar.finish() };
    GeoDetailBuilder flat { GeoDetail(spatial.detail()) };

    GeoParticles::step(spatial, eGeoParticleIntegratorSymplecticEuler, 0.5f);
    GeoParticles::step(flat, eGeoParticleIntegratorSymplecticEuler, 0.5f, true);
    const GeoDetail a = spatial.finish();
    const GeoDetail b = flat.finish();
    const std::array<float, 3> pa = firstVector(a, GeoDetail::kPositionName);
    const std::array<float, 3> pb = firstVector(b, GeoDetail::kPositionName);
    const std::array<float, 3> va = firstVector(a, kGeoParticleAttrVelocity);
    const std::array<float, 3> vb = firstVector(b, kGeoParticleAttrVelocity);

    for (int c = 0; c < 2; ++c) {
        EXPECT_FLOAT_EQ(pa[c], pb[c]);
        EXPECT_FLOAT_EQ(va[c], vb[c]);
    }
    EXPECT_NE(0.f, pa[2]);
    EXPECT_EQ(0.f, pb[2]);
    EXPECT_EQ(0.f, vb[2]);
}

TEST_F(ParticleSolver2DTest, DefaultMotionIsVisibleIn2D)
{
    EXPECT_DOUBLE_EQ(300., ParticleEmitImageParams().initialVelocity[1]);

    NodePtr empty = wrangle(add(PLUGINID_NATRON_GEOPRIMITIVE), "int r = removepoint(0, @ptnum);");
    NodePtr grid = add(PLUGINID_NATRON_GEOPRIMITIVE);
    NodePtr begin = add(PLUGINID_NATRON_PARTICLESOLVERBEGIN);
    NodePtr emitter = add(PLUGINID_NATRON_PARTICLEEMIT);
    NodePtr sim = add(PLUGINID_NATRON_PARTICLESOLVEREND);
    ASSERT_TRUE(empty && grid && begin && emitter && sim);
    setChoice(grid, kGeoPrimitiveParamType, (int)eGeoShapeGrid);
    connectNodes(empty, begin, 0, true);
    connectNodes(begin, emitter, 0, true);
    connectNodes(grid, emitter, 1, true);
    connectNodes(emitter, sim, 0, true);
    setChoice(sim, kParticleSolverEndParamSpace, (int)eGeoParticleSpace2D);
    // Fewer births keep the solve quick; the rate does not change how a particle moves.
    KnobDoublePtr birthRate = std::dynamic_pointer_cast<KnobDouble>(emitter->getKnobByName(kParticleEmitParamBirthRate));
    ASSERT_TRUE(birthRate != NULL);
    birthRate->setValue(240.);

    ASSERT_GT(fps(), 0.);
    const double first = kStartFrame + 1.;
    const double second = first + std::floor(fps() + 0.5);
    const GeoDetailConstPtr early = pull(sim, first);
    const GeoDetailConstPtr beforeLast = pull(sim, second - 1.);
    const GeoDetailConstPtr last = pull(sim, second);
    ASSERT_TRUE(early && beforeLast && last);

    std::size_t matched = 0;
    const double overASecond = meanDisplacement(*early, *last, &matched);
    EXPECT_GT(matched, 0u);
    EXPECT_GT(overASecond, 50.);
    const double overAFrame = meanDisplacement(*beforeLast, *last, &matched);
    EXPECT_GT(matched, 0u);
    EXPECT_GT(overAFrame, 2.);
}
