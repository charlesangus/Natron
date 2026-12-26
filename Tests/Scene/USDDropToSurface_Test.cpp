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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneDrop.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneRayCaster.h"
#include "Engine/Nodes/Scene/USDDropToSurface.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const std::size_t kCubeCount = 10;
const int kInsideInstances = 100;

double
groundHeight(double x,
             double z)
{
    return 0.6 * std::sin(0.7 * x) * std::cos(0.5 * z) + 0.05 * x;
}

// A 21 x 21 vertex grid over [-10, 10] in x and z, displaced by groundHeight().
std::string
groundMesh()
{
    std::ostringstream points;
    std::ostringstream counts;
    std::ostringstream indices;
    points.precision(9);
    const int n = 21;
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const double x = -10. + i;
            const double z = -10. + j;
            points << ((i + j == 0) ? "" : ", ") << "(" << x << ", " << groundHeight(x, z) << ", " << z << ")";
        }
    }
    for (int j = 0; j + 1 < n; ++j) {
        for (int i = 0; i + 1 < n; ++i) {
            const bool first = (i + j == 0);
            const int a = j * n + i;
            counts << (first ? "" : ", ") << 4;
            indices << (first ? "" : ", ") << a << ", " << a + n << ", " << a + n + 1 << ", " << a + 1;
        }
    }

    return "    def Mesh \"Ground\"\n    {\n"
           "        int[] faceVertexCounts = ["
        + counts.str() + "]\n        int[] faceVertexIndices = [" + indices.str() + "]\n        point3f[] points = [" + points.str()
        + "]\n        uniform token subdivisionScheme = \"none\"\n    }\n";
}

std::string
unitCube(const std::string& name,
         const PXR_NS::GfVec3d& at,
         const std::string& indent)
{
    std::ostringstream text;
    text.precision(9);
    text << indent << "def Cube \"" << name << "\"\n"
         << indent << "{\n"
         << indent << "    double size = 1\n"
         << indent << "    float3[] extent = [(-0.5, -0.5, -0.5), (0.5, 0.5, 0.5)]\n"
         << indent << "    double3 xformOp:translate = (" << at[0] << ", " << at[1] << ", " << at[2] << ")\n"
         << indent << "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
         << indent << "}\n";

    return text.str();
}

PXR_NS::GfVec3d
cubePosition(std::size_t i)
{
    return PXR_NS::GfVec3d(-8. + 1.7 * i, 5., ((int)(i % 3) - 1) * 3.);
}

// Ten unit cubes above the ground, plus outside more that are beyond its edge.
std::string
cubesScene(std::size_t outside = 0)
{
    std::string props;
    for (std::size_t i = 0; i < kCubeCount; ++i) {
        props += unitCube("Cube_" + std::to_string(i), cubePosition(i), "        ");
    }
    for (std::size_t i = 0; i < outside; ++i) {
        props += unitCube("Outside_" + std::to_string(i), PXR_NS::GfVec3d(50. + 2. * i, 5., 0.), "        ");
    }

    return "def Xform \"World\"\n{\n" + groundMesh()
        + "    def Xform \"Marker\"\n    {\n    }\n"
          "    def Xform \"Props\"\n    {\n"
        + props + "    }\n}\n";
}

PXR_NS::GfVec3d
instancePosition(int i)
{
    if (i >= kInsideInstances) {
        return PXR_NS::GfVec3d(50. + 2. * (i - kInsideInstances), 5., 0.);
    }

    return PXR_NS::GfVec3d(-8.5 + 1.9 * (i % 10), 4. + 0.1 * (i / 10), -9. + 2. * (i / 10));
}

std::string
positionsOf(int count,
            double shift)
{
    std::ostringstream text;
    text.precision(9);
    for (int i = 0; i < count; ++i) {
        const PXR_NS::GfVec3d p = instancePosition(i);
        text << ((i == 0) ? "" : ", ") << "(" << p[0] + shift << ", " << p[1] + 2. * shift << ", " << p[2] << ")";
    }

    return text.str();
}

/**
 * 100 instances of a unit cube above the ground and outside more beyond its edge. Animated
 * positions are sampled at frames 1 and 3, the second 0.6 along x and 1.2 higher, so that they
 * land at another height at each frame.
 **/
std::string
instancerScene(int outside = 0,
               bool animated = false)
{
    const int count = kInsideInstances + outside;
    std::ostringstream protoIndices;
    for (int i = 0; i < count; ++i) {
        protoIndices << ((i == 0) ? "" : ", ") << 0;
    }

    return "def Xform \"World\"\n{\n" + groundMesh()
        + "    def PointInstancer \"inst\"\n    {\n"
          "        rel prototypes = </World/Protos/Box>\n"
          "        int[] protoIndices = ["
        + protoIndices.str() + "]\n"
        + (animated ? "        point3f[] positions.timeSamples = {\n            1: [" + positionsOf(count, 0.) + "],\n            3: [" + positionsOf(count, 0.6) + "],\n        }\n"
                    : "        point3f[] positions = [" + positionsOf(count, 0.) + "]\n")
        + "    }\n"
          "    def Scope \"Protos\"\n    {\n"
        + unitCube("Box", PXR_NS::GfVec3d(0., 0., 0.), "        ") + "    }\n}\n";
}

