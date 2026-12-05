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
#include <set>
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
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Loop/GeoSolverBegin.h"
#include "Engine/Nodes/Loop/GeoSolverEnd.h"
#include "Engine/Nodes/Particles/ParticleSolverBegin.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/Nodes/Particles/PopSource.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kStartFrame = 1.;

std::vector<std::int32_t>
ids(const GeoDetail& detail)
{
    std::vector<std::int32_t> out;
    const GeoAttribute* id = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrId);

    if (!id) {
        return out;
    }
    detail.pointMap().forEachLive([&](GeoIndex,
                                      GeoOffset point) {
        out.push_back(id->get<std::int32_t>((std::size_t)point));
    });

    return out;
}

// A strip of quads in the XY plane from (0, 0) to (1, 1), cells wide, carrying a point
// attribute density = x^3.
GeoDetail
rampStrip(int cells)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)(2 * (cells + 1)));
    GeoAttributeDesc desc { "density", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false };
    GeoAttribute& density = b.addAttribute(eGeoAttribClassPoint, desc);

    for (int i = 0; i <= cells; ++i) {
        const double x = (double)i / cells;
        for (int j = 0; j < 2; ++j) {
            const GeoOffset p = first + 2 * i + j;
            b.setPointPosition(p, x, (double)j, 0.);
            density.set<float>((std::size_t)p, (float)(x * x * x));
        }
    }
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    for (int i = 0; i < cells; ++i) {
        const GeoOffset p = first + 2 * i;
        counts.push_back(4);
        corners.insert(corners.end(), { p, p + 2, p + 3, p + 1 });
    }
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);

    return b.finish();
}

PopSourceStep
firstStep()
{
    PopSourceStep step;
    step.frame = 1;
    step.substep = 0;
    step.seconds = 1.;
    step.emitter = 1;
    step.carryAttribute = std::string(kPopSourceDetailCarryPrefix) + "test";

    return step;
}
} // namespace

class PopSourceTest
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

    // An empty particle stream -> ParticleSolverBegin -> PopSource over a grid ->
    // ParticleSolverEnd. Returns the end; *pop is the PopSource.
    NodePtr birthSolver(NodePtr* pop)
    {
        NodePtr empty = wrangle(primitive(eGeoShapeCube), "int r = removepoint(0, @ptnum);");
        NodePtr grid = primitive(eGeoShapeGrid);
        NodePtr begin = add(PLUGINID_NATRON_PARTICLESOLVERBEGIN);
        NodePtr source = add(PLUGINID_NATRON_POPSOURCE);
        NodePtr end = add(PLUGINID_NATRON_PARTICLESOLVEREND);

        if (!empty || !grid || !begin || !source || !end) {
            return NodePtr();
        }
        connectNodes(empty, begin, 0, true);
        setChoice(begin, kGeoSolverBeginParamMethod, (int)eGeoSolverBeginPrevFrame);
        connectNodes(begin, source, 0, true);
        connectNodes(grid, source, 1, true);
        connectNodes(source, end, 0, true);
        *pop = source;

        return end;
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

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));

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

    std::vector<NodePtr> _nodes;
};

TEST_F(PopSourceTest, PluginIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_POPSOURCE, 1, "PopSource");
}

TEST_F(PopSourceTest, HundredPerSecondForOneSecondAtThreeSubstepsGivesBirthToExactlyHundred)
{
    NodePtr pop;
    NodePtr sim = birthSolver(&pop);
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 3);
    setDouble(pop, kPopSourceParamBirthRate, 100.);
    const double fps = getApp()->getProjectFrameRate();
    // One second must be a whole number of frames for the count to be checked at a frame.
    ASSERT_GT(fps, 0.);
    ASSERT_EQ(std::floor(fps), fps);

    const GeoDetailConstPtr detail = pull(sim, kStartFrame + fps);
    ASSERT_TRUE(detail != NULL);
    EXPECT_EQ((GeoIndex)100, detail->pointCount());
}

TEST_F(PopSourceTest, IdsAreUniqueAndStableAcrossAResetAndARerun)
{
    NodePtr pop;
    NodePtr sim = birthSolver(&pop);
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 2);
    setDouble(pop, kPopSourceParamBirthRate, 50.);
    setDouble(pop, kPopSourceParamLife, 0.1);

    const GeoDetailConstPtr first = pull(sim, kStartFrame + 8.);
    ASSERT_TRUE(first != NULL);
    const std::vector<std::int32_t> before = ids(*first);
    ASSERT_FALSE(before.empty());
    EXPECT_EQ(before.size(), std::set<std::int32_t>(before.begin(), before.end()).size());

    solver(sim)->resetSimulation();
    const GeoDetailConstPtr second = pull(sim, kStartFrame + 8.);
    ASSERT_TRUE(second != NULL);
    EXPECT_EQ(before, ids(*second));
    EXPECT_EQ(first->contentHash(), second->contentHash());
}

TEST_F(PopSourceTest, IdsAreNeverReusedAfterParticlesDie)
{
    GeoDetailBuilder particles;
    GeoDetailBuilder sourceBuilder;
    sourceBuilder.appendPoints(1);
    const GeoDetail source = sourceBuilder.finish();
    PopSourceParams params;
    params.emission = ePopSourceEmissionPoints;
    params.birthRate = 3.;
    PopSourceStep step = firstStep();
    std::string error;

    ASSERT_TRUE(popSourceBirth(particles, source, params, step, NULL, &error)) << error;
    const GeoIndex removed = particles.detail().pointCount();
    ASSERT_EQ((GeoIndex)3, removed);
    std::vector<GeoOffset> all;
    particles.detail().pointMap().forEachLive([&](GeoIndex,
                                                  GeoOffset point) {
        all.push_back(point);
    });
    particles.deletePoints(all);
    step.substep = 1;
    ASSERT_TRUE(popSourceBirth(particles, source, params, step, NULL, &error)) << error;
    const GeoDetail out = particles.finish();
    const std::vector<std::int32_t> after = ids(out);
    ASSERT_EQ(3u, after.size());
    for (std::int32_t id : after) {
        EXPECT_GE(id, 3);
    }
}

