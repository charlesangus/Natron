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
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Geo/FrustumCullTest.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/GeoCameraProjection.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDFrustumCull.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

// The aperture has the format's 4:3 shape, so the frame is the aperture whatever the fit.
const double kFocalLength = 20.;
const double kHorizontalAperture = 41.;
const double kVerticalAperture = 30.75;
const double kCameraHeight = 5.;
const double kAspect = 640. / 480.;

// The instancer's parent is moved by this, so positions are tested in world space.
const std::array<double, 3> kParentTranslate = { 1., 0., -2. };

// A 21 by 21 grid on the XZ plane, partly behind the camera and partly beside its view.
std::vector<std::array<double, 3>>
gridPositions()
{
    std::vector<std::array<double, 3>> positions;
    for (int i = 0; i < 21; ++i) {
        for (int j = 0; j < 21; ++j) {
            positions.push_back({ -20. + 2. * j, 0., -40. + 2.5 * i });
        }
    }

    return positions;
}

std::vector<std::int64_t>
sorted(const PXR_NS::VtInt64Array& values)
{
    std::vector<std::int64_t> out(values.cbegin(), values.cend());
    std::sort(out.begin(), out.end());

    return out;
}

class USDFrustumCullTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        getApp()->getProject()->setAutoSetProjectFormatEnabled(true);
        getApp()->getProject()->setOrAddProjectFormat(Format(0, 0, 640, 480, "usdFrustumCull640x480", 1.));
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
                            const char* name)
    {
        return std::dynamic_pointer_cast<K>(node->getKnobByName(name));
    }

    // A USDRead of /World/Instancer, a point instancer at gridPositions(), with the given ids and
    // invisibleIds lines when not empty.
    NodePtr readInstancer(const std::string& idsLine,
                          const std::string& invisibleIdsLine)
    {
        static std::atomic<int> counter(0);
        const std::filesystem::path path = std::filesystem::temp_directory_path()
            / ("usd_frustum_cull_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".usda");
        std::ostringstream positions;
        const std::vector<std::array<double, 3>> grid = gridPositions();
        for (std::size_t i = 0; i < grid.size(); ++i) {
            positions << (i ? ", " : "") << "(" << grid[i][0] << ", " << grid[i][1] << ", " << grid[i][2] << ")";
        }
        std::ostringstream protoIndices;
        for (std::size_t i = 0; i < grid.size(); ++i) {
            protoIndices << (i ? ", " : "") << 0;
        }
        {
            std::ofstream file(path);
            file << "#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n"
                 << "def Xform \"World\"\n{\n"
                 << "    double3 xformOp:translate = (" << kParentTranslate[0] << ", " << kParentTranslate[1] << ", " << kParentTranslate[2] << ")\n"
                 << "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                 << "    def PointInstancer \"Instancer\"\n    {\n"
                 << "        point3f[] positions = [" << positions.str() << "]\n"
                 << "        int[] protoIndices = [" << protoIndices.str() << "]\n"
                 << "        rel prototypes = </World/Instancer/Proto>\n"
                 << (idsLine.empty() ? std::string() : "        " + idsLine + "\n")
                 << (invisibleIdsLine.empty() ? std::string() : "        " + invisibleIdsLine + "\n")
                 << "        def Sphere \"Proto\"\n        {\n            double radius = 0.1\n        }\n"
                 << "    }\n}\n";
        }
        _files.push_back(path);
        NodePtr node = make(PLUGINID_NATRON_USDREAD);
        if (node) {
            KnobFilePtr file = knob<KnobFile>(node, kUSDReadParamFile);
            EXPECT_TRUE(bool(file));
            if (file) {
                file->setValue(path.string());
            }
        }

        return node;
    }

    // The instancer merged with a camera above the grid, culled by a USDFrustumCull.
    void makeSetup(const std::string& idsLine = std::string(),
                   const std::string& invisibleIdsLine = std::string())
    {
        NodePtr read = readInstancer(idsLine, invisibleIdsLine);
        _camera = make(PLUGINID_NATRON_USDCAMERA);
        ASSERT_TRUE(read && _camera);
        KnobDoublePtr translate = knob<KnobDouble>(_camera, kSceneParamTranslate);
        KnobDoublePtr focal = knob<KnobDouble>(_camera, kUSDCameraParamFocalLength);
        KnobDoublePtr horizontal = knob<KnobDouble>(_camera, kUSDCameraParamHorizontalAperture);
        KnobDoublePtr vertical = knob<KnobDouble>(_camera, kUSDCameraParamVerticalAperture);
        ASSERT_TRUE(translate && focal && horizontal && vertical);
        translate->setValue(kCameraHeight, ViewSpec::all(), 1);
        focal->setValue(kFocalLength);
        horizontal->setValue(kHorizontalAperture);
        vertical->setValue(kVerticalAperture);

        NodePtr merge = make(PLUGINID_NATRON_USDMERGE);
        ASSERT_TRUE(bool(merge));
        ASSERT_TRUE(merge->connectInput(read, 0));
        ASSERT_TRUE(merge->connectInput(_camera, 1));

        _cull = make(PLUGINID_NATRON_USDFRUSTUMCULL);
        ASSERT_TRUE(bool(_cull));
        ASSERT_TRUE(_cull->connectInput(merge, 0));
        KnobStringPtr pattern = knob<KnobString>(_cull, kUSDFrustumCullParamPointInstancers);
        ASSERT_TRUE(bool(pattern));
        pattern->setValue(std::string("/World/Instancer"));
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

    // The ids the shared test culls on payload's camera at frame, among gridPositions() with the
    // given ids, besides those in alreadyInvisible.
    std::vector<std::int64_t> expectedInvisible(const ScenePayload& payload,
                                                double frame,
                                                const std::vector<std::int64_t>& ids,
                                                const std::vector<std::int64_t>& alreadyInvisible)
    {
        std::array<double, 16> cameraToWorld {};
        std::array<double, 16> cameraToFrame {};
        std::string usedPath;
        std::string error;
        EXPECT_TRUE(GeoCameraProjection::cameraMatrices(payload, std::string(), frame, getApp()->getProjectFrameRate(), kAspect, 0,
                                                        &cameraToWorld, &cameraToFrame, &usedPath, &error, SceneLoadSet::everything()))
            << error;
        const std::optional<FrustumCullTest> test = FrustumCullTest::create(cameraToWorld, cameraToFrame, FrustumCullParams());
        EXPECT_TRUE(bool(test));
        std::vector<std::int64_t> invisible = alreadyInvisible;
        if (!test) {
            return invisible;
        }
        const std::vector<std::array<double, 3>> grid = gridPositions();
        for (std::size_t i = 0; i < grid.size(); ++i) {
            const std::array<double, 3> world = { grid[i][0] + kParentTranslate[0], grid[i][1] + kParentTranslate[1], grid[i][2] + kParentTranslate[2] };
            if (test->culled(world)) {
                invisible.push_back(ids.empty() ? (std::int64_t)i : ids[i]);
            }
        }
        std::sort(invisible.begin(), invisible.end());
        invisible.erase(std::unique(invisible.begin(), invisible.end()), invisible.end());

        return invisible;
    }

    // The output's invisibleIds attribute, read with the stage borrowed into *lease.
    PXR_NS::UsdAttribute invisibleIdsOf(const ScenePayload& payload,
                                        SceneQueryPool::Lease* lease)
    {
        std::string error;
        *lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        const PXR_NS::UsdStageRefPtr stage = lease->getStage();
        EXPECT_TRUE(bool(stage)) << error;
        if (!stage) {
            return PXR_NS::UsdAttribute();
        }
        const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Instancer")));
        EXPECT_TRUE(bool(instancer));

        return instancer ? instancer.GetInvisibleIdsAttr() : PXR_NS::UsdAttribute();
    }

    std::vector<NodePtr> _nodes;
    std::vector<std::filesystem::path> _files;
    NodePtr _camera;
    NodePtr _cull;
};

} // anonymous namespace

