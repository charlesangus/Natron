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

#include <atomic>
#include <list>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QObject>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Deep/DeepWrite.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/Project.h"
#include "Engine/RenderCatalogue.h"
#include "Engine/RenderCatalogueCapture.h"
#include "Engine/RenderCatalogueJobs.h"
#include "Engine/RenderCatalogueState.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const int kIdleTimeoutMs = 60000;
}

class RenderCatalogueJobsTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        ASSERT_TRUE(_dir.isValid());
        _catalogue = std::make_shared<RenderCatalogue>(std::make_shared<DirectoryCatalogueStorage>(QDir(_dir.path()).filePath(QString::fromUtf8("store"))));
        _jobs = RenderCatalogueJobs::forApp(getApp().get());
        ASSERT_NE(_jobs, nullptr);
        _jobs->setCatalogue(_catalogue);
        _jobs->setEnabled(true);
    }

    virtual void TearDown() OVERRIDE
    {
        if (_jobs) {
            _jobs->waitForIdle(kIdleTimeoutMs);
            _jobs->setEnabled(false);
            _jobs->setCatalogue(std::shared_ptr<RenderCatalogue>());
        }
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    // CheckerBoard into a NativeWrite writing uncompressed float EXRs named by frame.
    NodePtr checkerWriter()
    {
        NodePtr checker = createNode(QString::fromUtf8(PLUGINID_NATRON_CHECKERBOARD));
        EXPECT_NE(checker, nullptr);
        NodePtr writer = createNativeWriter(QDir(_dir.path()).filePath(QString::fromUtf8("frame_####.exr")).toStdString());
        EXPECT_NE(writer, nullptr);
        if (!checker || !writer) {
            return NodePtr();
        }
        connectNodes(checker, writer, 0, true);
        KnobChoice* partSplitting = dynamic_cast<KnobChoice*>(writer->getKnobByName("partSplitting").get());
        KnobChoice* bitDepth = dynamic_cast<KnobChoice*>(writer->getKnobByName("bitDepth").get());
        KnobChoice* compression = dynamic_cast<KnobChoice*>(writer->getKnobByName("compression").get());
        KnobChannelSet* channels = dynamic_cast<KnobChannelSet*>(writer->getKnobByName(kNodeParamChannelSet).get());
        EXPECT_TRUE((partSplitting != NULL) && (bitDepth != NULL) && (compression != NULL) && (channels != NULL));
        if (partSplitting && bitDepth && compression && channels) {
            partSplitting->setValueFromID("single", 0);
            bitDepth->setValueFromID("32f", 0);
            compression->setValueFromID("none", 0);
            channels->setAll();
        }

        return writer;
    }

    static AppInstance::RenderWork workFor(const NodePtr& writer,
                                           int first,
                                           int last)
    {
        return AppInstance::RenderWork(dynamic_cast<OutputEffectInstance*>(writer->getEffectInstance().get()), first, last, 1, false);
    }

    void renderBlocking(const AppInstance::RenderWork& work)
    {
        std::list<AppInstance::RenderWork> works;
        works.push_back(work);
        getApp()->startWritersRendering(eRenderModeBlocking, works);
        EXPECT_TRUE(_jobs->waitForIdle(kIdleTimeoutMs));
    }

    QString writtenFrame(int frame) const
    {
        return QDir(_dir.path()).filePath(QString::fromUtf8("frame_%1.exr").arg(frame, 4, 10, QChar::fromLatin1('0')));
    }

    void expectSameImage(const QString& a,
                         const QString& b)
    {
        RenderCatalogueCapture::ImageData imageA;
        RenderCatalogueCapture::ImageData imageB;
        std::string error;
        ASSERT_TRUE(RenderCatalogueCapture::readImageFile(a, &imageA, &error)) << error;
        ASSERT_TRUE(RenderCatalogueCapture::readImageFile(b, &imageB, &error)) << error;
        EXPECT_EQ(imageA.window.width(), imageB.window.width());
        EXPECT_EQ(imageA.window.height(), imageB.window.height());
        ASSERT_EQ(imageA.planes.size(), imageB.planes.size());
        for (std::size_t p = 0; p < imageA.planes.size(); ++p) {
            EXPECT_EQ(imageA.planes[p].channels, imageB.planes[p].channels);
            EXPECT_TRUE(imageA.planes[p].pixels == imageB.planes[p].pixels) << imageA.planes[p].layerId;
        }
    }

    QTemporaryDir _dir;
    std::shared_ptr<RenderCatalogue> _catalogue;
    std::shared_ptr<RenderCatalogueJobs> _jobs;
};