TEST_F(PopSourceTest, CurvesModePutsEveryParticleOnThePolyline)
{
    // An L-shaped polyline: (0, 0, 0) -> (2, 0, 0) -> (2, 1, 0).
    GeoDetailBuilder sourceBuilder;
    const GeoOffset first = sourceBuilder.appendPoints(3);
    sourceBuilder.setPointPosition(first, 0., 0., 0.);
    sourceBuilder.setPointPosition(first + 1, 2., 0., 0.);
    sourceBuilder.setPointPosition(first + 2, 2., 1., 0.);
    const GeoOffset corners[3] = { first, first + 1, first + 2 };
    sourceBuilder.appendPrimitive(eGeoPrimitivePolyline, std::span<const GeoOffset>(corners, 3));
    const GeoDetail source = sourceBuilder.finish();

    GeoDetailBuilder particles;
    PopSourceParams params;
    params.emission = ePopSourceEmissionCurves;
    params.birthRate = 300.;
    PopSourceResult result;
    std::string error;
    ASSERT_TRUE(popSourceBirth(particles, source, params, firstStep(), &result, &error)) << error;
    EXPECT_EQ((GeoIndex)300, result.born);

    const GeoDetail out = particles.finish();
    ASSERT_EQ((GeoIndex)300, out.pointCount());
    GeoIndex onLongSide = 0;
    out.pointMap().forEachLive([&](GeoIndex,
                                   GeoOffset point) {
        const std::array<double, 3> p = out.pointPosition(point);
        const bool onFirst = (std::fabs(p[1]) < 1e-5) && (p[0] >= -1e-5) && (p[0] <= 2. + 1e-5);
        const bool onSecond = (std::fabs(p[0] - 2.) < 1e-5) && (p[1] >= -1e-5) && (p[1] <= 1. + 1e-5);
        EXPECT_TRUE(onFirst || onSecond) << p[0] << " " << p[1] << " " << p[2];
        EXPECT_NEAR(0., p[2], 1e-6);
        if (onFirst && (p[0] < 2. - 1e-5)) {
            ++onLongSide;
        }
    });
    // Length-weighted: two thirds of the polyline's length is its first segment.
    EXPECT_NEAR(200., (double)onLongSide, 3.);
}

TEST_F(PopSourceTest, DensityAttributeRampPutsMostParticlesInItsHighHalf)
{
    const GeoDetail source = rampStrip(10);
    GeoDetailBuilder particles;
    PopSourceParams params;
    params.emission = ePopSourceEmissionSurface;
    params.birthRate = 2000.;
    params.densityAttribute = "density";
    std::string error;
    ASSERT_TRUE(popSourceBirth(particles, source, params, firstStep(), NULL, &error)) << error;

    const GeoDetail out = particles.finish();
    ASSERT_EQ((GeoIndex)2000, out.pointCount());
    GeoIndex high = 0;
    out.pointMap().forEachLive([&](GeoIndex,
                                   GeoOffset point) {
        if (out.pointPosition(point)[0] >= 0.5) {
            ++high;
        }
    });
    EXPECT_GE((double)high, 0.9 * 2000.);
}

TEST_F(PopSourceTest, MissingDensityAttributeIsAnErrorNamingIt)
{
    const GeoDetail source = rampStrip(2);
    GeoDetailBuilder particles;
    PopSourceParams params;
    params.densityAttribute = "nosuchattr";
    std::string error;

    EXPECT_FALSE(popSourceBirth(particles, source, params, firstStep(), NULL, &error));
    EXPECT_NE(std::string::npos, error.find("nosuchattr")) << error;
}

TEST_F(PopSourceTest, SurfaceWithoutPolygonsGivesNoBirthAndAMessage)
{
    GeoDetailBuilder sourceBuilder;
    sourceBuilder.appendPoints(4);
    const GeoDetail source = sourceBuilder.finish();
    GeoDetailBuilder particles;
    PopSourceParams params;
    params.emission = ePopSourceEmissionSurface;
    PopSourceResult result;
    std::string error;

    EXPECT_TRUE(popSourceBirth(particles, source, params, firstStep(), &result, &error)) << error;
    EXPECT_EQ((GeoIndex)0, result.born);
    EXPECT_FALSE(result.info.empty());
    EXPECT_EQ((GeoIndex)0, particles.detail().pointCount());
}

TEST_F(PopSourceTest, FractionalBirthsCarryOverBetweenSubsteps)
{
    GeoDetailBuilder sourceBuilder;
    sourceBuilder.appendPoints(1);
    const GeoDetail source = sourceBuilder.finish();
    GeoDetailBuilder particles;
    PopSourceParams params;
    params.emission = ePopSourceEmissionPoints;
    params.birthRate = 10.;
    PopSourceStep step = firstStep();
    step.seconds = 1. / 72.;
    std::string error;

    for (int k = 0; k < 72; ++k) {
        step.frame = 1 + k / 3;
        step.substep = k % 3;
        ASSERT_TRUE(popSourceBirth(particles, source, params, step, NULL, &error)) << error;
    }
    EXPECT_EQ((GeoIndex)10, particles.detail().pointCount());
}
