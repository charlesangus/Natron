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

#include <cmath>
#include <cstddef>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "CyclesTestUtils.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Project.h"
#include "Engine/RenderCatalogue.h"
#include "Engine/RenderCatalogueCapture.h"
#include "Engine/RenderCatalogueJobs.h"
#include "Engine/RenderCatalogueState.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING
using namespace CyclesTestUtils;

namespace {
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/scene-cycles.usda";
const char* const kCamera = "/World/Cam";
const int kSize = 64;
const int kSamples = 16;
// Enough samples that a render is still running when it is stopped right after it starts.
const int kSlowSamples = 1 << 20;
const int kIdleTimeoutMs = 120000;
// Cycles on several threads need not sum a pixel's samples in the same order twice.
const float kChannelTolerance = 0.08f;
const double kDifferingFraction = 0.01;

bool
sameValue(float a,
          float b)
{
    if (std::isnan(a) || std::isnan(b)) {
        return std::isnan(a) && std::isnan(b);
    }
    if (std::isinf(a) || std::isinf(b)) {
        return a == b;
    }

    return std::fabs(a - b) <= kChannelTolerance;
}

std::string
persistentMessage(const NodePtr& node)
{
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);

    return message.toStdString();
}
} // anon namespace

class USDRenderCatalogueTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, fixedSampling(kSamples));
        ASSERT_TRUE(_dir.isValid());
        _catalogue = std::make_shared<RenderCatalogue>(std::make_shared<DirectoryCatalogueStorage>(QDir(_dir.path()).filePath(QString::fromUtf8("store"))));
        _jobs = RenderCatalogueJobs::forApp(getApp().get());
        ASSERT_NE(_jobs, nullptr);
        _jobs->setCatalogue(_catalogue);
    }

    virtual void TearDown() OVERRIDE
    {
        if (_jobs) {
            _jobs->waitForIdle(kIdleTimeoutMs);
            _jobs->setCatalogue(std::shared_ptr<RenderCatalogue>());
        }
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    template <typename KNOB>
    static KNOB* knob(const NodePtr& node,
                      const char* name)
    {
        KNOB* k = dynamic_cast<KNOB*>(node->getKnobByName(name).get());
        EXPECT_TRUE(k != nullptr) << node->getPluginID() << " has no knob " << name;

        return k;
    }

    // The fixture into a USDRenderSettings framing its camera at kSize x kSize, into a USDRender
    // on rendererId. Null after a gtest failure.
    NodePtr createGraph(const std::string& rendererId = kRenderDelegateCyclesId)
    {
        NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!read || !settings || !render) {
            ADD_FAILURE() << "a 3D node is not registered";

            return NodePtr();
        }
        KnobFile* file = knob<KnobFile>(read, kUSDReadParamFile);
        KnobChoice* renderer = knob<KnobChoice>(render, kUSDRenderParamRenderer);
        if (!file || !renderer) {
            return NodePtr();
        }
        file->setValue(std::string(kFixture));
        renderer->setActiveEntry(ChoiceOption(rendererId, rendererId, ""));
        if (renderer->getActiveEntry().id != rendererId) {
            ADD_FAILURE() << "the Renderer menu does not keep " << rendererId;

            return NodePtr();
        }
        connectNodes(read, settings, 0, true);
        connectNodes(settings, render, 0, true);
        if (!RenderSettingsTestUtils::configure(settings, kCamera, kSize, kSize)) {
            return NodePtr();
        }

        return render;
    }

    static USDRender* usdRender(const NodePtr& node)
    {
        return dynamic_cast<USDRender*>(node->getEffectInstance().get());
    }

    // Presses the node's Render To Catalogue button and returns the entry it added, if any.
    std::string press(const NodePtr& node)
    {
        KnobButton* button = knob<KnobButton>(node, kUSDRenderParamRenderToCatalogue);
        if (!button) {
            return std::string();
        }
        const std::size_t before = _catalogue->entries().size();
        button->trigger();
        const std::vector<CatalogueEntry> entries = _catalogue->entries();
        if (entries.size() == before) {
            return std::string();
        }
        EXPECT_EQ(entries.size(), before + 1);

        return entries.back().id;
    }

    CatalogueEntry entryOf(const std::string& id)
    {
        CatalogueEntry entry;
        EXPECT_TRUE(_catalogue->find(id, &entry)) << "no entry " << id;

        return entry;
    }

    // Expects the EXR at path to hold node's present layers, rendered over the format at frame 1.
    void expectEqualsRender(const NodePtr& node,
                            const QString& path)
    {
        RenderCatalogueCapture::ImageData image;
        std::string error;
        ASSERT_TRUE(RenderCatalogueCapture::readImageFile(path, &image, &error)) << error;
        EXPECT_EQ(image.window.x1, 0);
        EXPECT_EQ(image.window.y1, 0);
        EXPECT_EQ(image.window.x2, kSize);
        EXPECT_EQ(image.window.y2, kSize);
        std::list<ImageLayerDesc> layers;
        node->getEffectInstance()->getPresentLayers(1., ViewIdx(0), -1, &layers);
        ASSERT_FALSE(layers.empty());
        std::vector<RenderedPlane> rendered;
        ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), layers, &rendered, &error, false /*byPassCache*/)) << error;
        ASSERT_EQ(image.planes.size(), rendered.size());
        // The EXR keeps its layers in its own order, so each is found by name.
        for (std::size_t p = 0; p < rendered.size(); ++p) {
            const std::string layerId = rendered[p].layer.getLayerID();
            const RenderCatalogueCapture::ImagePlane* found = nullptr;
            for (const RenderCatalogueCapture::ImagePlane& candidate : image.planes) {
                if (candidate.layerId == layerId) {
                    found = &candidate;
                }
            }
            ASSERT_NE(found, nullptr) << "the image has no " << layerId << " layer";
            const RenderCatalogueCapture::ImagePlane& plane = *found;
            EXPECT_EQ(plane.channels, rendered[p].channels);
            ASSERT_EQ(plane.pixels.size(), rendered[p].pixels.size()) << plane.layerId;
            std::size_t differing = 0;
            for (std::size_t i = 0; i < plane.pixels.size(); ++i) {
                differing += sameValue(plane.pixels[i], rendered[p].pixels[i]) ? 0 : 1;
            }
            EXPECT_LE((double)differing, kDifferingFraction * (double)plane.pixels.size()) << plane.layerId;
        }
    }

    QTemporaryDir _dir;
    std::shared_ptr<RenderCatalogue> _catalogue;
    std::shared_ptr<RenderCatalogueJobs> _jobs;
};