TEST_F(RenderCatalogueJobsTest, BlockingRenderFollowsTheTimelineFrame)
{
    NodePtr writer = checkerWriter();
    ASSERT_NE(writer, nullptr);
    getApp()->getTimeLine()->seekFrame(2, false, NULL, eTimelineChangeReasonOtherSeek);

    renderBlocking(workFor(writer, 1, 3));

    const std::vector<CatalogueEntry> entries = _catalogue->entries();
    ASSERT_EQ(entries.size(), 1u);
    const CatalogueEntry& entry = entries.front();
    EXPECT_FALSE(entry.live);
    EXPECT_EQ(entry.status, eCatalogueEntryStatusComplete) << entry.statusMessage;
    EXPECT_EQ(entry.frame, 2.);
    EXPECT_EQ(entry.sourceNodeId, writer->getNodeId());
    EXPECT_FALSE(entry.imagePath.empty());
    EXPECT_FALSE(entry.thumbnailPath.empty());
    expectSameImage(_catalogue->absolutePath(entry.imagePath), writtenFrame(2));

    std::vector<std::byte> stored;
    std::string error;
    ASSERT_TRUE(RenderCatalogueState::readGraphState(*_catalogue->storage(), entry.id, &stored, &error)) << error;
    EXPECT_TRUE(RenderCatalogueState::matchesGraphState(getApp()->getProject(), stored));

    RenderCatalogue reloaded(std::make_shared<DirectoryCatalogueStorage>(_catalogue->storage()->root()));
    std::vector<std::string> warnings;
    ASSERT_TRUE(reloaded.load(&warnings, &error)) << error;
    EXPECT_TRUE(warnings.empty());
    ASSERT_EQ(reloaded.entries().size(), 1u);
    EXPECT_FALSE(reloaded.entries().front().imageMissing);
}

TEST_F(RenderCatalogueJobsTest, TimelineOutsideTheRangeFollowsTheFirstFrame)
{
    NodePtr writer = checkerWriter();
    ASSERT_NE(writer, nullptr);
    getApp()->getTimeLine()->seekFrame(10, false, NULL, eTimelineChangeReasonOtherSeek);

    renderBlocking(workFor(writer, 1, 2));

    const std::vector<CatalogueEntry> entries = _catalogue->entries();
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries.front().frame, 1.);
}

TEST_F(RenderCatalogueJobsTest, WritersOfNoImageAddNoEntry)
{
    NodePtr deepWrite = createNode(QString::fromUtf8(PLUGINID_NATRON_DEEPWRITE));
    ASSERT_NE(deepWrite, nullptr);
    ASSERT_TRUE(dynamic_cast<OutputEffectInstance*>(deepWrite->getEffectInstance().get()) != NULL);

    EXPECT_TRUE(_jobs->watchRender(workFor(deepWrite, 1, 1), ProcessHandlerPtr(), QString()).empty());
    EXPECT_TRUE(_catalogue->entries().empty());
}

TEST_F(RenderCatalogueJobsTest, DisabledAddsNoEntry)
{
    NodePtr writer = checkerWriter();
    ASSERT_NE(writer, nullptr);
    _jobs->setEnabled(false);

    renderBlocking(workFor(writer, 1, 1));

    EXPECT_TRUE(_catalogue->entries().empty());
}

TEST_F(RenderCatalogueJobsTest, StoppingKeepsTheLastFrameWritten)
{
    NodePtr writer = checkerWriter();
    ASSERT_NE(writer, nullptr);
    getApp()->getTimeLine()->seekFrame(40, false, NULL, eTimelineChangeReasonOtherSeek);
    const AppInstance::RenderWork work = workFor(writer, 1, 40);

    std::atomic<int> lastWritten(0);
    std::shared_ptr<RenderCatalogueJobs> jobs = _jobs;
    std::shared_ptr<RenderCatalogue> catalogue = _catalogue;
    // Connected before the watcher's own connection, so it sees each frame first.
    QMetaObject::Connection connection = QObject::connect(work.writer->getRenderEngine().get(), &RenderEngine::frameRendered, [&lastWritten, jobs, catalogue](int frame, double) {
        lastWritten = frame;
        const std::vector<CatalogueEntry> entries = catalogue->entries();
        if (!entries.empty()) {
            jobs->stopJob(entries.front().id);
        }
    });

    renderBlocking(work);
    QObject::disconnect(connection);

    const std::vector<CatalogueEntry> entries = _catalogue->entries();
    ASSERT_EQ(entries.size(), 1u);
    const CatalogueEntry& entry = entries.front();
    EXPECT_FALSE(entry.live);
    EXPECT_EQ(entry.status, eCatalogueEntryStatusStopped);
    EXPECT_LT(lastWritten.load(), 40);
    EXPECT_EQ(entry.frame, (double)lastWritten.load());
    ASSERT_FALSE(entry.imagePath.empty());
    expectSameImage(_catalogue->absolutePath(entry.imagePath), writtenFrame(lastWritten.load()));
    EXPECT_FALSE(_jobs->stopJob(entry.id));
}
