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
#include <functional>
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
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoOpenVDB.h"

#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoParticleVolume.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/Loop/GeoSolverBegin.h"
#include "Engine/Nodes/Loop/GeoSolverEnd.h"
#include "Engine/Nodes/Particles/ParticleEmit.h"
#include "Engine/Nodes/Particles/ParticleSolverBegin.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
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
// attribute density = f(x).
GeoDetail
densityStrip(int cells,
             double (*f)(double))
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
            density.set<float>((std::size_t)p, (float)f(x));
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

double
cubed(double x)
{
    return x * x * x;
}

GeoDetail
rampStrip(int cells)
{
    return densityStrip(cells, cubed);
}

// One point at (x, 0, 0) with a float attribute temp and an int attribute tag.
GeoDetailConstPtr
taggedPoint(double x,
            float temp,
            std::int32_t tag)
{
    GeoDetailBuilder b;
    const GeoOffset p = b.appendPoints(1);
    b.setPointPosition(p, x, 0., 0.);
    GeoAttributeDesc tempDesc { "temp", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false };
    b.addAttribute(eGeoAttribClassPoint, tempDesc).set<float>((std::size_t)p, temp);
    GeoAttributeDesc tagDesc { "tag", eGeoStorageInt32, 1, eGeoTypeInfoNone, false };
    b.addAttribute(eGeoAttribClassPoint, tagDesc).set<std::int32_t>((std::size_t)p, tag);

    return std::make_shared<const GeoDetail>(b.finish());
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

ParticleEmitStep
firstStep()
{
    ParticleEmitStep step;
    step.frame = 1;
    step.substep = 0;
    step.seconds = 1.;
    step.emitter = 1;
    step.carryAttribute = std::string(kParticleEmitDetailCarryPrefix) + "test";

    return step;
}
} // namespace

class ParticleEmitTest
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

    // An empty particle stream -> ParticleSolverBegin -> ParticleEmit over source, a grid by
    // default -> ParticleSolverEnd. Returns the end; *emitter is the ParticleEmit.
    NodePtr birthSolver(NodePtr* emitter,
                        NodePtr grid = NodePtr())
    {
        NodePtr empty = wrangle(primitive(eGeoShapeCube), "int r = removepoint(0, @ptnum);");
        if (!grid) {
            grid = primitive(eGeoShapeGrid);
        }
        NodePtr begin = add(PLUGINID_NATRON_PARTICLESOLVERBEGIN);
        NodePtr source = add(PLUGINID_NATRON_PARTICLEEMIT);
        NodePtr end = add(PLUGINID_NATRON_PARTICLESOLVEREND);

        if (!empty || !grid || !begin || !source || !end) {
            return NodePtr();
        }
        connectNodes(empty, begin, 0, true);
        connectNodes(begin, source, 0, true);
        connectNodes(grid, source, 1, true);
        connectNodes(source, end, 0, true);
        *emitter = source;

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

TEST_F(ParticleEmitTest, PluginIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_PARTICLEEMIT, 1, "ParticleEmit");
}

TEST_F(ParticleEmitTest, HundredPerSecondForOneSecondAtThreeSubstepsGivesBirthToExactlyHundred)
{
    NodePtr emitter;
    NodePtr sim = birthSolver(&emitter);
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 3);
    setDouble(emitter, kParticleEmitParamBirthRate, 100.);
    const double fps = getApp()->getProjectFrameRate();
    // One second must be a whole number of frames for the count to be checked at a frame.
    ASSERT_GT(fps, 0.);
    ASSERT_EQ(std::floor(fps), fps);

    const GeoDetailConstPtr detail = pull(sim, kStartFrame + fps);
    ASSERT_TRUE(detail != NULL);
    EXPECT_EQ((GeoIndex)100, detail->pointCount());
}

TEST_F(ParticleEmitTest, IdsAreUniqueAndStableAcrossAResetAndARerun)
{
    NodePtr emitter;
    NodePtr sim = birthSolver(&emitter);
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 2);
    setDouble(emitter, kParticleEmitParamBirthRate, 50.);
    setDouble(emitter, kParticleEmitParamLife, 0.1);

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

TEST_F(ParticleEmitTest, IdsAreNeverReusedAfterParticlesDie)
{
    GeoDetailBuilder particles;
    GeoDetailBuilder sourceBuilder;
    sourceBuilder.appendPoints(1);
    const GeoDetail source = sourceBuilder.finish();
    ParticleEmitParams params;
    params.emission = eParticleEmitEmissionPoints;
    params.birthRate = 3.;
    ParticleEmitStep step = firstStep();
    std::string error;

    ASSERT_TRUE(particleEmitBirth(particles, source, params, step, NULL, &error)) << error;
    const GeoIndex removed = particles.detail().pointCount();
    ASSERT_EQ((GeoIndex)3, removed);
    std::vector<GeoOffset> all;
    particles.detail().pointMap().forEachLive([&](GeoIndex,
                                                  GeoOffset point) {
        all.push_back(point);
    });
    particles.deletePoints(all);
    step.substep = 1;
    ASSERT_TRUE(particleEmitBirth(particles, source, params, step, NULL, &error)) << error;
    const GeoDetail out = particles.finish();
    const std::vector<std::int32_t> after = ids(out);
    ASSERT_EQ(3u, after.size());
    for (std::int32_t id : after) {
        EXPECT_GE(id, 3);
    }
}

TEST_F(ParticleEmitTest, CurvesModePutsEveryParticleOnThePolyline)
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
    ParticleEmitParams params;
    params.emission = eParticleEmitEmissionCurves;
    params.birthRate = 300.;
    ParticleEmitResult result;
    std::string error;
    ASSERT_TRUE(particleEmitBirth(particles, source, params, firstStep(), &result, &error)) << error;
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

