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
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include <pxr/base/gf/quatd.h>
#include <pxr/base/gf/quath.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Geo/FrustumCullTest.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Rectangle.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Scene/GeoCameraProjection.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDScatterInstances.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kScatterPrimPath = "/Scatter";
const char* const kInstancerPath = "/Scatter/pointinstancer";
const char* const kDotPath = "/World/Proto/Dot";
const double kDotRadius = 0.05;

// A single quad on the XZ plane at y = 0, facing up, with st running 0 to 1 along X and Z.
std::string
planeMesh(const std::string& name,
          double half)
{
    std::ostringstream s;
    s << "    def Mesh \"" << name << "\"\n    {\n"
      << "        int[] faceVertexCounts = [4]\n"
      << "        int[] faceVertexIndices = [0, 3, 2, 1]\n"
      << "        point3f[] points = [(" << -half << ", 0, " << -half << "), (" << half << ", 0, " << -half << "), (" << half << ", 0, " << half
      << "), (" << -half << ", 0, " << half << ")]\n"
      << "        normal3f[] normals = [(0, 1, 0), (0, 1, 0), (0, 1, 0), (0, 1, 0)] (\n            interpolation = \"vertex\"\n        )\n"
      << "        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (\n            interpolation = \"vertex\"\n        )\n"
      << "    }\n";

    return s.str();
}

// A quad through the origin spanned by a and b, with normals along a x b.
std::string
tiltedPlaneMesh(const std::string& name,
                const PXR_NS::GfVec3d& a,
                const PXR_NS::GfVec3d& b)
{
    const PXR_NS::GfVec3d n = PXR_NS::GfCross(a, b).GetNormalized();
    const PXR_NS::GfVec3d corners[4] = { -a - b, a - b, a + b, -a + b };
    std::ostringstream s;
    s << "    def Mesh \"" << name << "\"\n    {\n"
      << "        int[] faceVertexCounts = [4]\n"
      << "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
      << "        point3f[] points = [";
    for (int i = 0; i < 4; ++i) {
        s << (i ? ", " : "") << "(" << corners[i][0] << ", " << corners[i][1] << ", " << corners[i][2] << ")";
    }
    s << "]\n        normal3f[] normals = [";
    for (int i = 0; i < 4; ++i) {
        s << (i ? ", " : "") << "(" << n[0] << ", " << n[1] << ", " << n[2] << ")";
    }
    s << "] (\n            interpolation = \"vertex\"\n        )\n    }\n";

    return s.str();
}

// The upper half of a unit sphere at the origin, with smooth normals.
std::string
hemisphereMesh(const std::string& name)
{
    const int rings = 16;
    const int segments = 48;
    std::vector<PXR_NS::GfVec3d> points;
    for (int r = 0; r <= rings; ++r) {
        const double theta = (M_PI / 2.) * (double)r / (double)rings;
        for (int s = 0; s < segments; ++s) {
            const double phi = 2. * M_PI * (double)s / (double)segments;
            points.push_back(PXR_NS::GfVec3d(std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi)));
        }
    }
    std::ostringstream counts, indices, pts, normals;
    bool first = true;
    for (int r = 0; r < rings; ++r) {
        for (int s = 0; s < segments; ++s) {
            const int a = r * segments + s;
            const int b = r * segments + (s + 1) % segments;
            const int c = (r + 1) * segments + (s + 1) % segments;
            const int d = (r + 1) * segments + s;
            counts << (first ? "" : ", ") << 4;
            indices << (first ? "" : ", ") << a << ", " << b << ", " << c << ", " << d;
            first = false;
        }
    }
    for (std::size_t i = 0; i < points.size(); ++i) {
        pts << (i ? ", " : "") << "(" << points[i][0] << ", " << points[i][1] << ", " << points[i][2] << ")";
        normals << (i ? ", " : "") << "(" << points[i][0] << ", " << points[i][1] << ", " << points[i][2] << ")";
    }
    std::ostringstream s;
    s << "    def Mesh \"" << name << "\"\n    {\n"
      << "        int[] faceVertexCounts = [" << counts.str() << "]\n"
      << "        int[] faceVertexIndices = [" << indices.str() << "]\n"
      << "        point3f[] points = [" << pts.str() << "]\n"
      << "        normal3f[] normals = [" << normals.str() << "] (\n            interpolation = \"vertex\"\n        )\n"
      << "    }\n";

    return s.str();
}

// A closed box mesh from lo to hi, its faces wound outwards.
std::string
boxMesh(const std::string& name,
        const PXR_NS::GfVec3d& lo,
        const PXR_NS::GfVec3d& hi)
{
    std::ostringstream s;
    s << "    def Mesh \"" << name << "\"\n    {\n"
      << "        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]\n"
      << "        int[] faceVertexIndices = [0, 1, 2, 3, 4, 7, 6, 5, 0, 4, 5, 1, 1, 5, 6, 2, 2, 6, 7, 3, 3, 7, 4, 0]\n"
      << "        point3f[] points = [";
    for (int i = 0; i < 8; ++i) {
        const double x = (i == 1 || i == 2 || i == 5 || i == 6) ? hi[0] : lo[0];
        const double y = (i >= 4) ? hi[1] : lo[1];
        const double z = (i == 2 || i == 3 || i == 6 || i == 7) ? hi[2] : lo[2];
        s << (i ? ", " : "") << "(" << x << ", " << y << ", " << z << ")";
    }
    s << "]\n    }\n";

    return s.str();
}

double
boxDistance(const PXR_NS::GfVec3d& lo,
            const PXR_NS::GfVec3d& hi,
            const PXR_NS::GfVec3d& p)
{
    double sq = 0.;
    for (int a = 0; a < 3; ++a) {
        const double d = std::max(lo[a] - p[a], std::max(0., p[a] - hi[a]));
        sq += d * d;
    }

    return std::sqrt(sq);
}

