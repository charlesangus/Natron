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
#include "Engine/Nodes/Particles/ParticleKill.h"
#include "Engine/Nodes/Particles/ParticleSolverBegin.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kStartFrame = 1.;

// P.x = point number, so a point is named by its position; age = point number.
const char kLine[] = "@P.x = @ptnum; @P.y = 0; @P.z = 0; f@age = @ptnum; f@life = 1000; "
                     "if (@ptnum % 3 == 0) { setpointgroup(0, \"thirds\", @ptnum, 1); }";

// The x of every live point, in point order.
std::vector<int>
xs(const GeoDetail& detail)
{
    std::vector<int> out;
    const GeoAttribute& p = detail.position();

    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        out.push_back((int)(p.get<float>(std::size_t(offset), 0) + 0.5f));
    });

    return out;
}

// The x of every live point whose dead is set.
std::vector<int>
deadXs(const GeoDetail& detail)
{
    std::vector<int> out;
    const GeoAttribute& p = detail.position();
    const GeoAttribute* dead = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrDead);

    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        if (dead && (dead->get<std::int32_t>(std::size_t(offset)) != 0)) {
            out.push_back((int)(p.get<float>(std::size_t(offset), 0) + 0.5f));
        }
    });

    return out;
}

std::vector<int>
range(int first,
      int last)
{
    std::vector<int> out;

    for (int i = first; i <= last; ++i) {
        out.push_back(i);
    }

    return out;
}
} // namespace

class ParticleKillTest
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

    // A cube's eight points, positioned and given an age and a group by kLine.
    NodePtr points()
    {
        NodePtr cube = add(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr node = add(PLUGINID_NATRON_GEOWRANGLE);

        if (!cube || !node) {
            return NodePtr();
        }
        setChoice(cube, kGeoPrimitiveParamType, (int)eGeoShapeCube);
        // One face per side puts a point on each of the eight corners and none elsewhere.
        for (int axis = 0; axis < 3; ++axis) {
            setInt(cube, kGeoPrimitiveParamCubeSubdivisions, 1, axis);
        }
        connectNodes(cube, node, 0, true);
        setString(node, kGeoWrangleParamSnippet, kLine);
        setChoice(node, kGeoWrangleParamRunOver, 0);

        return node;
    }

    NodePtr kill(const NodePtr& input,
                 ParticleKillModeEnum mode)
    {
        NodePtr node = add(PLUGINID_NATRON_PARTICLEKILL);

        if (node) {
            if (input) {
                connectNodes(input, node, 0, true);
            }
            setChoice(node, kParticleKillParamMode, (int)mode);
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

    static void setInt(const NodePtr& node,
                       const char* name,
                       int value,
                       int dimension = 0)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value, ViewSpec::all(), dimension);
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

    static void setBox(const NodePtr& node,
                       double centerX,
                       double sizeX)
    {
        setChoice(node, kParticleKillParamShape, eParticleKillShapeBox);
        setDouble(node, kParticleKillParamCenter, centerX, 0);
        setDouble(node, kParticleKillParamCenter, 0., 1);
        setDouble(node, kParticleKillParamCenter, 0., 2);
        setDouble(node, kParticleKillParamSize, sizeX, 0);
        setDouble(node, kParticleKillParamSize, 1., 1);
        setDouble(node, kParticleKillParamSize, 1., 2);
    }

    static void setComparison(const NodePtr& node,
                              const char* attribute,
                              int op,
                              double value)
    {
        setString(node, kParticleKillParamAttribute, attribute);
        setChoice(node, kParticleKillParamOperator, op);
        setDouble(node, kParticleKillParamValue, value);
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

    std::vector<int> killed(const NodePtr& node)
    {
        GeoDetailConstPtr result;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, kStartFrame, &result, &error)) << error;
        EXPECT_TRUE(result != NULL);

        return result ? deadXs(*result) : std::vector<int>();
    }

    std::vector<int> survivors(const NodePtr& node,
                               double time)
    {
        GeoDetailConstPtr result;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, time, &result, &error)) << error;
        EXPECT_TRUE(result != NULL);

        return result ? xs(*result) : std::vector<int>();
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(ParticleKillTest, PluginIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_PARTICLEKILL, 1, "ParticleKill");
}

TEST_F(ParticleKillTest, NothingIsKilledBeforeAnyNodeMarksIt)
{
    NodePtr source = points();
    ASSERT_TRUE(source != NULL);

    EXPECT_EQ(range(0, 7), survivors(source, kStartFrame));
    EXPECT_TRUE(killed(source).empty());
}