TEST_F(ParticleEmitTest, DensityAttributeRampPutsMostParticlesInItsHighHalf)
{
    const GeoDetail source = rampStrip(10);
    GeoDetailBuilder particles;
    ParticleEmitParams params;
    params.emission = eParticleEmitEmissionSurface;
    params.birthRate = 2000.;
    params.densityAttribute = "density";
    std::string error;
    ASSERT_TRUE(particleEmitBirth(particles, source, params, firstStep(), NULL, &error)) << error;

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

TEST_F(ParticleEmitTest, MissingDensityAttributeIsAnErrorNamingIt)
{
    const GeoDetail source = rampStrip(2);
    GeoDetailBuilder particles;
    ParticleEmitParams params;
    params.densityAttribute = "nosuchattr";
    std::string error;

    EXPECT_FALSE(particleEmitBirth(particles, source, params, firstStep(), NULL, &error));
    EXPECT_NE(std::string::npos, error.find("nosuchattr")) << error;
}

TEST_F(ParticleEmitTest, SurfaceWithoutPolygonsGivesNoBirthAndAMessage)
{
    GeoDetailBuilder sourceBuilder;
    sourceBuilder.appendPoints(4);
    const GeoDetail source = sourceBuilder.finish();
    GeoDetailBuilder particles;
    ParticleEmitParams params;
    params.emission = eParticleEmitEmissionSurface;
    ParticleEmitResult result;
    std::string error;

    EXPECT_TRUE(particleEmitBirth(particles, source, params, firstStep(), &result, &error)) << error;
    EXPECT_EQ((GeoIndex)0, result.born);
    EXPECT_FALSE(result.info.empty());
    EXPECT_EQ((GeoIndex)0, particles.detail().pointCount());
}

TEST_F(ParticleEmitTest, FractionalBirthsCarryOverBetweenSubsteps)
{
    GeoDetailBuilder sourceBuilder;
    sourceBuilder.appendPoints(1);
    const GeoDetail source = sourceBuilder.finish();
    GeoDetailBuilder particles;
    ParticleEmitParams params;
    params.emission = eParticleEmitEmissionPoints;
    params.birthRate = 10.;
    ParticleEmitStep step = firstStep();
    step.seconds = 1. / 72.;
    std::string error;

    for (int k = 0; k < 72; ++k) {
        step.frame = 1 + k / 3;
        step.substep = k % 3;
        ASSERT_TRUE(particleEmitBirth(particles, source, params, step, NULL, &error)) << error;
    }
    EXPECT_EQ((GeoIndex)10, particles.detail().pointCount());
}

TEST_F(ParticleEmitTest, ImpulseCountGivesBirthToExactlyThatManyOnTheFirstSubstepOfEachFrame)
{
    GeoDetailBuilder sourceBuilder;
    sourceBuilder.appendPoints(1);
    const GeoDetail source = sourceBuilder.finish();
    GeoDetailBuilder particles;
    ParticleEmitParams params;
    params.emission = eParticleEmitEmissionPoints;
    params.birthRate = 0.;
    params.impulseCount = 7;
    ParticleEmitStep step = firstStep();
    step.seconds = 1. / 72.;
    std::string error;

    for (int frame = 1; frame <= 2; ++frame) {
        for (int substep = 0; substep < 3; ++substep) {
            step.frame = frame;
            step.substep = substep;
            ParticleEmitResult result;
            ASSERT_TRUE(particleEmitBirth(particles, source, params, step, &result, &error)) << error;
            EXPECT_EQ((GeoIndex)(substep == 0 ? 7 : 0), result.born) << "frame " << frame << " substep " << substep;
        }
    }
    EXPECT_EQ((GeoIndex)14, particles.detail().pointCount());
}

namespace {
double
negativeUpToHalf(double x)
{
    return (x <= 0.5) ? -1. : 1.;
}
} // namespace

TEST_F(ParticleEmitTest, NegativeDensityGivesNoBirthAtAPoint)
{
    GeoDetailBuilder sourceBuilder;
    const GeoOffset first = sourceBuilder.appendPoints(2);
    sourceBuilder.setPointPosition(first, 0., 0., 0.);
    sourceBuilder.setPointPosition(first + 1, 1., 0., 0.);
    GeoAttributeDesc desc { "density", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false };
    GeoAttribute& density = sourceBuilder.addAttribute(eGeoAttribClassPoint, desc);
    density.set<float>((std::size_t)first, -5.f);
    density.set<float>((std::size_t)(first + 1), 1.f);
    const GeoDetail source = sourceBuilder.finish();
    GeoDetailBuilder particles;
    ParticleEmitParams params;
    params.emission = eParticleEmitEmissionPoints;
    params.birthRate = 200.;
    params.densityAttribute = "density";
    std::string error;

    ASSERT_TRUE(particleEmitBirth(particles, source, params, firstStep(), NULL, &error)) << error;
    const GeoDetail out = particles.finish();
    ASSERT_EQ((GeoIndex)200, out.pointCount());
    out.pointMap().forEachLive([&](GeoIndex,
                                   GeoOffset point) {
        EXPECT_DOUBLE_EQ(1., out.pointPosition(point)[0]);
    });
}

TEST_F(ParticleEmitTest, NegativeDensityGivesNoBirthOnASurface)
{
    // Every corner up to x = 0.5 is negative, so the cells left of it weigh nothing, and the
    // cell right of it clamps its left corners to zero.
    const GeoDetail source = densityStrip(4, negativeUpToHalf);
    GeoDetailBuilder particles;
    ParticleEmitParams params;
    params.emission = eParticleEmitEmissionSurface;
    params.birthRate = 1000.;
    params.densityAttribute = "density";
    std::string error;

    ASSERT_TRUE(particleEmitBirth(particles, source, params, firstStep(), NULL, &error)) << error;
    const GeoDetail out = particles.finish();
    ASSERT_EQ((GeoIndex)1000, out.pointCount());
    out.pointMap().forEachLive([&](GeoIndex,
                                   GeoOffset point) {
        EXPECT_GE(out.pointPosition(point)[0], 0.5 - 1e-6);
    });
}

TEST_F(ParticleEmitTest, InterpolatedSourceTakesItsFloatAttributesFromTheSameBlendAsItsPositions)
{
    const GeoDetailConstPtr a = taggedPoint(0., 0.f, 1);
    const GeoDetailConstPtr b = taggedPoint(2., 4.f, 2);

    const GeoDetailConstPtr quarter = particleEmitInterpolate(a, b, 0.25);
    ASSERT_TRUE(quarter != NULL);
    ASSERT_EQ((GeoIndex)1, quarter->pointCount());
    const GeoAttribute* temp = quarter->findAttribute(eGeoAttribClassPoint, "temp");
    const GeoAttribute* tag = quarter->findAttribute(eGeoAttribClassPoint, "tag");
    ASSERT_TRUE(temp != NULL);
    ASSERT_TRUE(tag != NULL);
    EXPECT_NEAR(0.5, quarter->pointPosition(0)[0], 1e-6);
    EXPECT_FLOAT_EQ(1.f, temp->get<float>(0));
    EXPECT_EQ(1, tag->get<std::int32_t>(0));

    const GeoDetailConstPtr threeQuarters = particleEmitInterpolate(a, b, 0.75);
    ASSERT_TRUE(threeQuarters != NULL);
    const GeoAttribute* lateTemp = threeQuarters->findAttribute(eGeoAttribClassPoint, "temp");
    const GeoAttribute* lateTag = threeQuarters->findAttribute(eGeoAttribClassPoint, "tag");
    ASSERT_TRUE(lateTemp != NULL);
    ASSERT_TRUE(lateTag != NULL);
    EXPECT_NEAR(1.5, threeQuarters->pointPosition(0)[0], 1e-6);
    EXPECT_FLOAT_EQ(3.f, lateTemp->get<float>(0));
    EXPECT_EQ(2, lateTag->get<std::int32_t>(0));

    GeoDetailBuilder particles;
    ParticleEmitParams params;
    params.emission = eParticleEmitEmissionPoints;
    params.birthRate = 1.;
    params.inheritAttributes = "temp tag";
    std::string error;
    ASSERT_TRUE(particleEmitBirth(particles, *quarter, params, firstStep(), NULL, &error)) << error;
    const GeoDetail out = particles.finish();
    ASSERT_EQ((GeoIndex)1, out.pointCount());
    const GeoAttribute* bornTemp = out.findAttribute(eGeoAttribClassPoint, "temp");
    const GeoAttribute* bornTag = out.findAttribute(eGeoAttribClassPoint, "tag");
    ASSERT_TRUE(bornTemp != NULL);
    ASSERT_TRUE(bornTag != NULL);
    out.pointMap().forEachLive([&](GeoIndex,
                                   GeoOffset point) {
        EXPECT_NEAR(0.5, out.pointPosition(point)[0], 1e-6);
        EXPECT_FLOAT_EQ(1.f, bornTemp->get<float>((std::size_t)point));
        EXPECT_EQ(1, bornTag->get<std::int32_t>((std::size_t)point));
    });
}

TEST_F(ParticleEmitTest, SubstepBirthsFromAMovingSourceLandBetweenItsFramePositions)
{
    // One point at x = the frame: births between frames fall between whole x.
    NodePtr mover = wrangle(primitive(eGeoShapeCube), "if (@ptnum != 0) { int r = removepoint(0, @ptnum); } @P.x = @Frame; @P.y = 0.0; @P.z = 0.0;");
    ASSERT_TRUE(mover != NULL);
    NodePtr emitter;
    NodePtr sim = birthSolver(&emitter, mover);
    ASSERT_TRUE(sim != NULL);
    const double fps = getApp()->getProjectFrameRate();
    ASSERT_GT(fps, 0.);
    setInt(sim, kGeoSolverEndParamSubsteps, 4);
    setChoice(emitter, kParticleEmitParamEmissionType, (int)eParticleEmitEmissionPoints);
    // One birth per substep.
    setDouble(emitter, kParticleEmitParamBirthRate, 4. * fps);

    const GeoDetailConstPtr detail = pull(sim, kStartFrame + 3.);
    ASSERT_TRUE(detail != NULL);
    ASSERT_GT(detail->pointCount(), (GeoIndex)0);
    GeoIndex between = 0;
    detail->pointMap().forEachLive([&](GeoIndex,
                                       GeoOffset point) {
        const double x = detail->pointPosition(point)[0];
        EXPECT_GE(x, kStartFrame - 1. - 1e-6);
        EXPECT_LE(x, kStartFrame + 3. + 1e-6);
        if (std::fabs(x - std::round(x)) > 0.1) {
            ++between;
        }
    });
    EXPECT_GT(between, (GeoIndex)0);
}

TEST_F(ParticleEmitTest, ParticlesAlreadyThereGetNeutralValuesAndKeepReactingToForce)
{
    GeoDetailBuilder particles;
    const GeoOffset existing = particles.appendPoints(2);
    particles.setPointPosition(existing, 0., 0., 0.);
    particles.setPointPosition(existing + 1, 1., 0., 0.);

    // A source whose mass and pscale are doubles: the particles take them as floats.
    GeoDetailBuilder sourceBuilder;
    const GeoOffset sourcePoint = sourceBuilder.appendPoints(1);
    sourceBuilder.setPointPosition(sourcePoint, 5., 0., 0.);
    GeoAttributeDesc massDesc { kGeoParticleAttrMass, eGeoStorageFloat64, 1, eGeoTypeInfoNone, false };
    sourceBuilder.addAttribute(eGeoAttribClassPoint, massDesc).set<double>((std::size_t)sourcePoint, 2.);
    GeoAttributeDesc pscaleDesc { kGeoParticleAttrPscale, eGeoStorageFloat64, 1, eGeoTypeInfoNone, false };
    sourceBuilder.addAttribute(eGeoAttribClassPoint, pscaleDesc).set<double>((std::size_t)sourcePoint, 0.5);
    const GeoDetail source = sourceBuilder.finish();

    ParticleEmitParams params;
    params.emission = eParticleEmitEmissionPoints;
    params.birthRate = 1.;
    params.initialVelocity = { 0., 0., 0. };
    params.inheritAttributes = "mass pscale";
    std::string error;
    ASSERT_TRUE(particleEmitBirth(particles, source, params, firstStep(), NULL, &error)) << error;
    ASSERT_EQ((GeoIndex)3, particles.detail().pointCount());
    const std::size_t born = (std::size_t)(existing + 2);
    {
        const GeoAttribute* life = particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrLife);
        const GeoAttribute* mass = particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrMass);
        const GeoAttribute* pscale = particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrPscale);
        ASSERT_TRUE(life != NULL);
        ASSERT_TRUE(mass != NULL);
        ASSERT_TRUE(pscale != NULL);
        EXPECT_EQ(eGeoStorageFloat32, mass->storage());
        EXPECT_EQ(eGeoStorageFloat32, pscale->storage());
        for (int i = 0; i < 2; ++i) {
            const std::size_t offset = (std::size_t)(existing + i);
            EXPECT_TRUE(std::isinf(life->get<float>(offset)) && (life->get<float>(offset) > 0.f)) << i;
            EXPECT_FLOAT_EQ(1.f, mass->get<float>(offset)) << i;
            EXPECT_FLOAT_EQ(1.f, pscale->get<float>(offset)) << i;
        }
        EXPECT_FLOAT_EQ((float)params.life, life->get<float>(born));
        EXPECT_FLOAT_EQ(2.f, mass->get<float>(born));
        EXPECT_FLOAT_EQ(0.5f, pscale->get<float>(born));
    }

    // A force of -1 along y over one second.
    GeoAttribute* force = particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrForce);
    ASSERT_TRUE(force != NULL);
    const float down[3] = { 0.f, -1.f, 0.f };
    force->fill<float>(0, force->size(), std::span<const float>(down, 3));
    GeoParticles::step(particles, eGeoParticleIntegratorSymplecticEuler, 1.f);

    const GeoDetail out = particles.finish();
    ASSERT_EQ((GeoIndex)3, out.pointCount());
    const GeoAttribute* velocity = out.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrVelocity);
    ASSERT_TRUE(velocity != NULL);
    EXPECT_FLOAT_EQ(-1.f, velocity->get<float>((std::size_t)existing, 1));
    EXPECT_FLOAT_EQ(-1.f, velocity->get<float>((std::size_t)(existing + 1), 1));
    EXPECT_FLOAT_EQ(-0.5f, velocity->get<float>(born, 1));
}