// A regular pentagon of radius 1 on the XZ plane, facing up, whose corners are rest scaled by
// (sx, 1, 1) and raised by lift at each of the frames, with rest as its rest primvar.
std::string
deformingPentagonMesh(const std::string& name,
                      const std::vector<std::array<double, 3>>& frames)
{
    std::vector<PXR_NS::GfVec3d> rest;
    for (int c = 0; c < 5; ++c) {
        const double a = 2. * M_PI * (double)c / 5.;
        rest.push_back(PXR_NS::GfVec3d(std::cos(a), 0., -std::sin(a)));
    }
    const auto points = [&](double sx,
                            double lift) {
        std::ostringstream p;
        p << "[";
        for (std::size_t c = 0; c < rest.size(); ++c) {
            p << (c ? ", " : "") << "(" << rest[c][0] * sx << ", " << lift << ", " << rest[c][2] << ")";
        }
        p << "]";

        return p.str();
    };
    std::ostringstream s;
    s << "    def Mesh \"" << name << "\"\n    {\n"
      << "        int[] faceVertexCounts = [5]\n"
      << "        int[] faceVertexIndices = [0, 1, 2, 3, 4]\n"
      << "        point3f[] points.timeSamples = {\n";
    for (const std::array<double, 3>& f : frames) {
        s << "            " << f[0] << ": " << points(f[1], f[2]) << ",\n";
    }
    s << "        }\n"
      << "        normal3f[] normals = [(0, 1, 0), (0, 1, 0), (0, 1, 0), (0, 1, 0), (0, 1, 0)] (\n            interpolation = \"vertex\"\n        )\n"
      << "        point3f[] primvars:rest = " << points(1., 0.) << " (\n            interpolation = \"vertex\"\n        )\n"
      << "    }\n";

    return s.str();
}

struct Instances {
    PXR_NS::VtVec3fArray positions;
    PXR_NS::VtQuathArray orientations;
    PXR_NS::VtVec3fArray scales;
    PXR_NS::VtIntArray protoIndices;
    PXR_NS::VtInt64Array ids;
    PXR_NS::VtVec3fArray extent;
    PXR_NS::SdfPathVector prototypes;
};

class USDScatterInstancesTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        getApp()->getProject()->setAutoSetProjectFormatEnabled(true);
        getApp()->getProject()->setOrAddProjectFormat(Format(0, 0, 640, 480, "usdScatterInstances640x480", 1.));
    }

    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        for (std::vector<NodePtr>::reverse_iterator it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            (*it)->destroyNode(true, false);
        }
        _nodes.clear();
        std::error_code ignored;
        for (const std::filesystem::path& file : _files) {
            std::filesystem::remove(file, ignored);
        }
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));
        EXPECT_TRUE(bool(node)) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    template <typename K>
    std::shared_ptr<K> knob(const NodePtr& node,
                            const std::string& name)
    {
        std::shared_ptr<K> k = std::dynamic_pointer_cast<K>(node->getKnobByName(name));
        EXPECT_TRUE(bool(k)) << name;

        return k;
    }

    void setBool(const NodePtr& node,
                 const std::string& name,
                 bool value)
    {
        if (KnobBoolPtr k = knob<KnobBool>(node, name)) {
            k->setValue(value);
        }
    }

    void setInt(const NodePtr& node,
                const std::string& name,
                int value)
    {
        if (KnobIntPtr k = knob<KnobInt>(node, name)) {
            k->setValue(value);
        }
    }

    void setDouble(const NodePtr& node,
                   const std::string& name,
                   double value)
    {
        if (KnobDoublePtr k = knob<KnobDouble>(node, name)) {
            k->setValue(value);
        }
    }

    void setChoice(const NodePtr& node,
                   const std::string& name,
                   int value)
    {
        if (KnobChoicePtr k = knob<KnobChoice>(node, name)) {
            k->setValue(value);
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

    void setGroupPattern(const NodePtr& node,
                         int block,
                         const std::string& pattern)
    {
        setString(node, NativeKnobRepeat::groupKnobName(kUSDScatterInstancesProtoGroupStem, block, kUSDScatterInstancesProtoGroupEntryPrimPattern), pattern);
    }

    void setString(const NodePtr& node,
                   const std::string& name,
                   const std::string& value)
    {
        if (KnobStringPtr k = knob<KnobString>(node, name)) {
            k->setValue(value);
        }
    }

    // A USDRead of a stage whose /World holds body and the prototype at kDotPath, timed at the
    // project's frame rate.
    NodePtr readScene(const std::string& body)
    {
        const double fps = getApp()->getProjectFrameRate();
        static std::atomic<int> counter(0);
        const std::filesystem::path path = std::filesystem::temp_directory_path()
            / ("usd_scatter_instances_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".usda");
        {
            std::ofstream file(path);
            file << "#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n    metersPerUnit = 1\n"
                 << "    timeCodesPerSecond = " << fps << "\n    framesPerSecond = " << fps << "\n)\n"
                 << "def Xform \"World\"\n{\n"
                 << body
                 << "    def Scope \"Proto\"\n    {\n        def Sphere \"Dot\"\n        {\n            double radius = " << kDotRadius
                 << "\n        }\n    }\n"
                 << "}\n";
        }
        _files.push_back(path);
        NodePtr node = make(PLUGINID_NATRON_USDREAD);
        if (node) {
            if (KnobFilePtr file = knob<KnobFile>(node, kUSDReadParamFile)) {
                file->setValue(path.string());
            }
        }

        return node;
    }

    // A scatter over the scene's meshes matching pattern, with no relaxing, at /Scatter, of the
    // prototype at kDotPath.
    NodePtr makeScatter(const NodePtr& scene,
                        const std::string& pattern)
    {
        NodePtr scatter = make(PLUGINID_NATRON_USDSCATTERINSTANCES);
        if (!scatter) {
            return scatter;
        }
        EXPECT_TRUE(scatter->connectInput(scene, kUSDScatterInstancesInputScene));
        setString(scatter, kSceneParamPrimPath, kScatterPrimPath);
        setString(scatter, kUSDScatterInstancesParamPrimPattern, pattern);
        setInt(scatter, kUSDScatterInstancesParamRelaxIterations, 0);
        setGroupPattern(scatter, 1, kDotPath);

        return scatter;
    }

    ScenePayload evaluate(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return payload;
    }

    // The error of an evaluation of node that is expected to fail.
    std::string failure(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;
        EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));

        return error;
    }

    static std::string messageOf(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return message.toStdString();
    }

    // The instancer's values at time, the default when it is not set.
    Instances instancesOf(const NodePtr& node,
                          PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default(),
                          std::vector<double>* positionTimes = nullptr)
    {
        Instances out;
        const ScenePayload payload = evaluate(node);
        std::string error;
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        EXPECT_TRUE(bool(stage)) << error;
        if (!stage) {
            return out;
        }
        const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath(kInstancerPath)));
        EXPECT_TRUE(bool(instancer));
        if (!instancer) {
            return out;
        }
        instancer.GetPositionsAttr().Get(&out.positions, time);
        instancer.GetOrientationsAttr().Get(&out.orientations, time);
        instancer.GetScalesAttr().Get(&out.scales, time);
        instancer.GetProtoIndicesAttr().Get(&out.protoIndices, time);
        instancer.GetIdsAttr().Get(&out.ids, time);
        instancer.GetExtentAttr().Get(&out.extent, time);
        instancer.GetPrototypesRel().GetTargets(&out.prototypes);
        if (positionTimes) {
            instancer.GetPositionsAttr().GetTimeSamples(positionTimes);
        }

        return out;
    }

    std::vector<NodePtr> _nodes;
    std::vector<std::filesystem::path> _files;
};

} // anonymous namespace

