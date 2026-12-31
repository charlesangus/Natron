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

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>
#include <QCoreApplication>
#include <QDir>
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>
#include <QTemporaryDir>

#include <ofxImageEffect.h>

#include "BaseTest.h"
#include "CacheStress.h"
#include "CountingTestEffect.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CacheDiskTier.h"
#include "Engine/EffectInstance.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/IO/NativeRead.h"
#include "Engine/Nodes/IO/OiioReadSupport.h"
#include "Engine/Nodes/RFV/RFVSet.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kTieredChildEnv = "NATRON_TEST_RFVSET_DISK_CACHE_TIERED";
const double kTime = 1.;

bool
isTieredChild()
{
    const char* const value = std::getenv(kTieredChildEnv);

    return value && value[0];
}

// The node cache takes its disk tier when the process loads, and every other test process has it
// off so as not to write into the developer's home directory.
void
expectInTieredChild(const char* test)
{
    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QString::fromUtf8("NATRON_CACHE_DISK_TIER"), QString::fromUtf8("on"));
    env.insert(QString::fromUtf8("HOME"), home.path());
    env.insert(QString::fromUtf8(kTieredChildEnv), QString::fromUtf8("1"));

    QProcess child;
    child.setProcessChannelMode(QProcess::MergedChannels);
    child.setProcessEnvironment(env);
    child.start(QCoreApplication::applicationFilePath(), { QString::fromUtf8("--gtest_filter=RFVSetDiskCacheTieredChild.") + QString::fromUtf8(test) });
    ASSERT_TRUE(child.waitForStarted(30000));
    ASSERT_TRUE(child.waitForFinished(240000));
    const QByteArray output = child.readAll();
    EXPECT_EQ(QProcess::NormalExit, child.exitStatus()) << output.constData();
    EXPECT_EQ(0, child.exitCode()) << output.constData();
    EXPECT_TRUE(output.contains("[  PASSED  ] 1 test")) << output.constData();
}

// Waits out the publisher's backoff, and nothing longer: it returns as soon as a file appears.
bool
publishWhatIsInRam(CacheDiskTier& tier,
                   std::uint64_t publishedBefore)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);

    while (std::chrono::steady_clock::now() < deadline) {
        tier.maintainNow(false);
        if (tier.waitIdle(30000) && (tier.publishedFiles() > publishedBefore)) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    return false;
}

bool
writeSolid(const QTemporaryDir& dir,
           const char* sub,
           float value,
           int size)
{
    if (!QDir(dir.path()).mkpath(QString::fromUtf8(sub))) {
        return false;
    }
    const std::string path = (dir.path() + QString::fromUtf8("/%1/img.exr").arg(QString::fromUtf8(sub))).toStdString();
    OIIO::ImageSpec spec(size, size, 4, OIIO::TypeDesc::FLOAT);
    std::vector<float> pixels((std::size_t)size * size * 4, value);
    OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(path);

    return out && out->open(path, spec) && out->write_image(OIIO::TypeDesc::FLOAT, pixels.data()) && out->close();
}

class RFVSetDiskCacheTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        OiioReadSupport::clearHeaderCache();
    }

    virtual void TearDown() OVERRIDE
    {
        FileStampRegistry::setSessionStampForTesting(0);
        Node::invalidateAllHashes();
        CountingTestRegistry::reset();
        getApp()->getProject()->reset(false, true);
        appPTR->clearAllCaches();
        BaseTest::TearDown();
    }

    NodePtr createRead(const std::string& pattern)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_READ), PLUGIN_MAJOR_NATRON_READ);
        EXPECT_TRUE(bool(node));
        if (node) {
            KnobFile* file = dynamic_cast<KnobFile*>(node->getKnobByName(kOfxImageEffectFileParamName).get());
            EXPECT_TRUE(file != NULL);
            if (file) {
                file->setValue(pattern);
            }
        }

        return node;
    }

    NodePtr createStringSet(const std::string& name,
                            const std::string& value)
    {
        NodePtr set = createNode(QString::fromUtf8(PLUGINID_NATRON_RFVSET));
        if (!set) {
            ADD_FAILURE() << "no Set node";

            return NodePtr();
        }
        EffectInstancePtr effect = set->getEffectInstance();
        KnobStringPtr knob = effect->createStringKnob(name, name);
        KnobGroupPtr variables = std::dynamic_pointer_cast<KnobGroup>(set->getKnobByName(kRFVSetParamVariables));
        if (!variables || !variables->addKnob(knob)) {
            ADD_FAILURE() << "the Set node refused " << name;

            return NodePtr();
        }
        effect->recreateUserKnobs(false);
        knob->setValue(value);

        return set;
    }

    NodePtr createCachedCounting()
    {
        NodePtr node = createNode(QString::fromUtf8(kTestPluginIDCounting));
        if (!node) {
            ADD_FAILURE() << "no counting node";

            return NodePtr();
        }
        KnobBoolPtr cacheOutput = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName("cacheOutput"));
        // Over the cost of writing a small file on any disk, so that its entry earns one.
        KnobIntPtr delayMs = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName("delayMs"));
        if (!cacheOutput || !delayMs) {
            ADD_FAILURE() << "the counting node lacks its knobs";

            return NodePtr();
        }
        cacheOutput->setValue(true);
        delayMs->setValue(60);

        return node;
    }
};

