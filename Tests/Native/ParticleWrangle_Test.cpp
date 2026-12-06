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
#include <cstddef>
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
#include "Engine/Nodes/Particles/ParticleForce.h"
#include "Engine/Nodes/Particles/ParticleLoopBegin.h"
#include "Engine/Nodes/Particles/ParticleLoopEnd.h"
#include "Engine/Nodes/Particles/ParticleWrangle.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::array<double, 3> Vec3;

const double kStartFrame = 1.;

// The named float point attribute's first component of every live point, in point order.
std::vector<double>
scalars(const GeoDetail& detail,
        const char* name)
{
    std::vector<double> out;
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, name);

    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        out.push_back(a ? a->get<float>(std::size_t(offset)) : 0.);
    });

    return out;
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
} // namespace

class ParticleWrangleTest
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

    // A wrangle of pluginID on input, running snippet over points.
    NodePtr wrangle(const char* pluginID,
                    const NodePtr& input,
                    const std::string& snippet)
    {
        NodePtr node = add(pluginID);

        if (!node) {
            return node;
        }
        if (input) {
            connectNodes(input, node, 0, true);
        }
        setString(node, kGeoWrangleParamSnippet, snippet);
        if (std::string(pluginID) == PLUGINID_NATRON_GEOWRANGLE) {
            setChoice(node, kGeoWrangleParamRunOver, 0);
        }

        return node;
    }

    // The points of a cube with a velocity and a mass that vary by point.
    NodePtr particles()
    {
        NodePtr cube = add(PLUGINID_NATRON_GEOPRIMITIVE);

        if (!cube) {
            return cube;
        }
        setChoice(cube, kGeoPrimitiveParamType, (int)eGeoShapeCube);

        return wrangle(PLUGINID_NATRON_GEOWRANGLE, cube, "v@v = set(@ptnum, 1, -@ptnum * 0.5); f@mass = 1 + @ptnum % 3;");
    }

    // The first point of a cube, alone.
    NodePtr onePoint()
    {
        NodePtr cube = add(PLUGINID_NATRON_GEOPRIMITIVE);

        if (!cube) {
            return cube;
        }
        setChoice(cube, kGeoPrimitiveParamType, (int)eGeoShapeCube);

        return wrangle(PLUGINID_NATRON_GEOWRANGLE, cube, "if (@ptnum != 0) { int r = removepoint(0, @ptnum); }");
    }

    // source -> ParticleLoopBegin -> a body node of pluginID -> ParticleLoopEnd.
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
        if (std::string(pluginID) == PLUGINID_NATRON_GEOWRANGLE) {
            setChoice(force, kGeoWrangleParamRunOver, 0);
        }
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

    GeoDetailConstPtr pullDetail(const NodePtr& node,
                                 double time)
    {
        GeoDetailConstPtr result;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, time, &result, &error)) << error;
        EXPECT_TRUE(result != NULL);

        return result;
    }

    double fps()
    {
        return getApp()->getProjectFrameRate();
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(ParticleWrangleTest, PluginIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_PARTICLEWRANGLE, 1, "ParticleWrangle");
}

TEST_F(ParticleWrangleTest, StartsWithTheGravitySnippetAndHidesRunOver)
{
    NodePtr node = add(PLUGINID_NATRON_PARTICLEWRANGLE);
    ASSERT_TRUE(node != NULL);
    KnobStringPtr snippet = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kGeoWrangleParamSnippet));
    ASSERT_TRUE(snippet != NULL);
    EXPECT_EQ(std::string(kParticleWrangleDefaultSnippet), snippet->getValue());
    KnobIPtr runOver = node->getKnobByName(kGeoWrangleParamRunOver);
    ASSERT_TRUE(runOver != NULL);
    EXPECT_TRUE(runOver->getIsSecret());
    EXPECT_TRUE(node->getKnobByName(kGeoWrangleParamGroup) != NULL);
    EXPECT_TRUE(node->getKnobByName(kGeoWrangleParamCreateParameters) != NULL);
    EXPECT_EQ(2, node->getNInputs());
}