TEST_F(USDScatterInstancesTest, ScatterCountPointsLieOnThePlane)
{
    NodePtr scene = readScene(planeMesh("Ground", 1.));
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    ASSERT_TRUE(scene && scatter);

    const Instances instances = instancesOf(scatter);
    ASSERT_EQ(1000u, instances.positions.size());
    EXPECT_EQ(1000u, instances.protoIndices.size());
    EXPECT_EQ(1000u, instances.orientations.size());
    ASSERT_EQ(1000u, instances.ids.size());
    std::set<std::int64_t> ids(instances.ids.cbegin(), instances.ids.cend());
    EXPECT_EQ(1000u, ids.size());
    ASSERT_EQ(1u, instances.prototypes.size());
    EXPECT_EQ(PXR_NS::SdfPath(kDotPath), instances.prototypes[0]);
    for (int index : instances.protoIndices) {
        EXPECT_EQ(0, index);
    }
    for (const PXR_NS::GfVec3f& p : instances.positions) {
        EXPECT_NEAR(0., p[1], 1e-5);
        EXPECT_LE(std::fabs(p[0]), 1.f + 1e-5f);
        EXPECT_LE(std::fabs(p[2]), 1.f + 1e-5f);
    }
    ASSERT_EQ(2u, instances.extent.size());
    EXPECT_NEAR(-kDotRadius, instances.extent[0][1], 1e-4);
    EXPECT_NEAR(kDotRadius, instances.extent[1][1], 1e-4);
    // The default spin turns each dot's bound box about Y, which widens it in X by up to sqrt(2).
    const double spunRadius = kDotRadius * std::sqrt(2.);
    EXPECT_GE(instances.extent[0][0], -1. - spunRadius - 1e-4);
    EXPECT_LE(instances.extent[1][0], 1. + spunRadius + 1e-4);
    EXPECT_LT(instances.extent[0][0], -0.9);
    EXPECT_GT(instances.extent[1][0], 0.9);
}

TEST_F(USDScatterInstancesTest, ADensityMapEmptiesItsBlackHalf)
{
    NodePtr scene = readScene(planeMesh("Ground", 1.));
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    NodePtr map = make(PLUGINID_NATRON_RECTANGLE);
    ASSERT_TRUE(scene && scatter && map);
    KnobDoublePtr bottomLeft = knob<KnobDouble>(map, kNativeGeneratorParamBottomLeft);
    KnobDoublePtr size = knob<KnobDouble>(map, kNativeGeneratorParamSize);
    KnobColorPtr inside = knob<KnobColor>(map, kRectangleParamColor1);
    ASSERT_TRUE(bottomLeft && size && inside);
    bottomLeft->setValue(320., ViewSpec::all(), 0);
    bottomLeft->setValue(0., ViewSpec::all(), 1);
    size->setValue(320., ViewSpec::all(), 0);
    size->setValue(480., ViewSpec::all(), 1);
    for (int c = 0; c < 4; ++c) {
        inside->setValue(1., ViewSpec::all(), c);
    }
    ASSERT_TRUE(scatter->connectInput(map, kUSDScatterInstancesInputDensityMap));
    setBool(scatter, kUSDScatterInstancesParamEnableScatterCountMap, true);

    const Instances instances = instancesOf(scatter);
    ASSERT_GT(instances.positions.size(), 500u);
    for (const PXR_NS::GfVec3f& p : instances.positions) {
        EXPECT_GT(p[0], -0.02f);
    }
}