TEST_F(ParticleEmitTest, ParticlesAlreadyInTheSolverSurviveAParticleEmitAndKeepFalling)
{
    NodePtr cubeNode = primitive(eGeoShapeCube);
    NodePtr grid = primitive(eGeoShapeGrid);
    NodePtr begin = add(PLUGINID_NATRON_PARTICLESOLVERBEGIN);
    NodePtr emitter = add(PLUGINID_NATRON_PARTICLEEMIT);
    ASSERT_TRUE(cubeNode != NULL);
    ASSERT_TRUE(grid != NULL);
    ASSERT_TRUE(begin != NULL);
    ASSERT_TRUE(emitter != NULL);
    connectNodes(cubeNode, begin, 0, true);
    connectNodes(begin, emitter, 0, true);
    connectNodes(grid, emitter, 1, true);
    NodePtr gravity = wrangle(emitter, "v@force += {0, -9.8, 0};");
    NodePtr end = add(PLUGINID_NATRON_PARTICLESOLVEREND);
    ASSERT_TRUE(gravity != NULL);
    ASSERT_TRUE(end != NULL);
    connectNodes(gravity, end, 0, true);

    const GeoDetailConstPtr start = pull(cubeNode, kStartFrame);
    ASSERT_TRUE(start != NULL);
    std::vector<double> startY;
    start->pointMap().forEachLive([&](GeoIndex,
                                      GeoOffset point) {
        startY.push_back(start->pointPosition(point)[1]);
    });
    ASSERT_FALSE(startY.empty());

    const GeoDetailConstPtr detail = pull(end, kStartFrame + 6.);
    ASSERT_TRUE(detail != NULL);
    const GeoAttribute* id = detail->findAttribute(eGeoAttribClassPoint, kGeoParticleAttrId);
    ASSERT_TRUE(id != NULL);
    std::size_t survivors = 0;
    detail->pointMap().forEachLive([&](GeoIndex,
                                       GeoOffset point) {
        const std::int32_t i = id->get<std::int32_t>((std::size_t)point);
        if ((i >= 0) && ((std::size_t)i < startY.size())) {
            ++survivors;
            // Six frames of gravity drop a particle by a third of a unit or so at 24 fps.
            EXPECT_LT(detail->pointPosition(point)[1], startY[(std::size_t)i] - 0.1) << "id " << i;
        }
    });
    EXPECT_EQ(startY.size(), survivors);
    EXPECT_GT((std::size_t)detail->pointCount(), startY.size());
}