TEST_F(ParticleKillTest, ABoxRegionKillsExactlyThePointsInsideIt)
{
    NodePtr node = kill(points(), eParticleKillModeRegion);
    ASSERT_TRUE(node != NULL);
    setBox(node, 3., 2.5);

    EXPECT_EQ(range(2, 4), killed(node));
    // Marking leaves the points where they are for the solver to remove.
    EXPECT_EQ(range(0, 7), survivors(node, kStartFrame));
}

TEST_F(ParticleKillTest, InvertKillsThePointsOutsideTheBox)
{
    NodePtr node = kill(points(), eParticleKillModeRegion);
    ASSERT_TRUE(node != NULL);
    setBox(node, 3., 2.5);
    setBool(node, kParticleKillParamInvert, true);

    std::vector<int> outside = range(0, 1);
    const std::vector<int> high = range(5, 7);
    outside.insert(outside.end(), high.begin(), high.end());
    EXPECT_EQ(outside, killed(node));
}

TEST_F(ParticleKillTest, ASphereRegionKillsThePointsWithinItsRadius)
{
    NodePtr node = kill(points(), eParticleKillModeRegion);
    ASSERT_TRUE(node != NULL);
    setChoice(node, kParticleKillParamShape, eParticleKillShapeSphere);
    setDouble(node, kParticleKillParamRadius, 2.5);

    EXPECT_EQ(range(0, 2), killed(node));
}

TEST_F(ParticleKillTest, AnAgeComparisonKillsThePointsItIsTrueFor)
{
    NodePtr older = kill(points(), eParticleKillModeAttribute);
    ASSERT_TRUE(older != NULL);
    setComparison(older, "age", 3, 5.);
    EXPECT_EQ(range(5, 7), killed(older));

    NodePtr younger = kill(points(), eParticleKillModeAttribute);
    ASSERT_TRUE(younger != NULL);
    setComparison(younger, "age", 0, 2.);
    EXPECT_EQ(range(0, 1), killed(younger));

    NodePtr exactly = kill(points(), eParticleKillModeAttribute);
    ASSERT_TRUE(exactly != NULL);
    setComparison(exactly, "age", 4, 3.);
    EXPECT_EQ(std::vector<int>(1, 3), killed(exactly));

    NodePtr others = kill(points(), eParticleKillModeAttribute);
    ASSERT_TRUE(others != NULL);
    setComparison(others, "age", 5, 3.);
    std::vector<int> all = range(0, 2);
    const std::vector<int> rest = range(4, 7);
    all.insert(all.end(), rest.begin(), rest.end());
    EXPECT_EQ(all, killed(others));
}

TEST_F(ParticleKillTest, TheInitialComparisonIsAgeAtLeastOne)
{
    NodePtr node = kill(points(), eParticleKillModeAttribute);
    ASSERT_TRUE(node != NULL);

    // The points are aged 0 to 7.
    EXPECT_EQ(range(1, 7), killed(node));
}

TEST_F(ParticleKillTest, ADefaultParticleKillKillsNothing)
{
    NodePtr node = add(PLUGINID_NATRON_PARTICLEKILL);
    ASSERT_TRUE(node != NULL);
    connectNodes(points(), node, 0, true);

    EXPECT_TRUE(killed(node).empty());

    setBool(node, kParticleKillParamInvert, true);
    EXPECT_TRUE(killed(node).empty());
}

TEST_F(ParticleKillTest, AVectorComponentCanBeCompared)
{
    NodePtr node = kill(points(), eParticleKillModeAttribute);
    ASSERT_TRUE(node != NULL);
    setComparison(node, "P.x", 2, 5.5);

    EXPECT_EQ(range(6, 7), killed(node));
}

TEST_F(ParticleKillTest, AnAbsentAttributeIsAnError)
{
    NodePtr node = kill(points(), eParticleKillModeAttribute);
    ASSERT_TRUE(node != NULL);
    setComparison(node, "nothere", 2, 0.);

    GeoDetailConstPtr result;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, pull(node, kStartFrame, &result, &error));
}

TEST_F(ParticleKillTest, AGroupModeKillsTheGroup)
{
    NodePtr node = kill(points(), eParticleKillModeGroup);
    ASSERT_TRUE(node != NULL);
    setString(node, kParticleKillParamGroup, "thirds");

    std::vector<int> expected;
    expected.push_back(0);
    expected.push_back(3);
    expected.push_back(6);
    EXPECT_EQ(expected, killed(node));

    NodePtr rest = kill(points(), eParticleKillModeGroup);
    ASSERT_TRUE(rest != NULL);
    setString(rest, kParticleKillParamGroup, "thirds");
    setBool(rest, kParticleKillParamInvert, true);
    EXPECT_EQ(5u, killed(rest).size());
}

TEST_F(ParticleKillTest, ChainedKillsAddUp)
{
    NodePtr box = kill(points(), eParticleKillModeRegion);
    ASSERT_TRUE(box != NULL);
    setBox(box, 3., 2.5);
    NodePtr old = kill(box, eParticleKillModeAttribute);
    ASSERT_TRUE(old != NULL);
    setComparison(old, "age", 3, 6.);

    EXPECT_EQ(5u, killed(old).size());
}