TEST_F(USDScatterInstancesTest, TheSameSeedGivesTheSamePoints)
{
    NodePtr scene = readScene(planeMesh("Ground", 1.));
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    ASSERT_TRUE(scene && scatter);
    setInt(scatter, kUSDScatterInstancesParamScatterCount, 200);

    const Instances first = instancesOf(scatter);
    setInt(scatter, kUSDScatterInstancesParamScatterSeed, 7);
    const Instances other = instancesOf(scatter);
    setInt(scatter, kUSDScatterInstancesParamScatterSeed, 0);
    const Instances again = instancesOf(scatter);

    ASSERT_EQ(200u, first.positions.size());
    ASSERT_EQ(first.positions.size(), again.positions.size());
    for (std::size_t i = 0; i < first.positions.size(); ++i) {
        EXPECT_EQ(first.positions[i], again.positions[i]) << i;
    }
    EXPECT_NE(first.positions, other.positions);
}

TEST_F(USDScatterInstancesTest, TheSlopeMaskKeepsTheTopOfAHemisphere)
{
    NodePtr scene = readScene(hemisphereMesh("Dome"));
    NodePtr scatter = makeScatter(scene, "/World/Dome");
    ASSERT_TRUE(scene && scatter);
    setBool(scatter, kUSDScatterInstancesParamUpAxisDirection, true);
    setDouble(scatter, kUSDScatterInstancesParamMaxAngle, 30.);

    const Instances instances = instancesOf(scatter);
    ASSERT_GT(instances.positions.size(), 50u);
    EXPECT_LT(instances.positions.size(), 500u);
    const double cosLimit = std::cos(32. * M_PI / 180.);
    for (const PXR_NS::GfVec3f& p : instances.positions) {
        const PXR_NS::GfVec3d v(p);
        EXPECT_GE(v[1] / v.GetLength(), cosLimit);
    }
}

TEST_F(USDScatterInstancesTest, TheCameraMaskKeepsThePointsInTheFrustum)
{
    NodePtr ground = readScene(planeMesh("Ground", 20.));
    NodePtr camera = make(PLUGINID_NATRON_USDCAMERA);
    NodePtr merge = make(PLUGINID_NATRON_USDMERGE);
    ASSERT_TRUE(ground && camera && merge);
    KnobDoublePtr translate = knob<KnobDouble>(camera, kSceneParamTranslate);
    ASSERT_TRUE(bool(translate));
    translate->setValue(5., ViewSpec::all(), 1);
    setDouble(camera, kUSDCameraParamFocalLength, 20.);
    setDouble(camera, kUSDCameraParamHorizontalAperture, 41.);
    setDouble(camera, kUSDCameraParamVerticalAperture, 30.75);
    ASSERT_TRUE(merge->connectInput(ground, 0));
    ASSERT_TRUE(merge->connectInput(camera, 1));
    NodePtr scatter = makeScatter(merge, "/World/Ground");
    ASSERT_TRUE(bool(scatter));
    setBool(scatter, kUSDScatterInstancesParamEnableCamera, true);
    setBool(scatter, kUSDScatterInstancesParamEnableCameraMask, true);

    const Instances instances = instancesOf(scatter);
    ASSERT_GT(instances.positions.size(), 20u);
    EXPECT_LT(instances.positions.size(), 1000u);

    std::array<double, 16> cameraToWorld {};
    std::array<double, 16> cameraToFrame {};
    std::string usedPath;
    std::string error;
    ASSERT_TRUE(GeoCameraProjection::cameraMatrices(evaluate(merge), std::string(), 1., getApp()->getProjectFrameRate(), 640. / 480., 0,
                                                    &cameraToWorld, &cameraToFrame, &usedPath, &error, SceneLoadSet::everything()))
        << error;
    const std::optional<FrustumCullTest> test = FrustumCullTest::create(cameraToWorld, cameraToFrame, FrustumCullParams());
    ASSERT_TRUE(bool(test));
    for (const PXR_NS::GfVec3f& p : instances.positions) {
        EXPECT_FALSE(test->culled({ p[0], p[1], p[2] })) << p;
    }
}

TEST_F(USDScatterInstancesTest, TheObjectsMaskClearsAroundABox)
{
    const PXR_NS::GfVec3d lo(-0.5, -0.5, -0.5);
    const PXR_NS::GfVec3d hi(0.5, 0.5, 0.5);
    NodePtr scene = readScene(planeMesh("Ground", 5.) + boxMesh("Box", lo, hi));
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    ASSERT_TRUE(scene && scatter);
    setBool(scatter, kUSDScatterInstancesParamEnableObjectsMask, true);
    setString(scatter, kUSDScatterInstancesParamObjectsMaskPrims, "/World/Box");
    setDouble(scatter, kUSDScatterInstancesParamObjectsMaskOffset, 1.);

    const Instances instances = instancesOf(scatter);
    ASSERT_GT(instances.positions.size(), 500u);
    EXPECT_LT(instances.positions.size(), 1000u);
    for (const PXR_NS::GfVec3f& p : instances.positions) {
        EXPECT_GE(boxDistance(lo, hi, PXR_NS::GfVec3d(p)), 1. - 1e-3) << p;
    }
}

