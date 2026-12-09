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

#include <cmath>
#include <cstddef>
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
#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Loop/GeoSolverBegin.h"
#include "Engine/Nodes/Loop/GeoSolverEnd.h"
#include "Engine/Nodes/Particles/ParticleEmit.h"
#include "Engine/Nodes/Particles/ParticleSolverBegin.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RenderContext.h"
#include "Engine/TLSHolder.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kGravity = -9.8;
const double kStartFrame = 1.;

std::vector<float>
positions(const GeoDetail& detail)
{
    const GeoAttribute& p = detail.position();
    std::vector<float> out;

    // Removed points keep their slot in the attribute, so only live points count.
    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        for (int c = 0; c < 3; ++c) {
            out.push_back(p.get<float>(std::size_t(offset), c));
        }
    });

    return out;
}

// The y of a particle starting at rest at y0 after n steps of dt under a constant acceleration g:
// each integrator's discrete solution.
double
discreteY(GeoParticleIntegratorEnum integrator,
          double y0,
          double g,
          double dt,
          int n)
{
    switch (integrator) {
    case eGeoParticleIntegratorEuler:
        return y0 + g * dt * dt * n * (n - 1) / 2.;
    case eGeoParticleIntegratorSymplecticEuler:
        return y0 + g * dt * dt * n * (n + 1) / 2.;
    case eGeoParticleIntegratorConstantAcceleration:
        break;
    }

    return y0 + g * (n * dt) * (n * dt) / 2.;
}
// Sets the project frame rate for a scope and puts it back after.
class FrameRateScope {
public:
    FrameRateScope(const AppInstancePtr& app,
                   double fps)
        : _knob(std::dynamic_pointer_cast<KnobDouble>(app->getProject()->getKnobByName("frameRate")))
    {
        if (_knob) {
            _before = _knob->getValue();
            _knob->setValue(fps);
        }
    }

    ~FrameRateScope()
    {
        if (_knob) {
            _knob->setValue(_before);
        }
    }

    bool valid() const
    {
        return bool(_knob);
    }

private:
    KnobDoublePtr _knob;
    double _before = 0.;
};
} // namespace

class ParticleSolverTest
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

    NodePtr primitive(GeoShapeEnum shape)
    {
        NodePtr node = add(PLUGINID_NATRON_GEOPRIMITIVE);

        if (node) {
            setChoice(node, kGeoPrimitiveParamType, (int)shape);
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

    static std::shared_ptr<GeoSolverEnd> solver(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<GeoSolverEnd>(node->getEffectInstance());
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

    std::vector<float> pullPositions(const NodePtr& node,
                                     double time)
    {
        GeoDetailConstPtr result;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, time, &result, &error)) << error;
        EXPECT_TRUE(result != NULL);

        return result ? positions(*result) : std::vector<float>();
    }

    U64 contentHash(const NodePtr& node,
                    double time)
    {
        GeoDetailConstPtr result;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, time, &result, &error)) << error;

        return result ? result->contentHash() : 0;
    }

    double fps()
    {
        return getApp()->getProjectFrameRate();
    }

    // A single cube point falling from rest under gravity: its y at frame, against the
    // integrator's discrete solution and against the exact fall within the integrator's error.
    void expectFall(GeoParticleIntegratorEnum integrator,
                    int substeps,
                    double frame)
    {
        NodePtr point = wrangle(primitive(eGeoShapeCube), "if (@ptnum != 0) { int r = removepoint(0, @ptnum); }");
        ASSERT_TRUE(point != NULL);
        const std::vector<float> start = pullPositions(point, kStartFrame);
        ASSERT_EQ(3u, start.size());

        NodePtr sim = particleSolver(point, "v@force = {0, -9.8, 0};");
        ASSERT_TRUE(sim != NULL);
        setInt(sim, kGeoSolverEndParamSubsteps, substeps);
        setChoice(sim, kParticleSolverEndParamIntegrator, (int)integrator);

        const std::vector<float> p = pullPositions(sim, frame);
        ASSERT_EQ(3u, p.size());
        ASSERT_GT(fps(), 0.);
        const double dt = 1. / (fps() * substeps);
        const int n = (int)((frame - kStartFrame) * substeps);
        const double t = n * dt;
        const double exact = start[1] + kGravity * t * t / 2.;

        EXPECT_NEAR(discreteY(integrator, start[1], kGravity, dt, n), p[1], 1e-3) << "substeps " << substeps;
        EXPECT_LE(std::fabs(p[1] - exact), std::fabs(kGravity) * t * dt / 2. + 1e-3) << "substeps " << substeps;
        EXPECT_FLOAT_EQ(start[0], p[0]);
        EXPECT_FLOAT_EQ(start[2], p[2]);
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(ParticleSolverTest, PluginIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_PARTICLESOLVERBEGIN, 1, "ParticleSolverBegin");
    expectNativeIdentity(PLUGINID_NATRON_PARTICLESOLVEREND, 1, "ParticleSolverEnd");
}