TEST_F(ParticleEmitTest, ChangingTheFrameRateSolvesTheBirthsAgain)
{
    NodePtr emitter;
    NodePtr sim = birthSolver(&emitter);
    ASSERT_TRUE(sim != NULL);
    setDouble(emitter, kParticleEmitParamBirthRate, 96.);
    const double fps = getApp()->getProjectFrameRate();
    ASSERT_GT(fps, 0.);
    const double frames = 12.;

    const GeoDetailConstPtr slow = pull(sim, kStartFrame + frames);
    ASSERT_TRUE(slow != NULL);
    EXPECT_NEAR(96. * frames / fps, (double)slow->pointCount(), 1.);
    const U64 emitterHash = emitter->getEffectInstance()->getHash();
    const U64 simHash = sim->getEffectInstance()->getHash();

    FrameRateScope doubled(getApp(), 2. * fps);
    ASSERT_TRUE(doubled.valid());
    ASSERT_DOUBLE_EQ(2. * fps, getApp()->getProjectFrameRate());
    EXPECT_NE(emitterHash, emitter->getEffectInstance()->getHash());
    EXPECT_NE(simHash, sim->getEffectInstance()->getHash());
    const GeoDetailConstPtr fast = pull(sim, kStartFrame + frames);
    ASSERT_TRUE(fast != NULL);
    EXPECT_NEAR(96. * frames / (2. * fps), (double)fast->pointCount(), 1.);
}

TEST_F(ParticleEmitTest, APlanarStepGivesBirthWithZeroZ)
{
    // A triangle slanted in z, and a velocity with a z, both of which a planar step flattens.
    GeoDetailBuilder sourceBuilder;
    const GeoOffset first = sourceBuilder.appendPoints(3);
    sourceBuilder.setPointPosition(first, 0., 0., 0.);
    sourceBuilder.setPointPosition(first + 1, 1., 0., 1.);
    sourceBuilder.setPointPosition(first + 2, 0., 1., 2.);
    const GeoOffset corners[3] = { first, first + 1, first + 2 };
    sourceBuilder.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(corners, 3));
    const GeoDetail source = sourceBuilder.finish();

    ParticleEmitParams params;
    params.birthRate = 200.;
    params.initialVelocity = { 0., 0., 3. };
    params.velocityVariance = { 1., 1., 1. };
    params.pixelInitialVelocity = params.initialVelocity;
    params.pixelVelocityVariance = params.velocityVariance;
    for (bool planar : { false, true }) {
        GeoDetailBuilder particles;
        ParticleEmitStep step = firstStep();
        step.planar = planar;
        std::string error;
        ASSERT_TRUE(particleEmitBirth(particles, source, params, step, NULL, &error)) << error;
        const GeoDetail out = particles.finish();
        ASSERT_GT(out.pointCount(), (GeoIndex)0);
        const GeoAttribute* velocity = out.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrVelocity);
        ASSERT_TRUE(velocity != NULL);
        double largestZ = 0.;
        double largestVz = 0.;
        double largestVx = 0.;
        out.pointMap().forEachLive([&](GeoIndex,
                                       GeoOffset point) {
            largestZ = std::max(largestZ, std::fabs(out.pointPosition(point)[2]));
            largestVx = std::max(largestVx, std::fabs((double)velocity->get<float>((std::size_t)point, 0)));
            largestVz = std::max(largestVz, std::fabs((double)velocity->get<float>((std::size_t)point, 2)));
        });
        EXPECT_GT(largestVx, 0.) << planar;
        if (planar) {
            EXPECT_EQ(0., largestZ);
            EXPECT_EQ(0., largestVz);
        } else {
            EXPECT_GT(largestZ, 0.5);
            EXPECT_GT(largestVz, 1.);
        }
    }
}

TEST_F(ParticleEmitTest, AnAbortStopsTheBirths)
{
    GeoDetailBuilder sourceBuilder;
    sourceBuilder.appendPoints(1);
    const GeoDetail source = sourceBuilder.finish();
    ParticleEmitParams params;
    params.emission = eParticleEmitEmissionPoints;
    params.birthRate = 10000.;
    GeoDetailBuilder particles;
    std::string error;
    int asked = 0;
    const std::function<bool()> aborted = [&asked]() {
        ++asked;

        return true;
    };

    EXPECT_FALSE(particleEmitBirth(particles, source, params, firstStep(), NULL, &error, aborted));
    EXPECT_GT(asked, 0);
    EXPECT_NE(std::string::npos, error.find("aborted")) << error;
}

TEST_F(ParticleEmitTest, BirthsInATwoDimensionalSolverLieInThePlane)
{
    NodePtr emitter;
    // The default grid lies in the XZ plane, so births in 3D spread in z.
    NodePtr sim = birthSolver(&emitter);
    ASSERT_TRUE(sim != NULL);
    setDouble(emitter, kParticleEmitParamBirthRate, 200.);
    // The solver's step flattens every particle after the body, so the z the body sees is
    // recorded right after the births.
    NodePtr seen = wrangle(emitter, "f@bornz = abs(@P.z);");
    ASSERT_TRUE(seen != NULL);
    // birthSolver already wired the end to the ParticleEmit; the slot must be free to take the wrangle.
    disconnectNodes(emitter, sim, true);
    connectNodes(seen, sim, 0, true);
    const auto largestZ = [&]() {
        const GeoDetailConstPtr detail = pull(sim, kStartFrame + 3.);
        const GeoAttribute* bornz = detail ? detail->findAttribute(eGeoAttribClassPoint, "bornz") : nullptr;
        double largest = -1.;
        if (bornz) {
            detail->pointMap().forEachLive([&](GeoIndex,
                                               GeoOffset point) {
                largest = std::max(largest, (double)bornz->get<float>((std::size_t)point));
            });
        }

        return largest;
    };

    EXPECT_GT(largestZ(), 0.1);
    const U64 emitterHash = emitter->getEffectInstance()->getHash();
    setChoice(sim, kParticleSolverEndParamSpace, (int)eGeoParticleSpace2D);
    EXPECT_NE(emitterHash, emitter->getEffectInstance()->getHash());
    EXPECT_EQ(0., largestZ());
    setChoice(sim, kParticleSolverEndParamSpace, (int)eGeoParticleSpace3D);
    EXPECT_GT(largestZ(), 0.1);
}