// A one-quad mesh through four corners, as a prim of a World child list.
std::string
quadMesh(const std::string& name,
         const PXR_NS::GfVec3d (&corners)[4])
{
    std::ostringstream text;
    text.precision(9);
    text << "    def Mesh \"" << name << "\"\n    {\n"
         << "        int[] faceVertexCounts = [4]\n"
         << "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
         << "        point3f[] points = [";
    for (int i = 0; i < 4; ++i) {
        text << ((i == 0) ? "" : ", ") << "(" << corners[i][0] << ", " << corners[i][1] << ", " << corners[i][2] << ")";
    }
    text << "]\n        uniform token subdivisionScheme = \"none\"\n    }\n";

    return text.str();
}

// A flat square at height y covering [-half, half] in x and z.
std::string
flatMesh(const std::string& name,
         double y,
         double half)
{
    const PXR_NS::GfVec3d corners[4] = {
        PXR_NS::GfVec3d(-half, y, -half),
        PXR_NS::GfVec3d(-half, y, half),
        PXR_NS::GfVec3d(half, y, half),
        PXR_NS::GfVec3d(half, y, -half),
    };

    return quadMesh(name, corners);
}

// The ground mesh, raised by 2 between frames 1 and 3.
std::string
risingGroundMesh()
{
    std::string ground = groundMesh();
    const std::string last = "        uniform token subdivisionScheme = \"none\"\n";
    const std::size_t at = ground.find(last);
    EXPECT_NE(std::string::npos, at);
    if (at != std::string::npos) {
        ground.insert(at,
                      "        double3 xformOp:translate.timeSamples = {\n            1: (0, 0, 0),\n            3: (0, 2, 0),\n        }\n"
                      "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n");
    }

    return ground;
}

// The ground's height under (x, z), cast on the composed mesh itself.
double
castGround(const SceneRayCaster& caster,
           double x,
           double z)
{
    SceneRayCaster::Ray ray;
    ray.origin = PXR_NS::GfVec3d(x, 100., z);
    ray.direction = PXR_NS::GfVec3d(0., -1., 0.);
    SceneRayCaster::Filter filter;
    filter.include.push_back(PXR_NS::SdfPath("/World/Ground"));
    const SceneRayCaster::Hit hit = caster.intersect(ray, filter);
    EXPECT_TRUE(hit.isHit()) << x << ", " << z;

    return hit.isHit() ? hit.point[1] : 0.;
}

// How far the bottom of a unit cube placed by world sits above the ground; negative is sunk.
double
clearance(const SceneRayCaster& caster,
          const PXR_NS::GfMatrix4d& world)
{
    double lowest = std::numeric_limits<double>::infinity();
    const PXR_NS::GfVec3d samples[] = {
        PXR_NS::GfVec3d(-0.5, -0.5, -0.5),
        PXR_NS::GfVec3d(0.5, -0.5, -0.5),
        PXR_NS::GfVec3d(-0.5, -0.5, 0.5),
        PXR_NS::GfVec3d(0.5, -0.5, 0.5),
        PXR_NS::GfVec3d(0., -0.5, 0.),
    };
    for (const PXR_NS::GfVec3d& sample : samples) {
        const PXR_NS::GfVec3d p = world.Transform(sample);
        lowest = std::min(lowest, p[1] - castGround(caster, p[0], p[2]));
    }

    return lowest;
}

PXR_NS::GfMatrix4d
worldOf(const PXR_NS::UsdStageRefPtr& stage,
        const std::string& path,
        double time = 1.)
{
    PXR_NS::UsdGeomXformCache xforms((PXR_NS::UsdTimeCode(time)));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
    EXPECT_TRUE(bool(prim)) << path;

    return prim ? xforms.GetLocalToWorldTransform(prim) : PXR_NS::GfMatrix4d(1.);
}

// The names of the transform ops the layer authors on path.
std::vector<std::string>
authoredOps(const PXR_NS::SdfLayerHandle& layer,
            const std::string& path)
{
    std::vector<std::string> ops;
    const PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(PXR_NS::SdfPath(path));
    if (!spec) {
        return ops;
    }
    for (const PXR_NS::SdfPropertySpecHandle& property : spec->GetProperties()) {
        if (property->GetName().rfind("xformOp:transform:", 0) == 0) {
            ops.push_back(property->GetName());
        }
    }

    return ops;
}
} // anonymous namespace

class USDDropToSurfaceTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        std::error_code ignored;
        for (const std::filesystem::path& file : _files) {
            std::filesystem::remove(file, ignored);
        }

        BaseTest::TearDown();
    }

    NodePtr readUsda(const std::string& body)
    {
        static std::atomic<int> counter(0);
        const std::filesystem::path path = std::filesystem::temp_directory_path()
            / ("usd_drop_to_surface_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".usda");
        {
            std::ofstream file(path);
            file << "#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n"
                 << body;
        }
        _files.push_back(path);
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(node));
        if (node) {
            KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(node->getKnobByName(kUSDReadParamFile));
            EXPECT_TRUE(bool(file));
            if (file) {
                file->setValue(path.string());
            }
        }

        return node;
    }

    static void setString(const NodePtr& node,
                          const char* name,
                          const std::string& value)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));
        EXPECT_TRUE(bool(knob)) << name;
        if (knob) {
            knob->setValue(value);
        }
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));
        EXPECT_TRUE(bool(knob)) << name;
        if (knob) {
            knob->setValue(value);
        }
    }

    NodePtr dropNode(const NodePtr& input,
                     const std::string& pattern)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDDROPTOSURFACE));
        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        setString(node, kUSDDropToSurfaceParamPrimPattern, pattern);
        EXPECT_TRUE(node->connectInput(input, 0));

        return node;
    }

    // A transform appended to path, moving it by (0, rise, 0).
    NodePtr moveNode(const NodePtr& input,
                     const std::string& path,
                     double rise)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        setString(node, kUSDEditTransformParamPrimPattern, path);
        setRise(node, rise);
        EXPECT_TRUE(node->connectInput(input, 0));

        return node;
    }

    static void setRise(const NodePtr& move,
                        double rise)
    {
        KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(move->getKnobByName(kSceneParamTranslate));
        EXPECT_TRUE(bool(translate));
        if (translate) {
            translate->setValue(rise, ViewSpec::all(), 1);
        }
    }

    void setProjectRange(int first,
                         int last)
    {
        KnobIntPtr range = std::dynamic_pointer_cast<KnobInt>(getApp()->getProject()->getKnobByName("frameRange"));
        ASSERT_TRUE(bool(range));
        range->setValue(first, ViewSpec::all(), 0);
        range->setValue(last, ViewSpec::all(), 1);
    }

    // The composed output of node, and the layer it authors when layer is set.
    static PXR_NS::UsdStageRefPtr composed(const NodePtr& node,
                                           PXR_NS::SdfLayerRefPtr* layer = nullptr)
    {
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;
        if (layer) {
            const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(payload);
            *layer = layers.empty() ? PXR_NS::SdfLayerRefPtr() : layers.back().layer;
        }
        const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        EXPECT_TRUE(bool(stage));

        return stage;
    }

    // Every cube rests on the ground, neither sunk nor floating.
    static void expectCubesLanded(const PXR_NS::UsdStageRefPtr& stage,
                                  double time = 1.)
    {
        const std::shared_ptr<const SceneRayCaster> caster = SceneRayCaster::get(stage, PXR_NS::UsdTimeCode(time), eSceneCollisionPurposeDefault);
        ASSERT_TRUE(bool(caster));
        for (std::size_t i = 0; i < kCubeCount; ++i) {
            const std::string path = "/World/Props/Cube_" + std::to_string(i);
            EXPECT_NEAR(0., clearance(*caster, worldOf(stage, path, time)), 1e-3) << path;
        }
    }

    // Every instance below kInsideInstances rests on the ground.
    static void expectInstancesLanded(const PXR_NS::UsdStageRefPtr& stage,
                                      double time = 1.)
    {
        const std::shared_ptr<const SceneRayCaster> caster = SceneRayCaster::get(stage, PXR_NS::UsdTimeCode(time), eSceneCollisionPurposeDefault);
        ASSERT_TRUE(bool(caster));
        const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
        ASSERT_TRUE(bool(instancer));
        PXR_NS::VtMatrix4dArray transforms;
        ASSERT_TRUE(instancer.ComputeInstanceTransformsAtTime(&transforms, PXR_NS::UsdTimeCode(time), PXR_NS::UsdTimeCode(time),
                                                              PXR_NS::UsdGeomPointInstancer::IncludeProtoXform,
                                                              PXR_NS::UsdGeomPointInstancer::IgnoreMask));
        ASSERT_GE(transforms.size(), (std::size_t)kInsideInstances);
        for (int i = 0; i < kInsideInstances; ++i) {
            EXPECT_NEAR(0., clearance(*caster, transforms[i]), 1e-3) << "instance " << i << " at " << time;
        }
    }

private:
    std::vector<std::filesystem::path> _files;
};

TEST_F(USDDropToSurfaceTest, KnobsAreNamedAfterTheirLabelsWithTheirDefaults)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDDROPTOSURFACE));
    ASSERT_TRUE(bool(node));
    const std::pair<const char*, const char*> knobs[] = {
        { kUSDDropToSurfaceParamPrimPattern, "Prim Pattern" },
        { kUSDDropToSurfaceParamCollisionPattern, "Collision Pattern" },
        { kUSDDropToSurfaceParamCollisionPurpose, "Collision Purpose" },
        { kUSDDropToSurfaceParamDirection, "Direction" },
        { kUSDDropToSurfaceParamCustomDirection, "Custom Direction" },
        { kUSDDropToSurfaceParamContact, "Contact" },
        { kUSDDropToSurfaceParamAlignToNormal, "Align To Normal" },
        { kUSDDropToSurfaceParamUpAxis, "Up Axis" },
        { kUSDDropToSurfaceParamAlignAmount, "Align Amount" },
        { kUSDDropToSurfaceParamOffset, "Offset" },
        { kUSDDropToSurfaceParamSearchFromAbove, "Search From Above" },
        { kUSDDropToSurfaceParamMaxDistance, "Max Distance" },
        { kUSDDropToSurfaceParamMissAction, "Miss Action" },
    };
    for (const std::pair<const char*, const char*>& knob : knobs) {
        const KnobIPtr found = node->getKnobByName(knob.first);
        EXPECT_TRUE(bool(found)) << knob.first;
        if (found) {
            EXPECT_EQ(std::string(knob.second), found->getLabel()) << knob.first;
        }
    }
    const auto choice = [&node](const char* name) {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));
        EXPECT_TRUE(bool(knob)) << name;

        return knob ? knob->getValue() : -1;
    };
    const auto real = [&node](const char* name,
                              int dimension) {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
        EXPECT_TRUE(bool(knob)) << name;

        return knob ? knob->getValue(dimension) : -100.;
    };
    const auto boolean = [&node](const char* name) {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(name));
        EXPECT_TRUE(bool(knob)) << name;

        return knob && knob->getValue();
    };
    KnobStringPtr collision = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kUSDDropToSurfaceParamCollisionPattern));
    ASSERT_TRUE(bool(collision));
    EXPECT_EQ(std::string("//*"), collision->getValue());
    EXPECT_EQ((int)USDDropToSurface::eCollisionPurposeDefault, choice(kUSDDropToSurfaceParamCollisionPurpose));
    EXPECT_EQ(0, choice(kUSDDropToSurfaceParamDirection));
    EXPECT_EQ(0., real(kUSDDropToSurfaceParamCustomDirection, 0));
    EXPECT_EQ(-1., real(kUSDDropToSurfaceParamCustomDirection, 1));
    EXPECT_EQ(0., real(kUSDDropToSurfaceParamCustomDirection, 2));
    EXPECT_EQ(0, choice(kUSDDropToSurfaceParamContact));
    EXPECT_FALSE(boolean(kUSDDropToSurfaceParamAlignToNormal));
    EXPECT_EQ((int)USDDropToSurface::eUpAxisPositiveY, choice(kUSDDropToSurfaceParamUpAxis));
    EXPECT_EQ(1., real(kUSDDropToSurfaceParamAlignAmount, 0));
    EXPECT_EQ(0., real(kUSDDropToSurfaceParamOffset, 0));
    EXPECT_TRUE(boolean(kUSDDropToSurfaceParamSearchFromAbove));
    EXPECT_EQ(0., real(kUSDDropToSurfaceParamMaxDistance, 0));
    EXPECT_EQ((int)USDDropToSurface::eMissActionLeaveInPlace, choice(kUSDDropToSurfaceParamMissAction));
}

