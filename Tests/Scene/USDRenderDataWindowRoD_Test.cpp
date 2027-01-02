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

#include <future>
#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda";
const int kWidth = 200;
const int kHeight = 100;
} // anon namespace

class USDRenderDataWindowRoDTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    void build(double xmin, double ymin, double xmax, double ymax)
    {
        reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        ASSERT_NE(reader, nullptr);
        ASSERT_NE(settings, nullptr);
        ASSERT_NE(node, nullptr);
        KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
        ASSERT_NE(file, nullptr);
        file->setValue(std::string(kFixture));
        ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, "/World/Cam", kWidth, kHeight));
        KnobDouble* window = dynamic_cast<KnobDouble*>(settings->getKnobByName(kUSDRenderSettingsParamDataWindow).get());
        ASSERT_NE(window, nullptr);
        window->setValue(xmin, ViewSpec::all(), 0);
        window->setValue(ymin, ViewSpec::all(), 1);
        window->setValue(xmax, ViewSpec::all(), 2);
        window->setValue(ymax, ViewSpec::all(), 3);
        connectNodes(reader, settings, 0, true);
        connectNodes(settings, node, 0, true);

        USDRender* render = dynamic_cast<USDRender*>(node->getEffectInstance().get());
        ASSERT_NE(render, nullptr);
        // The settings are read off the main thread: the main thread is given a provisional summary
        // until a worker has read them.
        std::string error;
        const bool known = std::async(std::launch::async, [render, &error]() {
            std::string id;

            return render->activeRenderer(1., ViewIdx(0), &id, &error); }).get();
        ASSERT_TRUE(known) << error;
        ASSERT_TRUE(render->waitForSettingsReads(10000));
    }

    NodePtr reader;
    NodePtr settings;
    NodePtr node;
};

TEST_F(USDRenderDataWindowRoDTest, CentredHalfWindowIsHalfTheFormatAndTheFormatStaysWhole)
{
    build(0.25, 0.25, 0.75, 0.75);
    USDRender* render = dynamic_cast<USDRender*>(node->getEffectInstance().get());
    ASSERT_NE(render, nullptr);

    RectD rod;
    ASSERT_EQ(eStatusOK, render->getRegionOfDefinition(node->getHashValue(), 1., RenderScale::identity, ViewIdx(0), &rod));
    EXPECT_DOUBLE_EQ(50., rod.x1);
    EXPECT_DOUBLE_EQ(25., rod.y1);
    EXPECT_DOUBLE_EQ(150., rod.x2);
    EXPECT_DOUBLE_EQ(75., rod.y2);

    NodeMetadataConstPtr metadata = render->getMetadata(1., ViewIdx(0));
    ASSERT_TRUE(metadata != nullptr);
    const RectI format = metadata->getOutputFormat();
    EXPECT_EQ(0, format.x1);
    EXPECT_EQ(0, format.y1);
    EXPECT_EQ(kWidth, format.x2);
    EXPECT_EQ(kHeight, format.y2);
}

TEST_F(USDRenderDataWindowRoDTest, OverscanWindowReachesPastTheFormat)
{
    build(-0.1, 0., 1.1, 1.);
    USDRender* render = dynamic_cast<USDRender*>(node->getEffectInstance().get());
    ASSERT_NE(render, nullptr);

    RectD rod;
    ASSERT_EQ(eStatusOK, render->getRegionOfDefinition(node->getHashValue(), 1., RenderScale::identity, ViewIdx(0), &rod));
    EXPECT_DOUBLE_EQ(-20., rod.x1);
    EXPECT_DOUBLE_EQ(0., rod.y1);
    EXPECT_DOUBLE_EQ(220., rod.x2);
    EXPECT_DOUBLE_EQ(100., rod.y2);
}

TEST_F(USDRenderDataWindowRoDTest, FullWindowIsTheFullFormat)
{
    build(0., 0., 1., 1.);
    USDRender* render = dynamic_cast<USDRender*>(node->getEffectInstance().get());
    ASSERT_NE(render, nullptr);

    RectD rod;
    ASSERT_EQ(eStatusOK, render->getRegionOfDefinition(node->getHashValue(), 1., RenderScale::identity, ViewIdx(0), &rod));
    EXPECT_DOUBLE_EQ(0., rod.x1);
    EXPECT_DOUBLE_EQ(0., rod.y1);
    EXPECT_DOUBLE_EQ((double)kWidth, rod.x2);
    EXPECT_DOUBLE_EQ((double)kHeight, rod.y2);
}

TEST_F(USDRenderDataWindowRoDTest, EmptyWindowSetsTheNodeError)
{
    build(0.5, 0.25, 0.5, 0.75);

    const std::list<ImageLayerDesc> colour(1, ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    EXPECT_FALSE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), colour, &planes, &error, false /*byPassCache*/));

    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.contains(QString::fromUtf8("Data Window is empty"))) << message.toStdString();
}