TEST_F(USDFrustumCullTest, CulledIdsMatchTheSharedTestOnTheSamePoints)
{
    makeSetup();
    ASSERT_TRUE(bool(_cull));
    const ScenePayload output = evaluate(_cull);
    const std::vector<std::int64_t> expected = expectedInvisible(output, 1., std::vector<std::int64_t>(), std::vector<std::int64_t>());
    ASSERT_FALSE(expected.empty());
    ASSERT_LT(expected.size(), gridPositions().size());

    SceneQueryPool::Lease lease;
    const PXR_NS::UsdAttribute attribute = invisibleIdsOf(output, &lease);
    ASSERT_TRUE(bool(attribute));
    PXR_NS::VtInt64Array invisible;
    ASSERT_TRUE(attribute.Get(&invisible, PXR_NS::UsdTimeCode::Default()));
    EXPECT_EQ(expected, sorted(invisible));
}

TEST_F(USDFrustumCullTest, AuthoredIdsAreHonoured)
{
    std::vector<std::int64_t> ids;
    std::ostringstream line;
    line << "int64[] ids = [";
    for (std::size_t i = 0; i < gridPositions().size(); ++i) {
        ids.push_back(1000 + 3 * (std::int64_t)i);
        line << (i ? ", " : "") << ids.back();
    }
    line << "]";
    makeSetup(line.str());
    ASSERT_TRUE(bool(_cull));
    const ScenePayload output = evaluate(_cull);
    const std::vector<std::int64_t> expected = expectedInvisible(output, 1., ids, std::vector<std::int64_t>());
    ASSERT_FALSE(expected.empty());

    SceneQueryPool::Lease lease;
    const PXR_NS::UsdAttribute attribute = invisibleIdsOf(output, &lease);
    ASSERT_TRUE(bool(attribute));
    PXR_NS::VtInt64Array invisible;
    ASSERT_TRUE(attribute.Get(&invisible, PXR_NS::UsdTimeCode::Default()));
    EXPECT_EQ(expected, sorted(invisible));
    EXPECT_GE(sorted(invisible).front(), 1000);
}