TEST_F(ParticleKillTest, ASolverRemovesTheKilledParticlesAfterTheSubstep)
{
    NodePtr source = points();
    NodePtr begin = add(PLUGINID_NATRON_PARTICLESOLVERBEGIN);
    ASSERT_TRUE(source != NULL);
    ASSERT_TRUE(begin != NULL);
    connectNodes(source, begin, 0, true);
    NodePtr node = kill(begin, eParticleKillModeRegion);
    NodePtr end = add(PLUGINID_NATRON_PARTICLESOLVEREND);
    ASSERT_TRUE(node != NULL);
    ASSERT_TRUE(end != NULL);
    setBox(node, 3., 2.5);
    connectNodes(node, end, 0, true);

    std::vector<int> expected = range(0, 1);
    const std::vector<int> high = range(5, 7);
    expected.insert(expected.end(), high.begin(), high.end());
    EXPECT_EQ(expected, survivors(end, kStartFrame + 1.));
}

TEST_F(ParticleKillTest, PixelSizeIn2D)
{
    NodePtr source = points();
    NodePtr begin = add(PLUGINID_NATRON_PARTICLESOLVERBEGIN);
    ASSERT_TRUE(source != NULL);
    ASSERT_TRUE(begin != NULL);
    connectNodes(source, begin, 0, true);
    NodePtr node = kill(begin, eParticleKillModeRegion);
    NodePtr end = add(PLUGINID_NATRON_PARTICLESOLVEREND);
    ASSERT_TRUE(node != NULL);
    ASSERT_TRUE(end != NULL);
    connectNodes(node, end, 0, true);

    KnobDoublePtr pixelSize = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kParticleKillParamPixelSize));
    KnobDoublePtr pixelRadius = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kParticleKillParamPixelRadius));
    ASSERT_TRUE(pixelSize != NULL);
    ASSERT_TRUE(pixelRadius != NULL);
    EXPECT_EQ("Pixel Size", pixelSize->getLabel());
    EXPECT_EQ("Pixel Radius", pixelRadius->getLabel());
    EXPECT_DOUBLE_EQ(100., pixelSize->getValue(0));
    EXPECT_DOUBLE_EQ(100., pixelSize->getValue(1));
    EXPECT_DOUBLE_EQ(1., pixelSize->getValue(2));
    EXPECT_DOUBLE_EQ(100., pixelRadius->getValue());
    KnobDoublePtr pixelCenter = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kParticleKillParamPixelCenter));
    ASSERT_TRUE(pixelCenter != NULL);
    EXPECT_EQ("Pixel Center", pixelCenter->getLabel());
    EXPECT_DOUBLE_EQ(0., pixelCenter->getValue(0));

    // A box at x = 3, 2.5 wide in 3D and 5.5 wide in 2D.
    setBox(node, 3., 2.5);
    setDouble(node, kParticleKillParamPixelCenter, 3., 0);
    setDouble(node, kParticleKillParamPixelSize, 5.5, 0);
    setDouble(node, kParticleKillParamPixelSize, 1., 1);
    setDouble(node, kParticleKillParamPixelSize, 1., 2);
    std::vector<int> outsideNarrow = range(0, 1);
    const std::vector<int> highNarrow = range(5, 7);
    outsideNarrow.insert(outsideNarrow.end(), highNarrow.begin(), highNarrow.end());
    EXPECT_EQ(outsideNarrow, survivors(end, kStartFrame + 1.));

    const U64 hash = node->getEffectInstance()->getHash();
    setChoice(end, kParticleSolverEndParamSpace, (int)eGeoParticleSpace2D);
    EXPECT_NE(hash, node->getEffectInstance()->getHash());
    const std::vector<int> outsideWide = { 0, 6, 7 };
    EXPECT_EQ(outsideWide, survivors(end, kStartFrame + 1.));

    // A sphere at the origin, of radius 1.5 in 3D and 3.5 in 2D.
    setChoice(node, kParticleKillParamShape, eParticleKillShapeSphere);
    setDouble(node, kParticleKillParamCenter, 0., 0);
    setDouble(node, kParticleKillParamPixelCenter, 0., 0);
    setDouble(node, kParticleKillParamRadius, 1.5);
    setDouble(node, kParticleKillParamPixelRadius, 3.5);
    EXPECT_EQ(range(4, 7), survivors(end, kStartFrame + 1.));
    setChoice(end, kParticleSolverEndParamSpace, (int)eGeoParticleSpace3D);
    EXPECT_EQ(range(2, 7), survivors(end, kStartFrame + 1.));
}