TEST_F(USDRenderCatalogueTest, TheButtonIsHashExemptAndRendersNoViewer)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_NE(node, nullptr);
    KnobButton* button = knob<KnobButton>(node, kUSDRenderParamRenderToCatalogue);
    ASSERT_NE(button, nullptr);
    EXPECT_EQ(button->getLabel(), std::string("Render To Catalogue"));
    EXPECT_TRUE(button->isHashExempt());
    EXPECT_FALSE(button->getEvaluateOnChange());
}

TEST_F(USDRenderCatalogueTest, PressingAddsALiveEntryThatEndsWithTheFullRender)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr node = createGraph();
    ASSERT_NE(node, nullptr);
    const std::string id = press(node);
    ASSERT_FALSE(id.empty()) << persistentMessage(node);
    {
        const CatalogueEntry entry = entryOf(id);
        EXPECT_TRUE(entry.live || !_jobs->isJobRunning(id));
        EXPECT_EQ(entry.sourceNodeId, node->getNodeId());
    }
    ASSERT_TRUE(_jobs->waitForIdle(kIdleTimeoutMs));

    const CatalogueEntry entry = entryOf(id);
    EXPECT_FALSE(entry.live);
    EXPECT_FALSE(entry.graphPath.empty());
    EXPECT_FALSE(entry.incomplete);
    EXPECT_EQ(entry.status, eCatalogueEntryStatusComplete) << entry.statusMessage;
    EXPECT_EQ(entry.width, kSize);
    EXPECT_EQ(entry.height, kSize);
    EXPECT_DOUBLE_EQ(entry.frame, 1.);
    ASSERT_FALSE(entry.imagePath.empty());
    EXPECT_TRUE(QFileInfo::exists(_catalogue->absolutePath(entry.thumbnailPath)));
    expectEqualsRender(node, _catalogue->absolutePath(entry.imagePath));

    std::vector<std::byte> bytes;
    std::string error;
    ASSERT_TRUE(RenderCatalogueState::readGraphState(*_catalogue->storage(), id, &bytes, &error)) << error;
    EXPECT_TRUE(RenderCatalogueState::matchesGraphState(getApp()->getProject(), bytes));
}

TEST_F(USDRenderCatalogueTest, PressingTwiceRendersTwoEntries)
{
    if (!cyclesOrSkip()) {
        return;
    }
    NodePtr node = createGraph();
    ASSERT_NE(node, nullptr);
    const std::string first = press(node);
    const std::string second = press(node);
    ASSERT_FALSE(first.empty());
    ASSERT_FALSE(second.empty());
    EXPECT_NE(first, second);
    ASSERT_TRUE(_jobs->waitForIdle(kIdleTimeoutMs));
    EXPECT_EQ(entryOf(first).status, eCatalogueEntryStatusComplete);
    EXPECT_EQ(entryOf(second).status, eCatalogueEntryStatusComplete);
}

TEST_F(USDRenderCatalogueTest, StoppingKeepsNoImage)
{
    if (!cyclesOrSkip()) {
        return;
    }
    HydraRender::setRendererSettings(kRenderDelegateCyclesId, fixedSampling(kSlowSamples));
    NodePtr node = createGraph();
    ASSERT_NE(node, nullptr);
    const std::string id = press(node);
    ASSERT_FALSE(id.empty()) << persistentMessage(node);
    EXPECT_TRUE(_jobs->stopJob(id));
    ASSERT_TRUE(_jobs->waitForIdle(kIdleTimeoutMs));

    const CatalogueEntry entry = entryOf(id);
    EXPECT_FALSE(entry.live);
    EXPECT_EQ(entry.status, eCatalogueEntryStatusStopped) << entry.statusMessage;
    EXPECT_TRUE(entry.imagePath.empty());
    EXPECT_FALSE(QFileInfo::exists(_catalogue->absolutePath(CatalogueEntry::imageMember(id))));
    EXPECT_FALSE(_jobs->stopJob(id));
}

TEST_F(USDRenderCatalogueTest, AMissingRendererAddsNoEntry)
{
    NodePtr node = createGraph("HdNoSuchRendererPlugin");
    ASSERT_NE(node, nullptr);
    EXPECT_TRUE(press(node).empty());
    EXPECT_TRUE(_catalogue->entries().empty());
    EXPECT_TRUE(node->hasPersistentMessage());
    EXPECT_NE(persistentMessage(node).find("HdNoSuchRendererPlugin"), std::string::npos) << persistentMessage(node);

    std::string error;
    EXPECT_TRUE(usdRender(node)->renderToCatalogue(1., ViewIdx(0), &error).empty());
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(_catalogue->entries().empty());
}