TEST_F(USDDropToSurfaceTest, TenCubesLandOnTheDisplacedGround)
{
    const NodePtr node = dropNode(readUsda(cubesScene()), "/World/Props/*");
    ASSERT_TRUE(bool(node));
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = composed(node, &layer);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(bool(layer));
    expectCubesLanded(stage);
    for (std::size_t i = 0; i < kCubeCount; ++i) {
        const PXR_NS::GfVec3d moved = worldOf(stage, "/World/Props/Cube_" + std::to_string(i)).ExtractTranslation();
        EXPECT_NEAR(cubePosition(i)[0], moved[0], 1e-9) << i;
        EXPECT_NEAR(cubePosition(i)[2], moved[2], 1e-9) << i;
        EXPECT_LT(moved[1], cubePosition(i)[1]) << i;
    }
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(USDDropToSurfaceTest, AStaticInputAuthorsNoTimeSamples)
{
    setProjectRange(1, 5);
    const NodePtr node = dropNode(readUsda(cubesScene()), "/World/Props/*");
    ASSERT_TRUE(bool(node));
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = composed(node, &layer);
    ASSERT_TRUE(bool(layer));
    EXPECT_TRUE(layer->ListAllTimeSamples().empty());
    const std::vector<std::string> ops = authoredOps(layer, "/World/Props/Cube_0");
    ASSERT_EQ((std::size_t)1, ops.size());
    const PXR_NS::UsdGeomXformable cube(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Props/Cube_0")));
    bool resets = false;
    const std::vector<PXR_NS::UsdGeomXformOp> order = cube.GetOrderedXformOps(&resets);
    EXPECT_TRUE(resets);
    ASSERT_EQ((std::size_t)1, order.size());
    EXPECT_EQ(ops[0], order[0].GetName().GetString());
}

TEST_F(USDDropToSurfaceTest, OnlyTheTopmostMatchedPrimDrops)
{
    const NodePtr node = dropNode(readUsda(cubesScene()), "/World/Props /World/Props/Cube_0");
    ASSERT_TRUE(bool(node));
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = composed(node, &layer);
    ASSERT_TRUE(bool(layer));
    EXPECT_EQ((std::size_t)1, authoredOps(layer, "/World/Props").size());
    EXPECT_TRUE(authoredOps(layer, "/World/Props/Cube_0").empty());
    const std::shared_ptr<const SceneRayCaster> caster = SceneRayCaster::get(stage, PXR_NS::UsdTimeCode(1.), eSceneCollisionPurposeDefault);
    ASSERT_TRUE(bool(caster));
    double lowest = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < kCubeCount; ++i) {
        const double c = clearance(*caster, worldOf(stage, "/World/Props/Cube_" + std::to_string(i)));
        EXPECT_GT(c, -1e-3) << i;
        lowest = std::min(lowest, c);
    }
    EXPECT_NEAR(0., lowest, 1e-3);
}

TEST_F(USDDropToSurfaceTest, MovingTheGroundUpstreamDropsAgain)
{
    const NodePtr move = moveNode(readUsda(cubesScene()), "/World/Ground", 0.);
    ASSERT_TRUE(bool(move));
    const NodePtr node = dropNode(move, "/World/Props/*");
    ASSERT_TRUE(bool(node));
    const PXR_NS::UsdStageRefPtr before = composed(node);
    ASSERT_TRUE(bool(before));
    expectCubesLanded(before);
    const double y = worldOf(before, "/World/Props/Cube_3").ExtractTranslation()[1];
    setRise(move, 2.);
    const PXR_NS::UsdStageRefPtr after = composed(node);
    ASSERT_TRUE(bool(after));
    expectCubesLanded(after);
    EXPECT_NEAR(y + 2., worldOf(after, "/World/Props/Cube_3").ExtractTranslation()[1], 1e-6);
}

TEST_F(USDDropToSurfaceTest, AnUpstreamEditThatMovesNothingDroppedKeepsTheLayer)
{
    const NodePtr move = moveNode(readUsda(cubesScene()), "/World/Marker", 0.);
    ASSERT_TRUE(bool(move));
    const NodePtr node = dropNode(move, "/World/Props/*");
    ASSERT_TRUE(bool(node));
    PXR_NS::SdfLayerRefPtr first;
    composed(node, &first);
    ASSERT_TRUE(bool(first));
    setRise(move, 3.);
    PXR_NS::SdfLayerRefPtr second;
    const PXR_NS::UsdStageRefPtr stage = composed(node, &second);
    ASSERT_TRUE(bool(second));
    EXPECT_TRUE(get_pointer(first) == get_pointer(second));
    EXPECT_NEAR(3., worldOf(stage, "/World/Marker").ExtractTranslation()[1], 1e-9);
    expectCubesLanded(stage);
}

TEST_F(USDDropToSurfaceTest, MissActionHideMakesTheMissesInvisible)
{
    const NodePtr node = dropNode(readUsda(cubesScene(2)), "/World/Props/*");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDDropToSurfaceParamMissAction, (int)USDDropToSurface::eMissActionHide);
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    expectCubesLanded(stage);
    for (int i = 0; i < 2; ++i) {
        const std::string path = "/World/Props/Outside_" + std::to_string(i);
        const PXR_NS::UsdGeomImageable outside(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
        ASSERT_TRUE(bool(outside)) << path;
        EXPECT_EQ(PXR_NS::UsdGeomTokens->invisible, outside.ComputeVisibility(PXR_NS::UsdTimeCode(1.))) << path;
        EXPECT_NEAR(5., worldOf(stage, path).ExtractTranslation()[1], 1e-9) << path;
    }
    const PXR_NS::UsdGeomImageable landed(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Props/Cube_0")));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->inherited, landed.ComputeVisibility(PXR_NS::UsdTimeCode(1.)));
    EXPECT_TRUE(node->hasPersistentMessage());
}

TEST_F(USDDropToSurfaceTest, AHundredInstancesLandOnTheDisplacedGround)
{
    const NodePtr node = dropNode(readUsda(instancerScene()), "/World/inst");
    ASSERT_TRUE(bool(node));
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = composed(node, &layer);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(bool(layer));
    expectInstancesLanded(stage);
    EXPECT_TRUE(bool(layer->GetAttributeAtPath(PXR_NS::SdfPath("/World/inst.positions"))));
    EXPECT_TRUE(layer->ListAllTimeSamples().empty());
}

TEST_F(USDDropToSurfaceTest, AnInstancerEntryDropsOnlyItsInstances)
{
    const NodePtr node = dropNode(readUsda(instancerScene()), "/World/inst<0-4>");
    ASSERT_TRUE(bool(node));
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    ASSERT_TRUE(bool(instancer));
    PXR_NS::VtVec3fArray positions;
    ASSERT_TRUE(instancer.GetPositionsAttr().Get(&positions, PXR_NS::UsdTimeCode(1.)));
    ASSERT_EQ((std::size_t)kInsideInstances, positions.size());
    for (int i = 0; i < kInsideInstances; ++i) {
        if (i < 5) {
            EXPECT_LT(positions[i][1], instancePosition(i)[1] - 1.) << i;
        } else {
            EXPECT_FLOAT_EQ((float)instancePosition(i)[1], positions[i][1]) << i;
        }
    }
}

TEST_F(USDDropToSurfaceTest, TimeSampledInputPositionsAuthorSamplesAtEveryFrame)
{
    setProjectRange(1, 3);
    const NodePtr node = dropNode(readUsda(instancerScene(0, true)), "/World/inst");
    ASSERT_TRUE(bool(node));
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = composed(node, &layer);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(bool(layer));
    const std::set<double> times = layer->ListTimeSamplesForPath(PXR_NS::SdfPath("/World/inst.positions"));
    EXPECT_EQ((std::set<double> { 1., 2., 3. }), times);
    for (double time : { 1., 2., 3. }) {
        expectInstancesLanded(stage, time);
    }
}

TEST_F(USDDropToSurfaceTest, MissActionHideAddsTheMissesToInvisibleIds)
{
    const NodePtr node = dropNode(readUsda(instancerScene(3)), "/World/inst");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDDropToSurfaceParamMissAction, (int)USDDropToSurface::eMissActionHide);
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    expectInstancesLanded(stage);
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    ASSERT_TRUE(bool(instancer));
    PXR_NS::VtInt64Array invisible;
    ASSERT_TRUE(instancer.GetInvisibleIdsAttr().Get(&invisible, PXR_NS::UsdTimeCode(1.)));
    EXPECT_EQ((std::set<std::int64_t> { 100, 101, 102 }), std::set<std::int64_t>(invisible.cbegin(), invisible.cend()));
}

TEST_F(USDDropToSurfaceTest, MissActionDeactivateHidesInstances)
{
    const NodePtr node = dropNode(readUsda(instancerScene(3)), "/World/inst");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDDropToSurfaceParamMissAction, (int)USDDropToSurface::eMissActionDeactivate);
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")));
    ASSERT_TRUE(bool(instancer));
    EXPECT_TRUE(instancer.GetPrim().IsActive());
    PXR_NS::VtInt64Array invisible;
    ASSERT_TRUE(instancer.GetInvisibleIdsAttr().Get(&invisible, PXR_NS::UsdTimeCode(1.)));
    EXPECT_EQ((std::set<std::int64_t> { 100, 101, 102 }), std::set<std::int64_t>(invisible.cbegin(), invisible.cend()));
}