TEST_F(ParticleWrangleTest, GivesTheSameResultAsAGeoWrangleWithTheSameSnippet)
{
    NodePtr source = particles();
    ASSERT_TRUE(source != NULL);
    NodePtr second = add(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(second != NULL);
    setChoice(second, kGeoPrimitiveParamType, (int)eGeoShapeCube);
    const std::string snippet = "v@force += {0, -9.8, 0} * f@mass;\n"
                                "v@v *= 0.5;\n"
                                "vector q = @opinput1_P;\n"
                                "f@reach = distance(@P, q) + @TimeInc;";

    NodePtr wrangleNode = wrangle(PLUGINID_NATRON_PARTICLEWRANGLE, source, snippet);
    NodePtr geo = wrangle(PLUGINID_NATRON_GEOWRANGLE, source, snippet);
    ASSERT_TRUE(wrangleNode != NULL);
    ASSERT_TRUE(geo != NULL);
    connectNodes(second, wrangleNode, 1, true);
    connectNodes(second, geo, 1, true);

    const GeoDetailConstPtr a = pullDetail(wrangleNode, 3.);
    const GeoDetailConstPtr b = pullDetail(geo, 3.);
    ASSERT_TRUE(a != NULL);
    ASSERT_TRUE(b != NULL);
    EXPECT_EQ(b->contentHash(), a->contentHash());
    const std::vector<Vec3> force = vectors(*a, kGeoParticleAttrForce);
    ASSERT_FALSE(force.empty());
    EXPECT_FLOAT_EQ(-9.8f, (float)force[0][1]);
}

TEST_F(ParticleWrangleTest, RunsOverPointsWhateverRunOverHolds)
{
    NodePtr source = particles();
    ASSERT_TRUE(source != NULL);
    NodePtr wrangleNode = wrangle(PLUGINID_NATRON_PARTICLEWRANGLE, source, kParticleWrangleDefaultSnippet);
    ASSERT_TRUE(wrangleNode != NULL);
    setChoice(wrangleNode, kGeoWrangleParamRunOver, 1);

    const GeoDetailConstPtr result = pullDetail(wrangleNode, kStartFrame);
    ASSERT_TRUE(result != NULL);
    EXPECT_TRUE(result->findAttribute(eGeoAttribClassPrimitive, kGeoParticleAttrForce) == NULL);
    const std::vector<Vec3> force = vectors(*result, kGeoParticleAttrForce);
    ASSERT_FALSE(force.empty());
    for (std::size_t i = 0; i < force.size(); ++i) {
        EXPECT_FLOAT_EQ(-9.8f, (float)force[i][1]) << "point " << i;
    }
}

TEST_F(ParticleWrangleTest, TheDefaultSnippetFallsLikeParticleForceGravity)
{
    NodePtr point = onePoint();
    ASSERT_TRUE(point != NULL);

    NodePtr particleWrangle;
    NodePtr wrangled = particleLoop(point, PLUGINID_NATRON_PARTICLEWRANGLE, &particleWrangle);
    NodePtr particleForce;
    NodePtr forced = particleLoop(point, PLUGINID_NATRON_PARTICLEFORCE, &particleForce);
    ASSERT_TRUE(wrangled != NULL);
    ASSERT_TRUE(forced != NULL);
    setInt(wrangled, kGeoSolverEndParamSubsteps, 2);
    setInt(forced, kGeoSolverEndParamSubsteps, 2);

    const double frame = 13.;
    const GeoDetailConstPtr a = pullDetail(wrangled, frame);
    const GeoDetailConstPtr b = pullDetail(forced, frame);
    ASSERT_TRUE(a != NULL);
    ASSERT_TRUE(b != NULL);
    const std::vector<Vec3> pa = positions(*a);
    const std::vector<Vec3> pb = positions(*b);
    ASSERT_EQ(1u, pa.size());
    ASSERT_EQ(1u, pb.size());
    const GeoDetailConstPtr first = pullDetail(point, kStartFrame);
    ASSERT_TRUE(first != NULL);
    const std::vector<Vec3> start = positions(*first);
    ASSERT_EQ(1u, start.size());
    EXPECT_LT(pb[0][1], start[0][1] - 0.1);
    for (std::size_t c = 0; c < 3; ++c) {
        EXPECT_NEAR(pb[0][c], pa[0][c], 1e-6) << "component " << c;
    }
}

TEST_F(ParticleWrangleTest, TimeIncIsTheSubstepInSeconds)
{
    const double rate = fps();
    ASSERT_GT(rate, 0.);
    NodePtr point = onePoint();
    ASSERT_TRUE(point != NULL);

    for (int substeps = 1; substeps <= 4; substeps *= 2) {
        NodePtr body;
        NodePtr sim = particleLoop(point, PLUGINID_NATRON_PARTICLEWRANGLE, &body);
        ASSERT_TRUE(sim != NULL);
        setString(body, kGeoWrangleParamSnippet, "f@substepTime = @TimeInc;");
        setInt(sim, kGeoSolverEndParamSubsteps, substeps);
        const GeoDetailConstPtr result = pullDetail(sim, kStartFrame + 3.);
        ASSERT_TRUE(result != NULL);
        const std::vector<double> step = scalars(*result, "substepTime");
        ASSERT_EQ(1u, step.size());
        // loop.dt is 1 / substeps frames.
        EXPECT_NEAR(1. / (substeps * rate), step[0], 1e-8) << substeps << " substeps";
    }
}
