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
#include <cmath>
#include <fstream>
#include <iostream>
#include <list>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include <pxr/base/gf/vec3d.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>

#include "GeometrySettingsRenderTestUtils.h"
#include "Scene/MoonRayShaderTestUtils.h"

#include "Engine/Nodes/Scene/USDRenderGeometrySettings.h"

NATRON_NAMESPACE_USING
using namespace GeometrySettingsRenderTestUtils;

namespace {
// A difference two renders of one scene with the same seed stay well under.
const double kChangedMean = 0.01;

struct Frame {
    std::vector<float> rgba;
    std::string warning;
};

// Two upright cards in front of the ball, wound opposite ways, so that from the camera one shows its
// front and the other its back.
const char* const kCards = "    def Mesh \"CardLeft\"\n"
                           "    {\n"
                           "        int[] faceVertexCounts = [4]\n"
                           "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                           "        point3f[] points = [(-3, 0.2, 3), (-3, 1.2, 3), (-2, 1.2, 3), (-2, 0.2, 3)]\n"
                           "        rel material:binding = </World/Materials/Ground>\n"
                           "    }\n"
                           "    def Mesh \"CardRight\"\n"
                           "    {\n"
                           "        int[] faceVertexCounts = [4]\n"
                           "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                           "        point3f[] points = [(2, 0.2, 3), (3, 0.2, 3), (3, 1.2, 3), (2, 1.2, 3)]\n"
                           "        rel material:binding = </World/Materials/Ground>\n"
                           "    }\n";
} // anon namespace

class USDRenderMoonRayGeometrySettingsTest
    : public MoonRayShaderTestUtils::MoonRayShaderTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        _geometry.reset();
        MoonRayShaderTestUtils::MoonRayShaderTest::TearDown();
    }

    // Each layer gets a path of its own: the layer registry hands back a layer still open under
    // the same path with its old contents.
    bool write(const std::string& text,
               std::string* path)
    {
        if (!_dir.isValid()) {
            ADD_FAILURE() << "no temporary directory";

            return false;
        }
        *path = (_dir.path() + QString::fromUtf8("/layer") + QString::number(_files++) + QString::fromUtf8(".usda")).toStdString();
        std::ofstream out(path->c_str());
        out << text;
        if (!out) {
            ADD_FAILURE() << "cannot write " << *path;

            return false;
        }
        out.close();
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(*path);
        if (!stage || !stage->GetPrimAtPath(PXR_NS::SdfPath(kGround))) {
            ADD_FAILURE() << *path << " does not compose over the fixture:\n"
                          << text;

            return false;
        }

        return true;
    }

    // USDRead -> USDRenderGeometrySettings -> USDRenderSettings -> USDRender with MoonRay.
    bool makeGraph()
    {
        _read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        _geometry = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERGEOMETRYSETTINGS));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        _render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!_read || !_geometry || !settings || !_render) {
            ADD_FAILURE() << "a 3D node is not registered";

            return false;
        }
        KnobChoice* renderer = dynamic_cast<KnobChoice*>(_render->getKnobByName(kUSDRenderParamRenderer).get());
        if (!renderer || !selectEntry(renderer, kMoonRayRendererId)) {
            ADD_FAILURE() << "the Renderer menu has no " << kMoonRayRendererId;

            return false;
        }
        connectNodes(_read, _geometry, 0, true);
        connectNodes(_geometry, settings, 0, true);
        connectNodes(settings, _render, 0, true);

        return RenderSettingsTestUtils::configure(settings, kCamera, kWidth, kHeight);
    }

    // Renders a layer over the fixture with world inside /World, the settings node authoring edit,
    // or nothing when it is null. False after a gtest failure.
    bool render(const std::string& world,
                const Edit* edit,
                Frame* out)
    {
        std::string path;
        if (!write(layerText(world), &path)) {
            return false;
        }
        if (!_render && !makeGraph()) {
            return false;
        }
        if (!applyEdit(_geometry, edit)) {
            return false;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(_read->getKnobByName(kUSDReadParamFile).get());
        if (!file) {
            ADD_FAILURE() << "USDRead lacks the file knob";

            return false;
        }
        file->setValue(path);

        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        bool rendered = false;
        appPTR->clearAllCaches();
        // clearAllCaches() belongs to the main thread, while renders run off it as they do outside the tests.
        std::thread worker([&]() {
            rendered = renderNodePlanesDirect(_render, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), layers, &planes, &error, false /*byPassCache*/);
        });
        worker.join();
        appPTR->clearAllCaches();
        if (!rendered || (planes.size() != 1) || (planes[0].pixels.size() != (std::size_t)kWidth * (std::size_t)kHeight * 4)) {
            ADD_FAILURE() << (rendered ? std::string() : "renderRoI failed: " + error + "; ") << "the render gave no " << kWidth << " x " << kHeight << " RGBA plane";

            return false;
        }
        out->rgba = planes[0].pixels;
        QString message;
        int type = (int)eMessageTypeInfo;
        _render->getPersistentMessage(&message, &type, false);
        out->warning = ((type == (int)eMessageTypeWarning) || (type == (int)eMessageTypeError)) ? message.toStdString() : std::string();

        return true;
    }

    NodePtr _geometry;
    QTemporaryDir _dir;
    int _files = 0;
};