TEST_F(ParticleEmitTest, NewbornsTakeThePscaleAndParticlesWithOneKeepIt)
{
    GeoDetailBuilder sourceBuilder;
    sourceBuilder.appendPoints(1);
    const GeoDetail source = sourceBuilder.finish();
    ParticleEmitParams params;
    params.emission = eParticleEmitEmissionPoints;
    params.birthRate = 1.;
    params.pscale = 0.25;

    GeoDetailBuilder particles;
    const GeoOffset existing = particles.appendPoints(1);
    GeoAttributeDesc pscaleDesc { kGeoParticleAttrPscale, eGeoStorageFloat32, 1, eGeoTypeInfoNone, false };
    particles.addAttribute(eGeoAttribClassPoint, pscaleDesc).set<float>((std::size_t)existing, 3.f);
    std::string error;
    ASSERT_TRUE(particleEmitBirth(particles, source, params, firstStep(), NULL, &error)) << error;
    const GeoDetail out = particles.finish();
    ASSERT_EQ((GeoIndex)2, out.pointCount());
    const GeoAttribute* pscale = out.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrPscale);
    ASSERT_TRUE(pscale != NULL);
    EXPECT_FLOAT_EQ(3.f, pscale->get<float>((std::size_t)existing));
    EXPECT_FLOAT_EQ(0.25f, pscale->get<float>((std::size_t)existing + 1));

    // Without a pscale on the stream, it is added with the knob's value for every particle.
    GeoDetailBuilder fresh;
    ASSERT_TRUE(particleEmitBirth(fresh, source, params, firstStep(), NULL, &error)) << error;
    const GeoDetail bornAlone = fresh.finish();
    const GeoAttribute* added = bornAlone.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrPscale);
    ASSERT_TRUE(added != NULL);
    EXPECT_EQ(eGeoStorageFloat32, added->storage());
    bornAlone.pointMap().forEachLive([&](GeoIndex,
                                         GeoOffset point) {
        EXPECT_FLOAT_EQ(0.25f, added->get<float>((std::size_t)point));
    });
}

// In a 2D solver pscale is a radius in pixels, so births there take Pixel Pscale instead.
TEST_F(ParticleEmitTest, BirthsInATwoDimensionalSolverTakeThePixelPscale)
{
    GeoDetailBuilder sourceBuilder;
    sourceBuilder.appendPoints(1);
    const GeoDetail source = sourceBuilder.finish();
    ParticleEmitParams params;
    params.emission = eParticleEmitEmissionPoints;
    params.birthRate = 1.;
    params.pscale = 0.25;
    params.pixelPscale = 6.;

    for (bool planar : { false, true }) {
        GeoDetailBuilder particles;
        ParticleEmitStep step = firstStep();
        step.planar = planar;
        std::string error;
        ASSERT_TRUE(particleEmitBirth(particles, source, params, step, NULL, &error)) << error;
        const GeoDetail out = particles.finish();
        ASSERT_EQ((GeoIndex)1, out.pointCount()) << planar;
        const GeoAttribute* pscale = out.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrPscale);
        ASSERT_TRUE(pscale != NULL);
        out.pointMap().forEachLive([&](GeoIndex,
                                       GeoOffset point) {
            EXPECT_FLOAT_EQ(planar ? 6.f : 0.25f, pscale->get<float>((std::size_t)point)) << planar;
        });
    }
}

TEST_F(ParticleEmitTest, PixelInitialVelocityIn2D)
{
    GeoDetailBuilder sourceBuilder;
    sourceBuilder.appendPoints(1);
    const GeoDetail source = sourceBuilder.finish();
    ParticleEmitParams params;
    params.emission = eParticleEmitEmissionPoints;
    params.birthRate = 1.;
    params.initialVelocity = { 1., 2., 0. };
    params.velocityVariance = { 0., 0., 0. };
    EXPECT_DOUBLE_EQ(0., params.pixelInitialVelocity[0]);
    EXPECT_DOUBLE_EQ(300., params.pixelInitialVelocity[1]);
    EXPECT_DOUBLE_EQ(0., params.pixelInitialVelocity[2]);
    EXPECT_DOUBLE_EQ(0., params.pixelVelocityVariance[0]);
    EXPECT_DOUBLE_EQ(0., params.pixelVelocityVariance[1]);

    for (bool planar : { false, true }) {
        GeoDetailBuilder particles;
        ParticleEmitStep step = firstStep();
        step.planar = planar;
        std::string error;
        ASSERT_TRUE(particleEmitBirth(particles, source, params, step, NULL, &error)) << error;
        const GeoDetail out = particles.finish();
        ASSERT_EQ((GeoIndex)1, out.pointCount()) << planar;
        const GeoAttribute* velocity = out.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrVelocity);
        ASSERT_TRUE(velocity != NULL);
        out.pointMap().forEachLive([&](GeoIndex,
                                       GeoOffset point) {
            EXPECT_FLOAT_EQ(planar ? 0.f : 1.f, velocity->get<float>((std::size_t)point, 0)) << planar;
            EXPECT_FLOAT_EQ(planar ? 300.f : 2.f, velocity->get<float>((std::size_t)point, 1)) << planar;
            EXPECT_FLOAT_EQ(0.f, velocity->get<float>((std::size_t)point, 2)) << planar;
        });
    }

    NodePtr emitter = add(PLUGINID_NATRON_PARTICLEEMIT);
    ASSERT_TRUE(emitter != NULL);
    KnobDoublePtr pixelVelocity = std::dynamic_pointer_cast<KnobDouble>(emitter->getKnobByName(kParticleEmitParamPixelInitialVelocity));
    KnobDoublePtr pixelVariance = std::dynamic_pointer_cast<KnobDouble>(emitter->getKnobByName(kParticleEmitParamPixelVelocityVariance));
    ASSERT_TRUE(pixelVelocity != NULL);
    ASSERT_TRUE(pixelVariance != NULL);
    EXPECT_EQ("Pixel Initial Velocity", pixelVelocity->getLabel());
    EXPECT_EQ("Pixel Velocity Variance", pixelVariance->getLabel());
    EXPECT_DOUBLE_EQ(300., pixelVelocity->getValue(1));
    EXPECT_DOUBLE_EQ(0., pixelVariance->getValue(1));
}

TEST_F(ParticleEmitTest, DefaultsMakeAVisibleFountain)
{
    NodePtr emitter = add(PLUGINID_NATRON_PARTICLEEMIT);
    ASSERT_TRUE(emitter != NULL);
    KnobDoublePtr birthRate = std::dynamic_pointer_cast<KnobDouble>(emitter->getKnobByName(kParticleEmitParamBirthRate));
    KnobDoublePtr initialVelocity = std::dynamic_pointer_cast<KnobDouble>(emitter->getKnobByName(kParticleEmitParamInitialVelocity));
    KnobDoublePtr pscale = std::dynamic_pointer_cast<KnobDouble>(emitter->getKnobByName(kParticleEmitParamPscale));
    ASSERT_TRUE(birthRate != NULL);
    ASSERT_TRUE(initialVelocity != NULL);
    KnobDoublePtr pixelPscale = std::dynamic_pointer_cast<KnobDouble>(emitter->getKnobByName(kParticleEmitParamPixelPscale));
    ASSERT_TRUE(pscale != NULL);
    ASSERT_TRUE(pixelPscale != NULL);
    EXPECT_EQ("Pscale", pscale->getLabel());
    EXPECT_EQ("Pixel Pscale", pixelPscale->getLabel());
    EXPECT_DOUBLE_EQ(5000., birthRate->getValue());
    EXPECT_DOUBLE_EQ(0., initialVelocity->getValue(0));
    EXPECT_GT(initialVelocity->getValue(1), 0.);
    EXPECT_DOUBLE_EQ(0., initialVelocity->getValue(2));
    EXPECT_DOUBLE_EQ(0.05, pscale->getValue());
    EXPECT_DOUBLE_EQ(2., pixelPscale->getValue());

    const ParticleEmitParams params = std::dynamic_pointer_cast<ParticleEmit>(emitter->getEffectInstance())->readParams(kStartFrame, ViewIdx(0));
    EXPECT_DOUBLE_EQ(0.05, params.pscale);
    EXPECT_DOUBLE_EQ(2., params.pixelPscale);
}

