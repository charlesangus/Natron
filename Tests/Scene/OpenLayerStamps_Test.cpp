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
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "Engine/AppInstance.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/Nodes/Scene/SceneCaches.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

namespace {
bool
writeLayerFile(const std::string& path)
{
    std::ofstream out(path.c_str());
    out << "#usda 1.0\n\ndef Xform \"root\"\n{\n}\n";

    return bool(out);
}

std::vector<std::string>
scanOpenStampedLayers()
{
    std::vector<std::string> files;
    std::vector<std::pair<std::string, std::vector<std::string>>> sequences;
    FileStampRegistry::instance().recordedPaths(&files, &sequences);
    std::vector<std::string> paths;
    SceneCaches::appendOpenFileLayerPaths(files, sequences, &paths);

    return paths;
}
} // anonymous namespace

class OpenLayerStampsTest
    : public BaseTest {
};

TEST_F(OpenLayerStampsTest, AStampedLayerHeldOpenKeepsItsStampAcrossAReset)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("held.usda")).toStdString();
    const std::string closed = dir.filePath(QString::fromUtf8("closed.usda")).toStdString();
    ASSERT_TRUE(writeLayerFile(path));
    ASSERT_TRUE(writeLayerFile(closed));

    FileStampRegistry& registry = FileStampRegistry::instance();
    const U64 stamp = registry.stamp(path);
    registry.stamp(closed);
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(path);
    ASSERT_TRUE(bool(layer));

    getApp()->getProject()->reset(false, true);
    U64 kept = 0;
    ASSERT_TRUE(registry.recordedStamp(path, &kept));
    EXPECT_EQ(stamp, kept);
    EXPECT_FALSE(registry.recordedStamp(closed, NULL));

    layer = PXR_NS::TfNullPtr;
    ASSERT_FALSE(bool(PXR_NS::SdfLayer::Find(path)));
    getApp()->getProject()->reset(false, true);
    EXPECT_FALSE(registry.recordedStamp(path, NULL));
}

TEST_F(OpenLayerStampsTest, ASequenceWithAMemberHeldOpenKeepsItsStampAcrossAReset)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::string frames[2];
    for (int i = 0; i < 2; ++i) {
        frames[i] = dir.filePath(QString::fromUtf8("frames.%1.usda").arg(i + 1, 4, 10, QLatin1Char('0'))).toStdString();
        ASSERT_TRUE(writeLayerFile(frames[i]));
    }
    const std::string pattern = dir.filePath(QString::fromUtf8("frames.####.usda")).toStdString();

    FileStampRegistry& registry = FileStampRegistry::instance();
    const U64 stamp = registry.sequenceStamp(pattern);
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(frames[1]);
    ASSERT_TRUE(bool(layer));

    const std::vector<std::string> open = scanOpenStampedLayers();
    EXPECT_TRUE(std::find(open.begin(), open.end(), pattern) != open.end());

    getApp()->getProject()->reset(false, true);
    EXPECT_FALSE(registry.isRecordedAndStale(pattern));
    EXPECT_TRUE(registry.recordedStamp(frames[0], NULL));
    EXPECT_EQ(stamp, registry.sequenceStamp(pattern));

    layer = PXR_NS::TfNullPtr;
    ASSERT_FALSE(bool(PXR_NS::SdfLayer::Find(frames[1])));
    getApp()->getProject()->reset(false, true);
    EXPECT_FALSE(registry.recordedStamp(frames[0], NULL));
    EXPECT_FALSE(registry.recordedStamp(frames[1], NULL));
}

// Layers whose last reference goes away while the scan looks for them, with identifiers too long
// for the short-string buffer, so that reading a freed one reads freed heap memory.
TEST_F(OpenLayerStampsTest, TheScanSurvivesLayersClosingWhileItRuns)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    FileStampRegistry& registry = FileStampRegistry::instance();
    registry.clearExcept(std::vector<std::string>());

    const int fileCount = 8;
    std::vector<std::string> paths;
    for (int i = 0; i < fileCount; ++i) {
        const std::string path = dir.filePath(QString::fromUtf8("open-layer-scan-stress-layer-number-%1.usda").arg(i)).toStdString();
        ASSERT_TRUE(writeLayerFile(path));
        registry.stamp(path);
        paths.push_back(path);
    }
    const std::set<std::string> known(paths.begin(), paths.end());

    std::atomic<bool> started(false);
    std::atomic<bool> stop(false);
    std::thread opener([&paths, &started, &stop]() {
        started.store(true);
        while (!stop.load()) {
            for (const std::string& path : paths) {
                PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(path);
            }
        }
    });
    while (!started.load()) {
        std::this_thread::yield();
    }

    int scansWithOpenLayer = 0;
    for (int i = 0; i < 20000; ++i) {
        const std::vector<std::string> open = scanOpenStampedLayers();
        for (const std::string& path : open) {
            ASSERT_TRUE(known.find(path) != known.end());
        }
        if (!open.empty()) {
            ++scansWithOpenLayer;
        }
    }
    stop.store(true);
    opener.join();

    EXPECT_GT(scansWithOpenLayer, 0);
    registry.clearExcept(std::vector<std::string>());
}