TEST_F(USDRenderMoonRayGeometrySettingsTest, CameraVisibilityOffHidesTheBallButKeepsItsShadow)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    Region ball, shadow, open;
    ASSERT_TRUE(ballRegion(&ball));
    ASSERT_TRUE(shadowRegion(&shadow));
    ASSERT_TRUE(openGroundRegion(&open));

    const Edit hide { kBall, "camera", 0. };
    Frame reference;
    Frame hidden;
    ASSERT_TRUE(render(std::string(), nullptr, &reference));
    ASSERT_TRUE(render(std::string(), &hide, &hidden));
    EXPECT_TRUE(reference.warning.empty()) << reference.warning;
    EXPECT_TRUE(hidden.warning.empty()) << hidden.warning;

    const double lit = regionMean(reference.rgba, open);
    std::cout << "[   INFO   ] ball " << ball << ": green " << regionGreen(reference.rgba, ball) << " seen, " << regionGreen(hidden.rgba, ball)
              << " hidden; shadow " << shadow << ": mean " << regionMean(reference.rgba, shadow) << " seen, " << regionMean(hidden.rgba, shadow)
              << " hidden; open ground " << lit << std::endl;
    EXPECT_GT(regionDifference(reference.rgba, hidden.rgba, ball), 5. * kChangedMean);
    EXPECT_GT(regionGreen(hidden.rgba, ball), 2. * regionGreen(reference.rgba, ball));
    EXPECT_LT(regionMean(reference.rgba, shadow), 0.6 * lit) << "the ball casts no shadow to keep";
    EXPECT_LT(regionMean(hidden.rgba, shadow), 0.6 * lit);
    EXPECT_NEAR(regionMean(reference.rgba, shadow), regionMean(hidden.rgba, shadow), 0.15 * lit);
}

// MoonRay has no holdout flag on geometry: the holdout is a cutout material that only camera rays
// see, so the ball still casts its shadow.
TEST_F(USDRenderMoonRayGeometrySettingsTest, HoldoutCutsTheBallOutButKeepsItsShadow)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    Region ball, shadow, open;
    ASSERT_TRUE(ballRegion(&ball));
    ASSERT_TRUE(shadowRegion(&shadow));
    ASSERT_TRUE(openGroundRegion(&open));

    const Edit holdout { kBall, kUSDRenderGeometrySettingsParamHoldout, 1. };
    Frame reference;
    Frame held;
    ASSERT_TRUE(render(std::string(), nullptr, &reference));
    ASSERT_TRUE(render(std::string(), &holdout, &held));
    EXPECT_TRUE(held.warning.empty()) << held.warning;

    const double lit = regionMean(reference.rgba, open);
    std::cout << "[   INFO   ] ball " << ball << ": alpha " << regionAlpha(reference.rgba, ball) << " without holdout, " << regionAlpha(held.rgba, ball)
              << " with; shadow " << shadow << ": mean " << regionMean(reference.rgba, shadow) << " without, " << regionMean(held.rgba, shadow)
              << " with; open ground " << lit << std::endl;
    EXPECT_GT(regionAlpha(reference.rgba, ball), 0.95);
    EXPECT_LT(regionAlpha(held.rgba, ball), 0.05);
    EXPECT_GT(regionAlpha(held.rgba, open), 0.95) << "the holdout reached the ground";
    EXPECT_LT(regionMean(held.rgba, shadow), 0.6 * lit);
    EXPECT_NEAR(regionMean(reference.rgba, shadow), regionMean(held.rgba, shadow), 0.15 * lit);
}

// MoonRay draws meshes from both sides by default; single sided drops whichever card the camera
// sees from behind and leaves the other. Which one that is depends on the winding convention, so
// the test only asks that exactly one of them goes.
TEST_F(USDRenderMoonRayGeometrySettingsTest, SingleSidedDropsTheCardSeenFromBehind)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    Region left, right;
    ASSERT_TRUE(projectedRegion(PXR_NS::GfVec3d(-2.9, 0.3, 3.), PXR_NS::GfVec3d(-2.1, 1.1, 3.), &left));
    ASSERT_TRUE(projectedRegion(PXR_NS::GfVec3d(2.1, 0.3, 3.), PXR_NS::GfVec3d(2.9, 1.1, 3.), &right));

    const Edit single { "/World/Card*", "doubleSided", 1. };
    Frame both;
    Frame front;
    ASSERT_TRUE(render(kCards, nullptr, &both));
    ASSERT_TRUE(render(kCards, &single, &front));
    EXPECT_TRUE(front.warning.empty()) << front.warning;

    const double leftChange = regionDifference(both.rgba, front.rgba, left);
    const double rightChange = regionDifference(both.rgba, front.rgba, right);
    std::cout << "[   INFO   ] single sided changes the left card " << left << " by " << leftChange << " and the right card " << right << " by "
              << rightChange << std::endl;
    EXPECT_GT(std::max(leftChange, rightChange), kChangedMean);
    EXPECT_LT(std::min(leftChange, rightChange), 0.5 * std::max(leftChange, rightChange));
}