TEST_F(USDScatterInstancesTest, GroupWeightsSplitTheInstances)
{
    NodePtr scene = readScene(planeMesh("Ground", 10.)
                              + "    def Scope \"Protos\"\n    {\n"
                                "        def Sphere \"A\"\n        {\n            double radius = 0.1\n        }\n"
                                "        def Cube \"B\"\n        {\n            double size = 0.1\n        }\n"
                                "    }\n");
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    ASSERT_TRUE(scene && scatter);
    setInt(scatter, kUSDScatterInstancesParamScatterCount, 10000);
    setInt(scatter, kUSDScatterInstancesParamProtoGroups, 2);
    setGroupPattern(scatter, 1, "/World/Protos/A");
    setDouble(scatter, NativeKnobRepeat::groupKnobName(kUSDScatterInstancesProtoGroupStem, 1, kUSDScatterInstancesProtoGroupEntryWeight), 1.);
    setGroupPattern(scatter, 2, "/World/Protos/B");
    setDouble(scatter, NativeKnobRepeat::groupKnobName(kUSDScatterInstancesProtoGroupStem, 2, kUSDScatterInstancesProtoGroupEntryWeight), 3.);

    const Instances instances = instancesOf(scatter);
    ASSERT_EQ(2u, instances.prototypes.size());
    EXPECT_EQ(PXR_NS::SdfPath("/World/Protos/A"), instances.prototypes[0]);
    EXPECT_EQ(PXR_NS::SdfPath("/World/Protos/B"), instances.prototypes[1]);
    ASSERT_EQ(10000u, instances.protoIndices.size());
    std::size_t second = 0;
    for (int index : instances.protoIndices) {
        second += (index == 1) ? 1 : 0;
    }
    EXPECT_NEAR(0.75, (double)second / 10000., 0.02);
}

TEST_F(USDScatterInstancesTest, SurfaceBlendAlignsUpToTheNormal)
{
    const PXR_NS::GfVec3d a(1., 0., 0.);
    const PXR_NS::GfVec3d b(0., 0.6, -0.8);
    const PXR_NS::GfVec3d normal = PXR_NS::GfCross(a, b).GetNormalized();
    NodePtr scene = readScene(tiltedPlaneMesh("Slope", a, b));
    NodePtr scatter = makeScatter(scene, "/World/Slope");
    ASSERT_TRUE(scene && scatter);
    setInt(scatter, kUSDScatterInstancesParamScatterCount, 100);
    setDouble(scatter, kUSDScatterInstancesParamSurfaceBlend, 1.);

    const Instances instances = instancesOf(scatter);
    ASSERT_EQ(100u, instances.orientations.size());
    for (const PXR_NS::GfQuath& q : instances.orientations) {
        PXR_NS::GfMatrix4d rotation(1.);
        rotation.SetRotate(PXR_NS::GfQuatd(q));
        const PXR_NS::GfVec3d up = rotation.TransformDir(PXR_NS::GfVec3d(0., 1., 0.));
        EXPECT_NEAR(1., PXR_NS::GfDot(up, normal), 5e-3) << up;
    }
}

TEST_F(USDScatterInstancesTest, InstancePrimvarsAreVertexInterpolated)
{
    NodePtr scene = readScene(planeMesh("Ground", 1.));
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    ASSERT_TRUE(scene && scatter);
    setInt(scatter, kUSDScatterInstancesParamScatterCount, 50);
    setInt(scatter, kUSDScatterInstancesParamRandomPrimvars, 1);

    const ScenePayload payload = evaluate(scatter);
    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    const PXR_NS::UsdGeomPrimvarsAPI primvars(stage->GetPrimAtPath(PXR_NS::SdfPath(kInstancerPath)));
    ASSERT_TRUE(bool(primvars));
    for (const char* name : { "id", "protoid", "protogroup", "random" }) {
        const PXR_NS::UsdGeomPrimvar primvar = primvars.GetPrimvar(PXR_NS::TfToken(name));
        ASSERT_TRUE(primvar.HasValue()) << name;
        EXPECT_EQ(PXR_NS::UsdGeomTokens->vertex, primvar.GetInterpolation()) << name;
    }
    PXR_NS::VtFloatArray random;
    ASSERT_TRUE(primvars.GetPrimvar(PXR_NS::TfToken("random")).Get(&random));
    ASSERT_EQ(50u, random.size());
    std::set<float> distinct;
    for (float v : random) {
        EXPECT_GE(v, 0.f);
        EXPECT_LE(v, 1.f);
        distinct.insert(v);
    }
    EXPECT_GT(distinct.size(), 40u);
}

namespace {

// The plane mesh of half size 1 under an Xform that moves it by 2 along X and doubles its size
// from frame 1 to frame 3.
std::string
movingPlane()
{
    return "    def Xform \"Mover\"\n    {\n"
           "        double3 xformOp:translate.timeSamples = {\n            1: (0, 0, 0),\n            3: (2, 0, 0),\n        }\n"
           "        double3 xformOp:scale.timeSamples = {\n            1: (1, 1, 1),\n            3: (2, 2, 2),\n        }\n"
           "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:scale\"]\n"
        + planeMesh("Ground", 1.) + "    }\n";
}

// A point instancer of the prototype at kDotPath with a visible instance at the origin and an
// invisible one at (0.6, 0, 0.6).
std::string
maskInstancer()
{
    return std::string("    def PointInstancer \"Mask\"\n    {\n"
                       "        rel prototypes = [<")
        + kDotPath
        + ">]\n"
          "        int[] protoIndices = [0, 0]\n"
          "        int64[] ids = [0, 1]\n"
          "        int64[] invisibleIds = [1]\n"
          "        point3f[] positions = [(0, 0, 0), (0.6, 0, 0.6)]\n"
          "    }\n";
}

} // anonymous namespace