TEST_F(USDDropToSurfaceTest, MissActionDeactivateDeactivatesAPrimThatAlwaysMisses)
{
    const NodePtr node = dropNode(readUsda(cubesScene(1)), "/World/Props/*");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDDropToSurfaceParamMissAction, (int)USDDropToSurface::eMissActionDeactivate);
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim outside = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Props/Outside_0"));
    ASSERT_TRUE(bool(outside));
    EXPECT_FALSE(outside.IsActive());
    expectCubesLanded(stage);
}

TEST_F(USDDropToSurfaceTest, AnAnimatedCameraAndLightLeaveAStaticDropSolvedOnce)
{
    setProjectRange(1, 5);
    const std::string scene = cubesScene();
    const std::string animated = "    def Camera \"Cam\"\n    {\n"
                                 "        float focalLength.timeSamples = {\n            1: 35,\n            5: 50,\n        }\n"
                                 "        double3 xformOp:translate.timeSamples = {\n            1: (0, 0, 10),\n            5: (0, 0, 20),\n        }\n"
                                 "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                                 "    def DistantLight \"Sun\"\n    {\n"
                                 "        float inputs:intensity.timeSamples = {\n            1: 1,\n            5: 4,\n        }\n    }\n";
    const NodePtr node = dropNode(readUsda("def Xform \"World\"\n{\n" + animated + scene.substr(scene.find("{\n") + 2)), "/World/Props/*");
    ASSERT_TRUE(bool(node));
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = composed(node, &layer);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(bool(layer));
    const std::shared_ptr<USDDropToSurface> drop = std::dynamic_pointer_cast<USDDropToSurface>(node->getEffectInstance());
    ASSERT_TRUE(bool(drop));
    EXPECT_EQ((std::size_t)1, drop->getSolvedFrameCount());
    EXPECT_TRUE(layer->ListAllTimeSamples().empty());
    expectCubesLanded(stage);
}