TEST_F(ParticleEmitTest, SourceThroughABeginWarns)
{
    NodePtr emitter;
    NodePtr sim = birthSolver(&emitter);
    ASSERT_TRUE(sim != NULL);
    NodePtr begin = emitter->getInput(0);
    ASSERT_TRUE(begin != NULL);
    NodePtr lifted = wrangle(begin, "@P.y += 1.0;");
    ASSERT_TRUE(lifted != NULL);
    disconnectNodes(emitter->getInput(1), emitter, true);
    connectNodes(lifted, emitter, 1, true);

    ASSERT_TRUE(pull(sim, kStartFrame + 3) != NULL);

    QString message;
    int type = 0;
    emitter->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromStdString(begin->getScriptName()))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("directly to Source"))) << message.toStdString();
    EXPECT_EQ(begin->getScriptName(), std::dynamic_pointer_cast<ParticleEmit>(emitter->getEffectInstance())->beginOnSource());

    // A rename changes no connection, yet the next warning names the Begin as it is now.
    begin->setScriptName("RenamedBegin");
    EXPECT_EQ(std::string("RenamedBegin"), std::dynamic_pointer_cast<ParticleEmit>(emitter->getEffectInstance())->beginOnSource());
    ASSERT_TRUE(pull(sim, kStartFrame + 4) != NULL);
    message.clear();
    emitter->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.contains(QString::fromUtf8("RenamedBegin"))) << message.toStdString();

    disconnectNodes(lifted, emitter, true);
    connectNodes(primitive(eGeoShapeGrid), emitter, 1, true);
    ASSERT_TRUE(pull(sim, kStartFrame + 5) != NULL);
    // getPersistentMessage appends, and a clear leaves the type of the message it removed.
    message.clear();
    emitter->getPersistentMessage(&message, &type, false);
    EXPECT_FALSE(message.contains(QString::fromUtf8("directly to Source"))) << message.toStdString();
    if (!message.isEmpty()) {
        EXPECT_NE((int)eMessageTypeWarning, type) << message.toStdString();
    }
    EXPECT_TRUE(std::dynamic_pointer_cast<ParticleEmit>(emitter->getEffectInstance())->beginOnSource().empty());
}

TEST_F(ParticleEmitTest, SourceThroughABeginInsideAGroupWarns)
{
    NodePtr emitter;
    NodePtr sim = birthSolver(&emitter);
    ASSERT_TRUE(sim != NULL);
    NodePtr begin = emitter->getInput(0);
    ASSERT_TRUE(begin != NULL);

    CreateNodeArgs groupArgs(PLUGINID_NATRON_GROUP, getApp()->getProject());
    groupArgs.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
    groupArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    NodePtr group = getApp()->createNode(groupArgs);
    ASSERT_TRUE(group != NULL);
    _nodes.push_back(group);
    NodeCollectionPtr collection = std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
    ASSERT_TRUE(collection != NULL);
    const auto inside = [&](const char* pluginID) {
        CreateNodeArgs args(pluginID, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);

        return getApp()->createNode(args);
    };
    NodePtr groupInput = inside(PLUGINID_NATRON_INPUT);
    NodePtr lift = inside(PLUGINID_NATRON_GEOWRANGLE);
    NodePtr groupOutput = inside(PLUGINID_NATRON_OUTPUT);
    ASSERT_TRUE(groupInput && lift && groupOutput);
    setString(lift, kGeoWrangleParamSnippet, "@P.y += 1.0;");
    ASSERT_TRUE(lift->connectInput(groupInput, 0));
    ASSERT_TRUE(groupOutput->connectInput(lift, 0));
    ASSERT_TRUE(group->connectInput(begin, 0));
    disconnectNodes(emitter->getInput(1), emitter, true);
    ASSERT_TRUE(emitter->connectInput(group, 1));

    EXPECT_EQ(begin->getScriptName(), std::dynamic_pointer_cast<ParticleEmit>(emitter->getEffectInstance())->beginOnSource());
}

TEST_F(ParticleEmitTest, SourceDirectDoesNotWarn)
{
    NodePtr emitter;
    NodePtr sim = birthSolver(&emitter);
    ASSERT_TRUE(sim != NULL);

    ASSERT_TRUE(pull(sim, kStartFrame + 3) != NULL);

    QString message;
    int type = 0;
    emitter->getPersistentMessage(&message, &type, false);
    EXPECT_NE((int)eMessageTypeWarning, type) << message.toStdString();
    EXPECT_TRUE(std::dynamic_pointer_cast<ParticleEmit>(emitter->getEffectInstance())->beginOnSource().empty());
}

TEST_F(ParticleEmitTest, SourceFromAnotherSolversOutputDoesNotWarn)
{
    NodePtr upstreamEmitter;
    NodePtr upstream = birthSolver(&upstreamEmitter);
    ASSERT_TRUE(upstream != NULL);
    NodePtr emitter;
    NodePtr sim = birthSolver(&emitter, upstream);
    ASSERT_TRUE(sim != NULL);

    ASSERT_TRUE(pull(sim, kStartFrame + 3) != NULL);

    QString message;
    int type = 0;
    emitter->getPersistentMessage(&message, &type, false);
    EXPECT_NE((int)eMessageTypeWarning, type) << message.toStdString();
    EXPECT_TRUE(std::dynamic_pointer_cast<ParticleEmit>(emitter->getEffectInstance())->beginOnSource().empty());
}

namespace {
openvdb::FloatGrid::Ptr
volumeSphere(double radius,
             double voxel)
{
    geoInitializeOpenVDB();

    return openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(float(radius), openvdb::Vec3f(0.f, 0.f, 0.f), float(voxel));
}

// Two fog boxes of 16 unit voxels a side: density 3 from x -0.5 to 15.5, density 1 from x 31.5 on.
openvdb::FloatGrid::Ptr
twoDensityFog()
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr fog = openvdb::FloatGrid::create(0.f);
    fog->setGridClass(openvdb::GRID_FOG_VOLUME);
    fog->fill(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(15, 15, 15)), 3.f, true);
    fog->fill(openvdb::CoordBBox(openvdb::Coord(32, 0, 0), openvdb::Coord(47, 15, 15)), 1.f, true);

    return fog;
}

GeoDetail
volumeSource(const GeoVDBGridBaseConstPtr& grid,
             const char* name)
{
    GeoDetailBuilder b;
    geoAppendVDB(b, grid, name);

    return b.finish();
}