TEST_F(USDFrustumCullTest, IdsAlreadyInvisibleStaySo)
{
    // Row 8, column 10 is at (1, 0, -22) in the world, well inside the view, so only the
    // invisibleIds already there hide it.
    const std::int64_t ahead = 8 * 21 + 10;
    makeSetup(std::string(), "int64[] invisibleIds = [" + std::to_string(ahead) + "]");
    ASSERT_TRUE(bool(_cull));
    const ScenePayload output = evaluate(_cull);
    const std::vector<std::int64_t> culled = expectedInvisible(output, 1., std::vector<std::int64_t>(), std::vector<std::int64_t>());
    ASSERT_TRUE(std::find(culled.begin(), culled.end(), ahead) == culled.end());
    const std::vector<std::int64_t> expected = expectedInvisible(output, 1., std::vector<std::int64_t>(), std::vector<std::int64_t>(1, ahead));

    SceneQueryPool::Lease lease;
    const PXR_NS::UsdAttribute attribute = invisibleIdsOf(output, &lease);
    ASSERT_TRUE(bool(attribute));
    PXR_NS::VtInt64Array invisible;
    ASSERT_TRUE(attribute.Get(&invisible, PXR_NS::UsdTimeCode::Default()));
    EXPECT_EQ(expected, sorted(invisible));
}

TEST_F(USDFrustumCullTest, AnimatedCameraGivesDifferentSamplesOnTwoFrames)
{
    makeSetup();
    ASSERT_TRUE(bool(_cull));
    double first = 0., last = 0.;
    getApp()->getFrameRange(&first, &last);
    ASSERT_LE(first, 1.);
    ASSERT_GE(last, 10.);
    KnobDoublePtr translate = knob<KnobDouble>(_camera, kSceneParamTranslate);
    ASSERT_TRUE(bool(translate));
    translate->setValueAtTime(1., 0., ViewSpec::all(), 2);
    translate->setValueAtTime(10., 30., ViewSpec::all(), 2);

    const ScenePayload output = evaluate(_cull);
    const double fps = getApp()->getProjectFrameRate();
    const std::vector<std::int64_t> expected1 = expectedInvisible(output, 1., std::vector<std::int64_t>(), std::vector<std::int64_t>());
    const std::vector<std::int64_t> expected10 = expectedInvisible(output, 10., std::vector<std::int64_t>(), std::vector<std::int64_t>());
    ASSERT_NE(expected1, expected10);

    SceneQueryPool::Lease lease;
    const PXR_NS::UsdAttribute attribute = invisibleIdsOf(output, &lease);
    ASSERT_TRUE(bool(attribute));
    EXPECT_GT(attribute.GetNumTimeSamples(), (std::size_t)1);
    PXR_NS::VtInt64Array invisible1;
    PXR_NS::VtInt64Array invisible10;
    ASSERT_TRUE(attribute.Get(&invisible1, PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(output, 1., fps))));
    ASSERT_TRUE(attribute.Get(&invisible10, PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(output, 10., fps))));
    EXPECT_EQ(expected1, sorted(invisible1));
    EXPECT_EQ(expected10, sorted(invisible10));
}

TEST_F(USDFrustumCullTest, StaticSetupAuthorsNoTimeSamples)
{
    makeSetup();
    ASSERT_TRUE(bool(_cull));
    const ScenePayload output = evaluate(_cull);

    SceneQueryPool::Lease lease;
    const PXR_NS::UsdAttribute attribute = invisibleIdsOf(output, &lease);
    ASSERT_TRUE(bool(attribute));
    EXPECT_TRUE(attribute.HasAuthoredValue());
    EXPECT_EQ((std::size_t)0, attribute.GetNumTimeSamples());
}

TEST_F(USDFrustumCullTest, PatternMatchingNoInstancerPassesTheSceneThrough)
{
    makeSetup();
    ASSERT_TRUE(bool(_cull));
    KnobStringPtr pattern = knob<KnobString>(_cull, kUSDFrustumCullParamPointInstancers);
    ASSERT_TRUE(bool(pattern));
    pattern->setValue(std::string("/World"));
    const ScenePayload output = evaluate(_cull);

    SceneQueryPool::Lease lease;
    const PXR_NS::UsdAttribute attribute = invisibleIdsOf(output, &lease);
    ASSERT_TRUE(bool(attribute));
    EXPECT_FALSE(attribute.HasAuthoredValue());
}