TEST_F(ParticleSolverTest, BeginHasNoMethodKnobAndFetchesPrevious)
{
    NodePtr begin = add(PLUGINID_NATRON_PARTICLESOLVERBEGIN);
    ASSERT_TRUE(begin != NULL);
    EXPECT_TRUE(begin->getKnobByName(kGeoSolverBeginParamMethod) == NULL);
    std::shared_ptr<GeoSolverBegin> effect = std::dynamic_pointer_cast<GeoSolverBegin>(begin->getEffectInstance());
    ASSERT_TRUE(effect != NULL);
    EXPECT_EQ(eGeoSolverBeginPrevFrame, effect->getMethod());

    NodePtr generic = add(PLUGINID_NATRON_GEOSOLVERBEGIN);
    ASSERT_TRUE(generic != NULL);
    EXPECT_TRUE(generic->getKnobByName(kGeoSolverBeginParamMethod) != NULL);

    // The point only keeps falling if each substep starts from the one before.
    NodePtr point = wrangle(primitive(eGeoShapeCube), "if (@ptnum != 0) { int r = removepoint(0, @ptnum); }");
    ASSERT_TRUE(point != NULL);
    const std::vector<float> start = pullPositions(point, kStartFrame);
    ASSERT_EQ(3u, start.size());
    NodePtr sim = particleSolver(point, "v@force = {0, -9.8, 0};");
    ASSERT_TRUE(sim != NULL);
    const std::vector<float> early = pullPositions(sim, kStartFrame + 5.);
    const std::vector<float> late = pullPositions(sim, kStartFrame + 10.);
    ASSERT_EQ(3u, early.size());
    ASSERT_EQ(3u, late.size());
    EXPECT_LT(early[1], start[1]);
    EXPECT_LT(late[1], early[1]);
}

TEST_F(ParticleSolverTest, InitialParticlesSeedStartFrame)
{
    NodePtr begin = add(PLUGINID_NATRON_PARTICLESOLVERBEGIN);
    ASSERT_TRUE(begin != NULL);
    EXPECT_EQ(1, begin->getNInputs());
    EXPECT_EQ(std::string("Initial Particles"), begin->getInputLabel(0));

    NodePtr cube = primitive(eGeoShapeCube);
    ASSERT_TRUE(cube != NULL);
    const std::vector<float> start = pullPositions(cube, kStartFrame);
    ASSERT_FALSE(start.empty());

    NodePtr sim = particleSolver(cube, "v@force = {0, -9.8, 0};");
    ASSERT_TRUE(sim != NULL);
    const std::vector<float> atStart = pullPositions(sim, kStartFrame);
    ASSERT_EQ(start.size(), atStart.size());
    for (std::size_t i = 0; i < start.size(); ++i) {
        EXPECT_FLOAT_EQ(start[i], atStart[i]) << i;
    }

    const std::vector<float> later = pullPositions(sim, kStartFrame + 4.);
    ASSERT_EQ(start.size(), later.size());
    for (std::size_t i = 1; i < start.size(); i += 3) {
        EXPECT_LT(later[i], start[i]) << i;
    }
}

TEST_F(ParticleSolverTest, SymplecticEulerFallsUnderGravityAtOneSubstep)
{
    expectFall(eGeoParticleIntegratorSymplecticEuler, 1, 25.);
}

TEST_F(ParticleSolverTest, SymplecticEulerFallsUnderGravityAtFourSubsteps)
{
    expectFall(eGeoParticleIntegratorSymplecticEuler, 4, 25.);
}

TEST_F(ParticleSolverTest, EulerFallsUnderGravityAtFourSubsteps)
{
    expectFall(eGeoParticleIntegratorEuler, 4, 25.);
}

TEST_F(ParticleSolverTest, ConstantAccelerationFallsUnderGravityAtFourSubsteps)
{
    expectFall(eGeoParticleIntegratorConstantAcceleration, 4, 25.);
}

TEST_F(ParticleSolverTest, SymplecticEulerIsTheDefaultIntegrator)
{
    NodePtr sim = add(PLUGINID_NATRON_PARTICLESOLVEREND);
    ASSERT_TRUE(sim != NULL);
    KnobChoicePtr integrator = std::dynamic_pointer_cast<KnobChoice>(sim->getKnobByName(kParticleSolverEndParamIntegrator));
    ASSERT_TRUE(integrator != NULL);
    EXPECT_EQ((int)eGeoParticleIntegratorSymplecticEuler, integrator->getValue());
}

TEST_F(ParticleSolverTest, ParticlesWithALifeOfOneSecondAreGoneAfterOneSecond)
{
    NodePtr source = wrangle(primitive(eGeoShapeCube), "f@life = 1;");
    ASSERT_TRUE(source != NULL);
    const std::size_t count = pullPositions(source, kStartFrame).size() / 3;
    ASSERT_GT(count, 0u);

    NodePtr sim = particleSolver(source, "v@force = {0, -9.8, 0};");
    ASSERT_TRUE(sim != NULL);
    ASSERT_GT(fps(), 2.);
    const double oneSecond = std::ceil(fps());

    EXPECT_EQ(count, pullPositions(sim, kStartFrame + oneSecond - 1.).size() / 3);
    EXPECT_EQ(0u, pullPositions(sim, kStartFrame + oneSecond + 1.).size() / 3);
}