TEST_F(USDDropToSurfaceTest, TheCollisionSceneInputIsTheGround)
{
    const NodePtr node = dropNode(readUsda(cubesScene()), "/World/Props/*");
    ASSERT_TRUE(bool(node));
    const NodePtr collision = readUsda("def Xform \"World\"\n{\n" + flatMesh("Floor", 3., 20.) + "}\n");
    ASSERT_TRUE(bool(collision));
    ASSERT_TRUE(node->connectInput(collision, 1));
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    for (std::size_t i = 0; i < kCubeCount; ++i) {
        EXPECT_NEAR(3.5, worldOf(stage, "/World/Props/Cube_" + std::to_string(i)).ExtractTranslation()[1], 1e-6) << i;
    }
}

TEST_F(USDDropToSurfaceTest, TheCollisionPatternNarrowsTheGround)
{
    const std::string scene = cubesScene();
    const std::string body = "def Xform \"World\"\n{\n" + flatMesh("Shelf", 2., 20.) + scene.substr(scene.find("{\n") + 2);
    const NodePtr everything = dropNode(readUsda(body), "/World/Props/*");
    ASSERT_TRUE(bool(everything));
    const PXR_NS::UsdStageRefPtr onShelf = composed(everything);
    ASSERT_TRUE(bool(onShelf));
    EXPECT_NEAR(2.5, worldOf(onShelf, "/World/Props/Cube_0").ExtractTranslation()[1], 1e-6);

    const NodePtr narrowed = dropNode(readUsda(body), "/World/Props/*");
    ASSERT_TRUE(bool(narrowed));
    setString(narrowed, kUSDDropToSurfaceParamCollisionPattern, "/World/Ground");
    const PXR_NS::UsdStageRefPtr onGround = composed(narrowed);
    ASSERT_TRUE(bool(onGround));
    expectCubesLanded(onGround);

    setString(narrowed, kUSDDropToSurfaceParamCollisionPattern, "");
    const PXR_NS::UsdStageRefPtr onNothing = composed(narrowed);
    ASSERT_TRUE(bool(onNothing));
    EXPECT_NEAR(cubePosition(0)[1], worldOf(onNothing, "/World/Props/Cube_0").ExtractTranslation()[1], 1e-9);
    EXPECT_TRUE(narrowed->hasPersistentMessage());
}

TEST_F(USDDropToSurfaceTest, PivotContactRestsTheOriginOnTheGround)
{
    const NodePtr node = dropNode(readUsda(cubesScene()), "/World/Props/*");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDDropToSurfaceParamContact, (int)SceneDrop::eContactPivot);
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const std::shared_ptr<const SceneRayCaster> caster = SceneRayCaster::get(stage, PXR_NS::UsdTimeCode(1.), eSceneCollisionPurposeDefault);
    ASSERT_TRUE(bool(caster));
    for (std::size_t i = 0; i < kCubeCount; ++i) {
        const PXR_NS::GfVec3d at = worldOf(stage, "/World/Props/Cube_" + std::to_string(i)).ExtractTranslation();
        EXPECT_NEAR(castGround(*caster, at[0], at[2]), at[1], 1e-4) << i;
    }
}