class RFVSetDiskCacheTieredChild
    : public RFVSetDiskCacheTest {
};

} // anonymous namespace

TEST_F(RFVSetDiskCacheTest, AnotherLaunchReadsWhatASetKeyedOnDisk)
{
    expectInTieredChild("AnotherLaunchReadsWhatASetKeyedOnDisk");
}

// A node below a Set caches on disk under the stamp of the file read at the overridden path, so a
// later launch, with another session stamp and empty RAM, reads it back rather than rendering
// again; a Reload after that file is rewritten renders it afresh.
TEST_F(RFVSetDiskCacheTieredChild, AnotherLaunchReadsWhatASetKeyedOnDisk)
{
    if (!isTieredChild()) {
        std::printf("Only runs in the process the parent test starts.\n");

        return;
    }
    const std::shared_ptr<CacheDiskTier> tier = appPTR->getNodeCacheDiskTier();
    ASSERT_TRUE(tier != nullptr);

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeSolid(dir, "A", 0.25f, kCountingTestSize));
    ASSERT_TRUE(writeSolid(dir, "B", 0.75f, kCountingTestSize));
    const std::string root = dir.path().toStdString();
    std::string error;
    ASSERT_TRUE(bool(getApp()->getProject()->addPathVariable("shot", "A", &error))) << error;

    NodePtr read = createRead(root + "/[shot]/img.exr");
    NodePtr set = createStringSet("shot", "B");
    NodePtr counting = createCachedCounting();
    ASSERT_TRUE(read && set && counting);
    connectNodes(read, set, 0, true);
    connectNodes(set, counting, 0, true);
    ASSERT_NE(0u, restrictContextToNode(RenderContextPtr(), counting, nullptr));

    const RectI window(0, 0, kCountingTestSize, kCountingTestSize);
    CacheStress::clearEverything(getApp());
    CountingTestRegistry::reset();
    RenderedPlane first;
    const std::uint64_t publishedBefore = tier->publishedFiles();
    ASSERT_TRUE(CacheStress::renderProbeDirect(counting, kTime, 0, window, false, &first, &error)) << error;
    ASSERT_EQ(1, CountingTestRegistry::renders(counting));
    ASSERT_TRUE(publishWhatIsInRam(*tier, publishedBefore)) << "the entry never reached the disk";

    appPTR->clearAllCachesInRam();
    tier->forgetProbes();
    FileStampRegistry::setSessionStampForTesting(0x1a7e4u);
    Node::invalidateAllHashes();

    RenderedPlane later;
    ASSERT_TRUE(CacheStress::renderProbeDirect(counting, kTime, 0, window, false, &later, &error)) << error;
    EXPECT_EQ(1, CountingTestRegistry::renders(counting)) << "the entry on disk was rendered again";
    EXPECT_EQ(std::string(), CacheStress::compareExact(first, later));

    ASSERT_TRUE(writeSolid(dir, "B", 0.5f, kCountingTestSize / 2));
    KnobButton* reload = dynamic_cast<KnobButton*>(read->getKnobByName(kNatronReadParamReload).get());
    ASSERT_TRUE(reload != NULL);
    reload->trigger();

    RenderedPlane reloaded;
    ASSERT_TRUE(CacheStress::renderProbeDirect(counting, kTime, 0, window, false, &reloaded, &error)) << error;
    EXPECT_EQ(2, CountingTestRegistry::renders(counting)) << "the rewritten file was not read";
    EXPECT_NE(std::string(), CacheStress::compareExact(first, reloaded));
    EXPECT_EQ(tier->writeFailures(), 0u);
}