ParticleEmitParams
volumeParams(double birthRate)
{
    ParticleEmitParams params;
    params.emission = eParticleEmitEmissionVolume;
    params.birthRate = birthRate;
    params.initialVelocity = { 0., 0., 0. };

    return params;
}

double
radiusOf(const std::array<double, 3>& p)
{
    return std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
}
} // namespace

TEST_F(ParticleEmitTest, VolumeSdfBirthsInside)
{
    const double radius = 1.;
    const double voxel = 0.05;
    const GeoDetail source = volumeSource(volumeSphere(radius, voxel), "surface");
    const ParticleEmitParams params = volumeParams(4000.);

    GeoDetailBuilder particles;
    ParticleEmitResult result;
    std::string error;
    ASSERT_TRUE(particleEmitBirth(particles, source, params, firstStep(), &result, &error)) << error;
    EXPECT_TRUE(result.info.empty()) << result.info;
    EXPECT_TRUE(result.warning.empty()) << result.warning;
    const GeoDetail out = particles.finish();
    ASSERT_EQ((GeoIndex)4000, out.pointCount());

    int core = 0;
    out.pointMap().forEachLive([&](GeoIndex,
                                   GeoOffset point) {
        const double r = radiusOf(out.pointPosition(point));
        EXPECT_LT(r, radius + voxel);
        if (r < 0.5 * radius) {
            ++core;
        }
    });
    // A uniform ball holds an eighth of its points within half its radius.
    EXPECT_NEAR(0.125, (double)core / 4000., 0.02);
}

TEST_F(ParticleEmitTest, VolumeFogBirthsFollowDensity)
{
    const GeoDetail source = volumeSource(twoDensityFog(), "density");
    const ParticleEmitParams params = volumeParams(20000.);

    GeoDetailBuilder particles;
    ParticleEmitResult result;
    std::string error;
    ASSERT_TRUE(particleEmitBirth(particles, source, params, firstStep(), &result, &error)) << error;
    EXPECT_TRUE(result.info.empty()) << result.info;
    const GeoDetail out = particles.finish();
    ASSERT_EQ((GeoIndex)20000, out.pointCount());

    int dense = 0;
    int thin = 0;
    out.pointMap().forEachLive([&](GeoIndex,
                                   GeoOffset point) {
        const double x = out.pointPosition(point)[0];
        if (x < 16.) {
            ++dense;
        } else if (x > 31.) {
            ++thin;
        }
    });
    EXPECT_EQ(20000, dense + thin);
    ASSERT_GT(thin, 0);
    EXPECT_NEAR(3., (double)dense / thin, 0.15);
}

TEST_F(ParticleEmitTest, PerUnitVolumeScalesWithVolume)
{
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr fog = openvdb::FloatGrid::create(0.f);
    fog->setGridClass(openvdb::GRID_FOG_VOLUME);
    fog->fill(openvdb::CoordBBox(openvdb::Coord(0, 0, 0), openvdb::Coord(9, 9, 9)), 1.f, true);
    const GeoDetail source = volumeSource(fog, "density");

    ParticleEmitParams params = volumeParams(2.);
    params.rateMode = eParticleEmitRatePerUnitVolume;
    for (double scale : { 1., 0.5 }) {
        params.densityScale = scale;
        GeoDetailBuilder particles;
        std::string error;
        ASSERT_TRUE(particleEmitBirth(particles, source, params, firstStep(), NULL, &error)) << error;
        EXPECT_NEAR(2. * 1000. * scale, (double)particles.finish().pointCount(), 1.) << scale;
    }

    params.rateMode = eParticleEmitRateTotal;
    params.densityScale = 0.5;
    {
        GeoDetailBuilder particles;
        std::string error;
        ASSERT_TRUE(particleEmitBirth(particles, source, params, firstStep(), NULL, &error)) << error;
        EXPECT_EQ((GeoIndex)2, particles.finish().pointCount());
    }

    openvdb::FloatGrid::Ptr shell = openvdb::FloatGrid::create(0.3f);
    shell->setGridClass(openvdb::GRID_LEVEL_SET);
    shell->tree().setValue(openvdb::Coord(0, 0, 0), 0.1f);
    const GeoDetail empty = volumeSource(shell, "surface");
    params.rateMode = eParticleEmitRatePerUnitVolume;
    GeoDetailBuilder particles;
    ParticleEmitResult result;
    std::string error;
    ASSERT_TRUE(particleEmitBirth(particles, empty, params, firstStep(), &result, &error)) << error;
    EXPECT_EQ((GeoIndex)0, particles.finish().pointCount());
    EXPECT_TRUE(error.empty()) << error;
}

TEST_F(ParticleEmitTest, VolumeWithNoGridIsInfo)
{
    const ParticleEmitParams params = volumeParams(100.);

    {
        GeoDetailBuilder b;
        const GeoOffset first = b.appendPoints(3);
        b.setPointPosition(first + 1, 1., 0., 0.);
        b.setPointPosition(first + 2, 0., 1., 0.);
        const GeoOffset corners[3] = { first, first + 1, first + 2 };
        b.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(corners, 3));
        geoInitializeOpenVDB();
        geoAppendVDB(b, GeoVDBGridBaseConstPtr(openvdb::Vec3SGrid::create()), "vel");
        const GeoDetail source = b.finish();

        GeoDetailBuilder particles;
        ParticleEmitResult result;
        std::string error;
        ASSERT_TRUE(particleEmitBirth(particles, source, params, firstStep(), &result, &error)) << error;
        EXPECT_EQ((GeoIndex)0, result.born);
        EXPECT_NE(std::string::npos, result.info.find("no float")) << result.info;
        EXPECT_NE(std::string::npos, result.warning.find("'vel'")) << result.warning;
    }
    {
        openvdb::FloatGrid::Ptr shell = openvdb::FloatGrid::create(0.3f);
        shell->setGridClass(openvdb::GRID_LEVEL_SET);
        shell->tree().setValue(openvdb::Coord(0, 0, 0), 0.1f);
        const GeoDetail source = volumeSource(shell, "surface");

        GeoDetailBuilder particles;
        ParticleEmitResult result;
        std::string error;
        ASSERT_TRUE(particleEmitBirth(particles, source, params, firstStep(), &result, &error)) << error;
        EXPECT_EQ((GeoIndex)0, result.born);
        EXPECT_NE(std::string::npos, result.info.find("no interior")) << result.info;
    }
    {
        geoInitializeOpenVDB();
        openvdb::FloatGrid::Ptr fog = openvdb::FloatGrid::create(0.f);
        fog->tree().setValue(openvdb::Coord(0, 0, 0), 0.f);
        const GeoDetail source = volumeSource(fog, "density");

        GeoDetailBuilder particles;
        ParticleEmitResult result;
        std::string error;
        ASSERT_TRUE(particleEmitBirth(particles, source, params, firstStep(), &result, &error)) << error;
        EXPECT_EQ((GeoIndex)0, result.born);
        EXPECT_NE(std::string::npos, result.info.find("zero total density")) << result.info;
    }
    {
        ParticleEmitParams sdfOnly = params;
        sdfOnly.volumeMode = eParticleEmitVolumeInsideSdf;
        const GeoDetail source = volumeSource(twoDensityFog(), "density");

        GeoDetailBuilder particles;
        ParticleEmitResult result;
        std::string error;
        ASSERT_TRUE(particleEmitBirth(particles, source, sdfOnly, firstStep(), &result, &error)) << error;
        EXPECT_EQ((GeoIndex)0, result.born);
        EXPECT_NE(std::string::npos, result.info.find("level set")) << result.info;
    }
}