TEST_F(USDScatterInstancesTest, RigidAnimationFollowsTheMeshTransform)
{
    setProjectRange(1, 3);
    NodePtr scene = readScene(movingPlane());
    NodePtr scatter = makeScatter(scene, "/World/Mover/Ground");
    ASSERT_TRUE(scene && scatter);
    setInt(scatter, kUSDScatterInstancesParamScatterCount, 50);
    setChoice(scatter, kUSDScatterInstancesParamAnimation, (int)eUSDScatterInstancesAnimationRigid);

    std::vector<double> times;
    const Instances first = instancesOf(scatter, PXR_NS::UsdTimeCode(1.), &times);
    const Instances last = instancesOf(scatter, PXR_NS::UsdTimeCode(3.));
    EXPECT_EQ(std::vector<double>({ 1., 2., 3. }), times);
    ASSERT_EQ(50u, first.positions.size());
    ASSERT_EQ(first.positions.size(), last.positions.size());
    ASSERT_EQ(first.scales.size(), last.scales.size());
    ASSERT_EQ(first.orientations.size(), last.orientations.size());
    for (std::size_t i = 0; i < first.positions.size(); ++i) {
        const PXR_NS::GfVec3f expected = first.positions[i] * 2.f + PXR_NS::GfVec3f(2.f, 0.f, 0.f);
        EXPECT_LT((last.positions[i] - expected).GetLength(), 1e-4f) << i;
        EXPECT_LT((last.scales[i] - first.scales[i] * 2.f).GetLength(), 1e-3f) << i;
        EXPECT_NEAR(1., std::fabs(PXR_NS::GfDot(PXR_NS::GfQuatd(first.orientations[i]), PXR_NS::GfQuatd(last.orientations[i]))), 1e-3) << i;
    }
    ASSERT_EQ(2u, last.extent.size());
    EXPECT_GT(last.extent[1][0], 3.5f);
    EXPECT_LT(first.extent[1][0], 1.5f);
}

TEST_F(USDScatterInstancesTest, AStillMeshAuthorsNoTimeSamples)
{
    setProjectRange(1, 3);
    NodePtr scene = readScene(planeMesh("Ground", 1.));
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    ASSERT_TRUE(scene && scatter);
    setInt(scatter, kUSDScatterInstancesParamScatterCount, 50);
    setChoice(scatter, kUSDScatterInstancesParamAnimation, (int)eUSDScatterInstancesAnimationRigid);

    std::vector<double> times;
    const Instances instances = instancesOf(scatter, PXR_NS::UsdTimeCode::Default(), &times);
    EXPECT_TRUE(times.empty());
    EXPECT_EQ(50u, instances.positions.size());
}

TEST_F(USDScatterInstancesTest, DeformingInstancesKeepTheirRestPlace)
{
    setProjectRange(1, 3);
    NodePtr scene = readScene(deformingPentagonMesh("Sheet", { { 1., 3., 0. }, { 3., 2., 1. } }));
    NodePtr scatter = makeScatter(scene, "/World/Sheet");
    ASSERT_TRUE(scene && scatter);
    setInt(scatter, kUSDScatterInstancesParamScatterCount, 50);
    setChoice(scatter, kUSDScatterInstancesParamAnimation, (int)eUSDScatterInstancesAnimationDeforming);

    const Instances first = instancesOf(scatter, PXR_NS::UsdTimeCode(1.));
    const Instances last = instancesOf(scatter, PXR_NS::UsdTimeCode(3.));
    ASSERT_EQ(50u, first.positions.size());
    ASSERT_EQ(first.positions.size(), last.positions.size());
    for (std::size_t i = 0; i < first.positions.size(); ++i) {
        const PXR_NS::GfVec3f& p = first.positions[i];
        EXPECT_NEAR(0., p[1], 1e-4) << i;
        EXPECT_LE(std::fabs(p[0]), 3.f + 1e-4f) << i;
        const PXR_NS::GfVec3f expected(p[0] / 3.f * 2.f, 1.f, p[2]);
        EXPECT_LT((last.positions[i] - expected).GetLength(), 1e-4f) << i << " " << last.positions[i];
    }
}

TEST_F(USDScatterInstancesTest, ChangingTopologyFallsBackToRigidAndWarns)
{
    setProjectRange(1, 3);
    NodePtr scene = readScene("    def Mesh \"Sheet\"\n    {\n"
                              "        int[] faceVertexCounts = [4]\n"
                              "        int[] faceVertexIndices = [0, 3, 2, 1]\n"
                              "        point3f[] points.timeSamples = {\n"
                              "            1: [(-1, 0, -1), (1, 0, -1), (1, 0, 1), (-1, 0, 1)],\n"
                              "            3: [(-1, 0, -1), (1, 0, -1), (1, 0, 1), (-1, 0, 1), (5, 5, 5)],\n"
                              "        }\n"
                              "    }\n");
    NodePtr scatter = makeScatter(scene, "/World/Sheet");
    ASSERT_TRUE(scene && scatter);
    setInt(scatter, kUSDScatterInstancesParamScatterCount, 50);
    setChoice(scatter, kUSDScatterInstancesParamAnimation, (int)eUSDScatterInstancesAnimationDeforming);

    const Instances instances = instancesOf(scatter, PXR_NS::UsdTimeCode(3.));
    EXPECT_EQ(50u, instances.positions.size());
    EXPECT_NE(std::string::npos, messageOf(scatter).find("change topology")) << messageOf(scatter);
}

TEST_F(USDScatterInstancesTest, AMapOnAnUnconnectedInputErrorsNamingIt)
{
    NodePtr scene = readScene(planeMesh("Ground", 1.));
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    ASSERT_TRUE(scene && scatter);
    setBool(scatter, kUSDScatterInstancesParamEnableScatterCountMap, true);

    const std::string error = failure(scatter);
    EXPECT_NE(std::string::npos, error.find("input 2")) << error;
    EXPECT_NE(std::string::npos, error.find("not connected")) << error;
}