// The cube is turned a quarter about Z, so its own up is world -X and it drops along +X into
// the wall.
TEST_F(USDDropToSurfaceTest, DownLocalAxisDropsAlongEachPrimsOwnUp)
{
    const PXR_NS::GfVec3d wall[4] = {
        PXR_NS::GfVec3d(3., 0., -5.),
        PXR_NS::GfVec3d(3., 10., -5.),
        PXR_NS::GfVec3d(3., 10., 5.),
        PXR_NS::GfVec3d(3., 0., 5.),
    };
    const std::string body = "def Xform \"World\"\n{\n" + groundMesh() + quadMesh("Wall", wall)
        + "    def Xform \"Props\"\n    {\n"
          "        def Cube \"Tilted\"\n        {\n"
          "            double size = 1\n"
          "            float3[] extent = [(-0.5, -0.5, -0.5), (0.5, 0.5, 0.5)]\n"
          "            double3 xformOp:translate = (0, 5, 0)\n"
          "            float xformOp:rotateZ = 90\n"
          "            uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateZ\"]\n"
          "        }\n    }\n}\n";
    const NodePtr node = dropNode(readUsda(body), "/World/Props/Tilted");
    ASSERT_TRUE(bool(node));
    setChoice(node, kUSDDropToSurfaceParamDirection, (int)SceneDrop::eDirectionDownLocalAxis);
    const PXR_NS::UsdStageRefPtr stage = composed(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::GfVec3d at = worldOf(stage, "/World/Props/Tilted").ExtractTranslation();
    EXPECT_NEAR(2.5, at[0], 1e-6);
    EXPECT_NEAR(5., at[1], 1e-6);
    EXPECT_NEAR(0., at[2], 1e-6);
}

TEST_F(USDDropToSurfaceTest, AnAnimatedGroundAuthorsSamplesAtEveryFrame)
{
    setProjectRange(1, 3);
    std::string props;
    for (std::size_t i = 0; i < kCubeCount; ++i) {
        props += unitCube("Cube_" + std::to_string(i), cubePosition(i), "        ");
    }
    const NodePtr node = dropNode(readUsda("def Xform \"World\"\n{\n" + risingGroundMesh() + "    def Xform \"Props\"\n    {\n" + props + "    }\n}\n"),
                                  "/World/Props/*");
    ASSERT_TRUE(bool(node));
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = composed(node, &layer);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(bool(layer));
    const std::vector<std::string> ops = authoredOps(layer, "/World/Props/Cube_0");
    ASSERT_EQ((std::size_t)1, ops.size());
    EXPECT_EQ((std::set<double> { 1., 2., 3. }), layer->ListTimeSamplesForPath(PXR_NS::SdfPath("/World/Props/Cube_0." + ops[0])));
    const double low = worldOf(stage, "/World/Props/Cube_0", 1.).ExtractTranslation()[1];
    EXPECT_NEAR(low + 1., worldOf(stage, "/World/Props/Cube_0", 2.).ExtractTranslation()[1], 1e-6);
    EXPECT_NEAR(low + 2., worldOf(stage, "/World/Props/Cube_0", 3.).ExtractTranslation()[1], 1e-6);
    for (double time : { 1., 2., 3. }) {
        expectCubesLanded(stage, time);
    }
}

TEST_F(USDDropToSurfaceTest, AnAnimatedPrimDropsAtEveryFrame)
{
    setProjectRange(1, 3);
    const std::string body = "def Xform \"World\"\n{\n" + groundMesh()
        + "    def Xform \"Props\"\n    {\n"
          "        def Cube \"Cube_0\"\n        {\n"
          "            double size = 1\n"
          "            float3[] extent = [(-0.5, -0.5, -0.5), (0.5, 0.5, 0.5)]\n"
          "            double3 xformOp:translate.timeSamples = {\n                1: (-6, 5, 1),\n                3: (6, 5, -2),\n            }\n"
          "            uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
          "        }\n    }\n}\n";
    const NodePtr node = dropNode(readUsda(body), "/World/Props/*");
    ASSERT_TRUE(bool(node));
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = composed(node, &layer);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(bool(layer));
    const std::vector<std::string> ops = authoredOps(layer, "/World/Props/Cube_0");
    ASSERT_EQ((std::size_t)1, ops.size());
    EXPECT_EQ((std::set<double> { 1., 2., 3. }), layer->ListTimeSamplesForPath(PXR_NS::SdfPath("/World/Props/Cube_0." + ops[0])));
    for (double time : { 1., 2., 3. }) {
        const std::shared_ptr<const SceneRayCaster> caster = SceneRayCaster::get(stage, PXR_NS::UsdTimeCode(time), eSceneCollisionPurposeDefault);
        ASSERT_TRUE(bool(caster));
        const PXR_NS::GfMatrix4d world = worldOf(stage, "/World/Props/Cube_0", time);
        EXPECT_NEAR(0., clearance(*caster, world), 1e-3) << time;
        EXPECT_NEAR(-6. + 6. * (time - 1.), world.ExtractTranslation()[0], 1e-6) << time;
    }
}

TEST_F(USDDropToSurfaceTest, AnAnimatedEmptyTargetDropsAtEveryFrame)
{
    setProjectRange(1, 3);
    const std::string body = "def Xform \"World\"\n{\n" + groundMesh()
        + "    def Xform \"Props\"\n    {\n"
          "        def Xform \"Locator\"\n        {\n"
          "            double3 xformOp:translate.timeSamples = {\n                1: (-6, 5, 1),\n                3: (6, 5, -2),\n            }\n"
          "            uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
          "        }\n    }\n}\n";
    const NodePtr node = dropNode(readUsda(body), "/World/Props/*");
    ASSERT_TRUE(bool(node));
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = composed(node, &layer);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(bool(layer));
    const std::shared_ptr<USDDropToSurface> drop = std::dynamic_pointer_cast<USDDropToSurface>(node->getEffectInstance());
    ASSERT_TRUE(bool(drop));
    EXPECT_EQ((std::size_t)3, drop->getSolvedFrameCount());
    const std::vector<std::string> ops = authoredOps(layer, "/World/Props/Locator");
    ASSERT_EQ((std::size_t)1, ops.size());
    EXPECT_EQ((std::set<double> { 1., 2., 3. }), layer->ListTimeSamplesForPath(PXR_NS::SdfPath("/World/Props/Locator." + ops[0])));
    for (double time : { 1., 2., 3. }) {
        const std::shared_ptr<const SceneRayCaster> caster = SceneRayCaster::get(stage, PXR_NS::UsdTimeCode(time), eSceneCollisionPurposeDefault);
        ASSERT_TRUE(bool(caster));
        const PXR_NS::GfVec3d at = worldOf(stage, "/World/Props/Locator", time).ExtractTranslation();
        EXPECT_NEAR(-6. + 6. * (time - 1.), at[0], 1e-6) << time;
        EXPECT_NEAR(castGround(*caster, at[0], at[2]), at[1], 1e-3) << time;
    }
}

TEST_F(USDDropToSurfaceTest, AnAnimatedRigOfACameraAndALightLeavesAStaticDropSolvedOnce)
{
    setProjectRange(1, 5);
    const std::string scene = cubesScene();
    const std::string rig = "    def Xform \"Rig\"\n    {\n"
                            "        double3 xformOp:translate.timeSamples = {\n            1: (0, 0, 10),\n            5: (0, 3, 20),\n        }\n"
                            "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                            "        def Camera \"Cam\"\n        {\n        }\n"
                            "        def DistantLight \"Sun\"\n        {\n        }\n    }\n";
    const NodePtr node = dropNode(readUsda("def Xform \"World\"\n{\n" + rig + scene.substr(scene.find("{\n") + 2)), "/World/Props/*");
    ASSERT_TRUE(bool(node));
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = composed(node, &layer);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(bool(layer));
    const std::shared_ptr<USDDropToSurface> drop = std::dynamic_pointer_cast<USDDropToSurface>(node->getEffectInstance());
    ASSERT_TRUE(bool(drop));
    EXPECT_EQ((std::size_t)1, drop->getSolvedFrameCount());
    EXPECT_TRUE(layer->ListAllTimeSamples().empty());
    expectCubesLanded(stage);
}

TEST_F(USDDropToSurfaceTest, TimeSampledGroundNormalsSolveEveryFrame)
{
    setProjectRange(1, 3);
    std::string ground = groundMesh();
    const std::string last = "        uniform token subdivisionScheme = \"none\"\n";
    const std::size_t at = ground.find(last);
    ASSERT_NE(std::string::npos, at);
    ground.insert(at,
                  "        normal3f[] normals (\n            interpolation = \"constant\"\n        )\n"
                  "        normal3f[] normals.timeSamples = {\n            1: [(0, 1, 0)],\n            3: [(0, 1, 0)],\n        }\n");
    const std::string scene = cubesScene();
    const NodePtr node = dropNode(readUsda("def Xform \"World\"\n{\n" + ground + scene.substr(scene.find("    def Xform \"Marker\""))), "/World/Props/*");
    ASSERT_TRUE(bool(node));
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = composed(node, &layer);
    ASSERT_TRUE(bool(stage));
    const std::shared_ptr<USDDropToSurface> drop = std::dynamic_pointer_cast<USDDropToSurface>(node->getEffectInstance());
    ASSERT_TRUE(bool(drop));
    EXPECT_EQ((std::size_t)3, drop->getSolvedFrameCount());
    for (double time : { 1., 2., 3. }) {
        expectCubesLanded(stage, time);
    }
}

TEST_F(USDDropToSurfaceTest, TimeSampledProtoIndicesDropEachInstanceByItsPrototypeAtEveryFrame)
{
    setProjectRange(1, 3);
    std::string scene = instancerScene();
    const std::string single = "rel prototypes = </World/Protos/Box>";
    const std::size_t rel = scene.find(single);
    ASSERT_NE(std::string::npos, rel);
    scene.replace(rel, single.size(), "rel prototypes = [</World/Protos/Box>, </World/Protos/Lifted>]");
    std::ostringstream lifted;
    for (int i = 0; i < kInsideInstances; ++i) {
        lifted << ((i == 0) ? "" : ", ") << (i % 2);
    }
    const std::string still = "int[] protoIndices = [";
    const std::size_t from = scene.find(still);
    ASSERT_NE(std::string::npos, from);
    const std::size_t to = scene.find("]\n", from);
    ASSERT_NE(std::string::npos, to);
    scene.replace(from, to + 2 - from, "int[] protoIndices.timeSamples = {\n            1: [" + scene.substr(from + still.size(), to - from - still.size()) + "],\n            3: [" + lifted.str() + "],\n        }\n");
    const std::string protos = "    def Scope \"Protos\"\n    {\n";
    const std::size_t at = scene.find(protos);
    ASSERT_NE(std::string::npos, at);
    scene.insert(at + protos.size(), unitCube("Lifted", PXR_NS::GfVec3d(0., 1., 0.), "        "));
    const NodePtr node = dropNode(readUsda(scene), "/World/inst");
    ASSERT_TRUE(bool(node));
    PXR_NS::SdfLayerRefPtr layer;
    const PXR_NS::UsdStageRefPtr stage = composed(node, &layer);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(bool(layer));
    EXPECT_EQ((std::set<double> { 1., 2., 3. }), layer->ListTimeSamplesForPath(PXR_NS::SdfPath("/World/inst.positions")));
    for (double time : { 1., 2., 3. }) {
        expectInstancesLanded(stage, time);
    }
}