TEST_F(ParticleEmitTest, AVolumeTooLargeToSumIsNoVolume)
{
    geoInitializeOpenVDB();
    // Each voxel's volume is finite, their sum is not.
    openvdb::FloatGrid::Ptr huge = openvdb::FloatGrid::create(0.3f);
    huge->setGridClass(openvdb::GRID_LEVEL_SET);
    huge->setTransform(openvdb::math::Transform::createLinearTransform(5e102));
    huge->tree().setValue(openvdb::Coord(0, 0, 0), -0.1f);
    huge->tree().setValue(openvdb::Coord(100, 0, 0), -0.1f);
    const GeoDetail source = volumeSource(huge, "surface");
    const ParticleEmitParams params = volumeParams(100.);

    GeoDetailBuilder particles;
    ParticleEmitResult result;
    std::string error;
    ASSERT_TRUE(particleEmitBirth(particles, source, params, firstStep(), &result, &error)) << error;
    EXPECT_EQ((GeoIndex)0, result.born);
    EXPECT_EQ((GeoIndex)0, particles.finish().pointCount());
    EXPECT_NE(std::string::npos, result.info.find("no interior")) << result.info;
}

TEST_F(ParticleEmitTest, VolumeIn2DIsPlanar)
{
    const GeoDetail source = volumeSource(volumeSphere(1., 0.1), "surface");
    ParticleEmitParams params = volumeParams(500.);
    params.initialVelocity = { 0., 0., 2. };

    GeoDetailBuilder particles;
    ParticleEmitStep step = firstStep();
    step.planar = true;
    std::string error;
    ASSERT_TRUE(particleEmitBirth(particles, source, params, step, NULL, &error)) << error;
    const GeoDetail out = particles.finish();
    ASSERT_EQ((GeoIndex)500, out.pointCount());
    const GeoAttribute* velocity = out.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrVelocity);
    ASSERT_TRUE(velocity != NULL);

    double largestX = 0.;
    out.pointMap().forEachLive([&](GeoIndex,
                                   GeoOffset point) {
        const std::array<double, 3> p = out.pointPosition(point);
        EXPECT_EQ(0., p[2]);
        EXPECT_EQ(0.f, velocity->get<float>((std::size_t)point, 2));
        largestX = std::max(largestX, std::fabs(p[0]));
    });
    EXPECT_GT(largestX, 0.5);
}

TEST_F(ParticleEmitTest, VolumeBirthsMatchInGpuPlan)
{
    NodePtr sphere = primitive(eGeoShapeSphere);
    NodePtr vdb = add(PLUGINID_NATRON_VDBFROMPOLYGONS);
    NodePtr emitter = add(PLUGINID_NATRON_PARTICLEEMIT);
    ASSERT_TRUE(sphere != NULL);
    ASSERT_TRUE(vdb != NULL);
    ASSERT_TRUE(emitter != NULL);
    connectNodes(sphere, vdb, 0, true);
    setDouble(vdb, kVDBFromPolygonsParamVoxelSize, 0.05);
    connectNodes(vdb, emitter, 1, true);
    setChoice(emitter, kParticleEmitParamEmissionType, (int)eParticleEmitEmissionVolume);
    setDouble(emitter, kParticleEmitParamBirthRate, 2000.);

    const GeoDetailConstPtr rendered = pull(emitter, kStartFrame);
    ASSERT_TRUE(rendered != NULL);
    ASSERT_GT(rendered->pointCount(), (GeoIndex)0);

    const std::shared_ptr<ParticleEmit> effect = std::dynamic_pointer_cast<ParticleEmit>(emitter->getEffectInstance());
    ASSERT_TRUE(effect != NULL);
    GeoDetailBuilder particles;
    std::string error;
    {
        ParallelRenderArgsSetter frameRenderArgs(kStartFrame,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 AbortableRenderInfo::create(true, 0),
                                                 emitter,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());
        ParticleGpuEmitArgs args;
        args.time = kStartFrame;
        args.view = ViewIdx(0);
        args.byPassCache = true;
        ASSERT_TRUE(effect->gpuEmit(particles, args, &error)) << error;
    }
    const GeoDetail emitted = particles.finish();
    ASSERT_EQ(rendered->pointCount(), emitted.pointCount());

    std::vector<std::array<double, 3>> a;
    std::vector<std::array<double, 3>> b;
    rendered->pointMap().forEachLive([&](GeoIndex,
                                         GeoOffset point) {
        a.push_back(rendered->pointPosition(point));
    });
    emitted.pointMap().forEachLive([&](GeoIndex,
                                       GeoOffset point) {
        b.push_back(emitted.pointPosition(point));
    });
    ASSERT_EQ(a.size(), b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        for (int c = 0; c < 3; ++c) {
            EXPECT_EQ(a[i][c], b[i][c]) << i;
        }
    }
}

TEST_F(ParticleEmitTest, AnEmptySourceGivesNoBirthAndAnInfoInTheGpuPlan)
{
    NodePtr emitter = add(PLUGINID_NATRON_PARTICLEEMIT);
    ASSERT_TRUE(emitter != NULL);
    const std::shared_ptr<ParticleEmit> effect = std::dynamic_pointer_cast<ParticleEmit>(emitter->getEffectInstance());
    ASSERT_TRUE(effect != NULL);

    const GeoDetailConstPtr rendered = pull(emitter, kStartFrame);
    ASSERT_TRUE(rendered != NULL);
    EXPECT_EQ((GeoIndex)0, rendered->pointCount());

    GeoDetailBuilder particles;
    std::unique_ptr<ParticleGpuBirths> births;
    std::string error;
    {
        ParallelRenderArgsSetter frameRenderArgs(kStartFrame,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 AbortableRenderInfo::create(true, 0),
                                                 emitter,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());
        ParticleGpuEmitArgs args;
        args.time = kStartFrame;
        args.view = ViewIdx(0);
        args.byPassCache = true;
        ASSERT_TRUE(effect->gpuBirths(args, &births, &error)) << error;
        EXPECT_TRUE(!births);
        ASSERT_TRUE(effect->gpuEmit(particles, args, &error)) << error;
    }
    EXPECT_EQ((GeoIndex)0, particles.detail().pointCount());

    QString message;
    int type = 0;
    emitter->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeInfo, type) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("Source"))) << message.toStdString();
}

TEST_F(ParticleEmitTest, ALoopWithAnEmptySourceSolvesWithoutError)
{
    NodePtr emitter;
    NodePtr sim = birthSolver(&emitter);
    ASSERT_TRUE(sim != NULL);
    disconnectNodes(emitter->getInput(1), emitter, true);

    for (int frame = 2; frame <= 4; ++frame) {
        const GeoDetailConstPtr detail = pull(sim, (double)frame);
        ASSERT_TRUE(detail != NULL) << frame;
        EXPECT_EQ((GeoIndex)0, detail->pointCount()) << frame;
    }
    QString message;
    int type = 0;
    emitter->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeInfo, type) << message.toStdString();
}