TEST_F(USDScatterInstancesTest, TheCameraMaskErrorsOnAMissingCamera)
{
    NodePtr scene = readScene(planeMesh("Ground", 1.));
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    ASSERT_TRUE(scene && scatter);
    setBool(scatter, kUSDScatterInstancesParamEnableCameraMask, true);
    EXPECT_NE(std::string::npos, failure(scatter).find("Enable Camera"));

    setBool(scatter, kUSDScatterInstancesParamEnableCamera, true);
    setString(scatter, kUSDScatterInstancesParamCameraPath, "/World/Nope");
    EXPECT_FALSE(failure(scatter).empty());
}

TEST_F(USDScatterInstancesTest, APrototypePatternMatchingNothingAuthorsNoInstances)
{
    NodePtr scene = readScene(planeMesh("Ground", 1.));
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    ASSERT_TRUE(scene && scatter);
    setGroupPattern(scatter, 1, "/World/Nothing");

    const Instances instances = instancesOf(scatter);
    EXPECT_TRUE(instances.prototypes.empty());
    EXPECT_TRUE(instances.positions.empty());
    EXPECT_TRUE(instances.protoIndices.empty());
    EXPECT_NE(std::string::npos, messageOf(scatter).find("no prototypes")) << messageOf(scatter);
}

TEST_F(USDScatterInstancesTest, AnEmptyGroupNeverTakesInstances)
{
    NodePtr scene = readScene(planeMesh("Ground", 1.));
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    ASSERT_TRUE(scene && scatter);
    setInt(scatter, kUSDScatterInstancesParamScatterCount, 200);
    setInt(scatter, kUSDScatterInstancesParamProtoGroups, 2);
    setGroupPattern(scatter, 2, "/World/Nothing");
    setDouble(scatter, NativeKnobRepeat::groupKnobName(kUSDScatterInstancesProtoGroupStem, 2, kUSDScatterInstancesProtoGroupEntryWeight), 3.);

    const Instances instances = instancesOf(scatter);
    ASSERT_EQ(1u, instances.prototypes.size());
    ASSERT_EQ(200u, instances.protoIndices.size());
    for (int index : instances.protoIndices) {
        EXPECT_EQ(0, index);
    }
}

TEST_F(USDScatterInstancesTest, InstancesOfAnEmptyPrimvarGroupAreLeftOut)
{
    NodePtr scene = readScene("    def Mesh \"Ground\"\n    {\n"
                              "        int[] faceVertexCounts = [4]\n"
                              "        int[] faceVertexIndices = [0, 3, 2, 1]\n"
                              "        point3f[] points = [(-1, 0, -1), (1, 0, -1), (1, 0, 1), (-1, 0, 1)]\n"
                              "        float primvars:group = 1 (\n            interpolation = \"constant\"\n        )\n"
                              "    }\n");
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    ASSERT_TRUE(scene && scatter);
    setInt(scatter, kUSDScatterInstancesParamScatterCount, 50);
    setInt(scatter, kUSDScatterInstancesParamProtoGroups, 2);
    setGroupPattern(scatter, 2, "/World/Nothing");
    setChoice(scatter, kUSDScatterInstancesParamProtoGroupMethod, (int)eUSDScatterInstancesProtoGroupPrimvars);
    setString(scatter, kUSDScatterInstancesParamProtoGroupPrimvar, "group");

    const Instances instances = instancesOf(scatter);
    ASSERT_EQ(1u, instances.prototypes.size());
    EXPECT_TRUE(instances.positions.empty());
    EXPECT_TRUE(instances.protoIndices.empty());
    EXPECT_NE(std::string::npos, messageOf(scatter).find("left out")) << messageOf(scatter);
}

TEST_F(USDScatterInstancesTest, ThePointsMaskClearsAroundVisibleInstancesOnly)
{
    NodePtr scene = readScene(planeMesh("Ground", 1.) + maskInstancer());
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    ASSERT_TRUE(scene && scatter);
    setBool(scatter, kUSDScatterInstancesParamEnablePointsMask, true);
    setString(scatter, kUSDScatterInstancesParamPointsMaskPrims, "/World/Mask");
    setDouble(scatter, kUSDScatterInstancesParamPointsMaskRadius, 0.3);

    const Instances instances = instancesOf(scatter);
    ASSERT_GT(instances.positions.size(), 500u);
    EXPECT_LT(instances.positions.size(), 1000u);
    std::size_t nearHidden = 0;
    for (const PXR_NS::GfVec3f& p : instances.positions) {
        EXPECT_GE(p.GetLength(), 0.3f - 1e-4f) << p;
        nearHidden += ((p - PXR_NS::GfVec3f(0.6f, 0.f, 0.6f)).GetLength() < 0.3f) ? 1 : 0;
    }
    EXPECT_GT(nearHidden, 10u);
}

TEST_F(USDScatterInstancesTest, FaceCentroidsPutOneInstanceOnEachFace)
{
    NodePtr scene = readScene(boxMesh("Box", PXR_NS::GfVec3d(-0.5, -0.5, -0.5), PXR_NS::GfVec3d(0.5, 0.5, 0.5)));
    NodePtr scatter = makeScatter(scene, "/World/Box");
    ASSERT_TRUE(scene && scatter);
    setChoice(scatter, kUSDScatterInstancesParamPointCountMethod, (int)eUSDScatterInstancesPointCountFaceCentroids);

    const Instances instances = instancesOf(scatter);
    ASSERT_EQ(6u, instances.positions.size());
    std::set<std::pair<int, int>> faces;
    for (const PXR_NS::GfVec3f& p : instances.positions) {
        int axis = -1;
        for (int a = 0; a < 3; ++a) {
            if (std::fabs(std::fabs(p[a]) - 0.5f) < 1e-4f) {
                axis = a;
            } else {
                EXPECT_NEAR(0., p[a], 1e-4) << p;
            }
        }
        ASSERT_GE(axis, 0) << p;
        faces.insert(std::make_pair(axis, p[axis] > 0.f ? 1 : -1));
    }
    EXPECT_EQ(6u, faces.size());
}