TEST_F(ParticleSolverTest, OneAndEightThreadsGiveTheSameResult)
{
    NodePtr grid = primitive(eGeoShapeGrid);
    ASSERT_TRUE(grid != NULL);
    // Enough points for several pages, so the loops run in parallel at 8 threads.
    setInt(grid, kGeoPrimitiveParamGridRows, 60);
    setInt(grid, kGeoPrimitiveParamGridColumns, 60);
    NodePtr source = wrangle(grid, "f@life = 0.2 + 0.05 * (@ptnum % 7); f@mass = 1 + @ptnum % 3;");
    NodePtr sim = particleSolver(source, "v@force = {sin(@P.x * 3.7), -9.8, @ptnum % 5};");
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 3);
    U64 one = 0;
    U64 eight = 0;
    {
        AppTLS::ThreadBudgetScope budget(1);
        one = contentHash(sim, 8.);
    }
    solver(sim)->resetSimulation();
    {
        AppTLS::ThreadBudgetScope budget(8);
        eight = contentHash(sim, 8.);
    }
    EXPECT_NE(0u, one);
    EXPECT_EQ(one, eight);
}

TEST_F(ParticleSolverTest, ChangingTheFrameRateSolvesAgainWithTheNewStep)
{
    NodePtr point = wrangle(primitive(eGeoShapeCube), "if (@ptnum != 0) { int r = removepoint(0, @ptnum); }");
    ASSERT_TRUE(point != NULL);
    const std::vector<float> start = pullPositions(point, kStartFrame);
    ASSERT_EQ(3u, start.size());
    NodePtr sim = particleSolver(point, "v@force = {0, -9.8, 0};");
    ASSERT_TRUE(sim != NULL);
    const double frame = 13.;
    const int n = (int)(frame - kStartFrame);
    const double before = fps();
    ASSERT_GT(before, 0.);

    const std::vector<float> slow = pullPositions(sim, frame);
    ASSERT_EQ(3u, slow.size());
    EXPECT_NEAR(discreteY(eGeoParticleIntegratorSymplecticEuler, start[1], kGravity, 1. / before, n), slow[1], 1e-3);
    const U64 hash = sim->getEffectInstance()->getHash();

    FrameRateScope doubled(getApp(), 2. * before);
    ASSERT_TRUE(doubled.valid());
    ASSERT_DOUBLE_EQ(2. * before, fps());
    EXPECT_NE(hash, sim->getEffectInstance()->getHash());
    const std::vector<float> fast = pullPositions(sim, frame);
    ASSERT_EQ(3u, fast.size());
    EXPECT_NEAR(discreteY(eGeoParticleIntegratorSymplecticEuler, start[1], kGravity, 1. / (2. * before), n), fast[1], 1e-3);
}

// A disabled emitter passes the particles of its Particles input through, never the geometry its
// Source input would give birth from.
TEST_F(ParticleSolverTest, ADisabledEmitterPassesTheParticlesThrough)
{
    NodePtr point = wrangle(primitive(eGeoShapeCube), "if (@ptnum != 0) { int r = removepoint(0, @ptnum); }");
    NodePtr grid = primitive(eGeoShapeGrid);
    NodePtr begin = add(PLUGINID_NATRON_PARTICLESOLVERBEGIN);
    NodePtr emitter = add(PLUGINID_NATRON_PARTICLEEMIT);
    ASSERT_TRUE(point != NULL);
    ASSERT_TRUE(grid != NULL);
    ASSERT_TRUE(begin != NULL);
    ASSERT_TRUE(emitter != NULL);
    const std::vector<float> start = pullPositions(point, kStartFrame);
    ASSERT_EQ(3u, start.size());
    ASSERT_GT(pullPositions(grid, kStartFrame).size(), 3u);
    connectNodes(point, begin, 0, true);
    connectNodes(begin, emitter, 0, true);
    connectNodes(grid, emitter, 1, true);
    emitter->getDisabledKnob()->setValue(true);
    NodePtr forces = wrangle(emitter, "v@force = {0, -9.8, 0};");
    NodePtr sim = add(PLUGINID_NATRON_PARTICLESOLVEREND);
    ASSERT_TRUE(forces != NULL);
    ASSERT_TRUE(sim != NULL);
    connectNodes(forces, sim, 0, true);

    EXPECT_EQ(0, emitter->getPreferredInput());
    EXPECT_TRUE(emitter->getPreferredInputNode() == begin);
    ASSERT_GT(fps(), 0.);
    const double frame = kStartFrame + 3.;
    const std::vector<float> p = pullPositions(sim, frame);
    ASSERT_EQ(3u, p.size());
    EXPECT_NEAR(discreteY(eGeoParticleIntegratorSymplecticEuler, start[1], kGravity, 1. / fps(), (int)(frame - kStartFrame)), p[1], 1e-3);
    EXPECT_FLOAT_EQ(start[0], p[0]);
    EXPECT_FLOAT_EQ(start[2], p[2]);
}