TEST_F(USDScatterInstancesTest, ADensityMapEmptiesItsBlackHalfByDensity)
{
    NodePtr scene = readScene(planeMesh("Ground", 2.));
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    NodePtr map = make(PLUGINID_NATRON_RECTANGLE);
    ASSERT_TRUE(scene && scatter && map);
    setChoice(scatter, kUSDScatterInstancesParamPointCountMethod, (int)eUSDScatterInstancesPointCountDensity);
    setDouble(scatter, kUSDScatterInstancesParamScatterDensity, 20.);
    const std::size_t full = instancesOf(scatter).positions.size();
    EXPECT_GT(full, 200u);
    EXPECT_LT(full, 450u);

    KnobDoublePtr bottomLeft = knob<KnobDouble>(map, kNativeGeneratorParamBottomLeft);
    KnobDoublePtr size = knob<KnobDouble>(map, kNativeGeneratorParamSize);
    KnobColorPtr inside = knob<KnobColor>(map, kRectangleParamColor1);
    ASSERT_TRUE(bottomLeft && size && inside);
    bottomLeft->setValue(320., ViewSpec::all(), 0);
    bottomLeft->setValue(0., ViewSpec::all(), 1);
    size->setValue(320., ViewSpec::all(), 0);
    size->setValue(480., ViewSpec::all(), 1);
    for (int c = 0; c < 4; ++c) {
        inside->setValue(1., ViewSpec::all(), c);
    }
    ASSERT_TRUE(scatter->connectInput(map, kUSDScatterInstancesInputDensityMap));
    setBool(scatter, kUSDScatterInstancesParamEnableScatterDensityMap, true);

    const Instances instances = instancesOf(scatter);
    EXPECT_GT(instances.positions.size(), full / 4);
    EXPECT_LT(instances.positions.size(), full * 3 / 4);
    for (const PXR_NS::GfVec3f& p : instances.positions) {
        EXPECT_GT(p[0], -0.05f);
    }
}

TEST_F(USDScatterInstancesTest, AmbientOcclusionKeepsThePointsNearABox)
{
    const PXR_NS::GfVec3d lo(-0.5, 0., -0.5);
    const PXR_NS::GfVec3d hi(0.5, 1., 0.5);
    NodePtr scene = readScene(planeMesh("Ground", 4.) + boxMesh("Box", lo, hi));
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    ASSERT_TRUE(scene && scatter);
    setBool(scatter, kUSDScatterInstancesParamAmbientOcclusion, true);

    const Instances instances = instancesOf(scatter);
    ASSERT_GT(instances.positions.size(), 10u);
    EXPECT_LT(instances.positions.size(), 200u);
    for (const PXR_NS::GfVec3f& p : instances.positions) {
        EXPECT_LE(boxDistance(lo, hi, PXR_NS::GfVec3d(p)), 1. + 1e-3) << p;
    }
}

TEST_F(USDScatterInstancesTest, CastShadowsClearsTheGroundUnderABox)
{
    NodePtr scene = readScene(planeMesh("Ground", 2.) + boxMesh("Box", PXR_NS::GfVec3d(-0.5, 1., -0.5), PXR_NS::GfVec3d(0.5, 1.5, 0.5)));
    NodePtr scatter = makeScatter(scene, "/World/Ground /World/Box");
    ASSERT_TRUE(scene && scatter);
    setBool(scatter, kUSDScatterInstancesParamUpAxisDirection, true);
    setDouble(scatter, kUSDScatterInstancesParamMaxAngle, 90.);
    setBool(scatter, kUSDScatterInstancesParamCastShadows, true);

    const Instances instances = instancesOf(scatter);
    std::size_t ground = 0;
    for (const PXR_NS::GfVec3f& p : instances.positions) {
        if (std::fabs(p[1]) > 1e-4f) {
            continue;
        }
        ++ground;
        EXPECT_FALSE((std::fabs(p[0]) < 0.45f) && (std::fabs(p[2]) < 0.45f)) << p;
    }
    EXPECT_GT(ground, 300u);
}

TEST_F(USDScatterInstancesTest, SecondInputPrototypesLandUnderThePrototypesRoot)
{
    NodePtr scene = readScene(planeMesh("Ground", 1.));
    NodePtr prototypes = readScene(std::string());
    NodePtr scatter = makeScatter(scene, "/World/Ground");
    ASSERT_TRUE(scene && prototypes && scatter);
    ASSERT_TRUE(scatter->connectInput(prototypes, kUSDScatterInstancesInputPrototypes));
    setInt(scatter, kUSDScatterInstancesParamScatterCount, 20);
    setGroupPattern(scatter, 1, std::string());

    const Instances instances = instancesOf(scatter);
    const PXR_NS::SdfPath root(std::string(kInstancerPath) + "/Prototypes");
    ASSERT_FALSE(instances.prototypes.empty());
    for (const PXR_NS::SdfPath& path : instances.prototypes) {
        EXPECT_EQ(root, path.GetParentPath()) << path;
    }
    ASSERT_EQ(20u, instances.protoIndices.size());
    for (int index : instances.protoIndices) {
        EXPECT_GE(index, 0);
        EXPECT_LT(index, (int)instances.prototypes.size());
    }
}
