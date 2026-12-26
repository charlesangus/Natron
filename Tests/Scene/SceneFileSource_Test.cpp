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

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>

#include <gtest/gtest.h>

#include "Engine/FileStampRegistry.h"
#include "Engine/Nodes/Scene/SceneFileSource.h"

NATRON_NAMESPACE_USING

namespace {
// Two files, each sublayering one of its own, in a directory removed with the fixture.
class TwoFiles {
public:
    TwoFiles()
    {
        static std::atomic<int> counter(0);

        _dir = std::filesystem::temp_directory_path() / ("scene_file_source_" + std::to_string(::getpid()) + "_" + std::to_string(counter++));
        std::filesystem::create_directories(_dir);
        for (const char* name : { "a", "b" }) {
            std::ofstream((_dir / (std::string(name) + "_sub.usda")).string()) << "#usda 1.0\ndef Xform \"Sub\"\n{\n}\n";
            std::ofstream((_dir / (std::string(name) + ".usda")).string()) << "#usda 1.0\n(\n    subLayers = [@./" << name << "_sub.usda@]\n)\ndef Xform \"World\"\n{\n}\n";
        }
    }

    ~TwoFiles()
    {
        std::error_code ignored;
        std::filesystem::remove_all(_dir, ignored);
    }

    std::string path(const std::string& name) const
    {
        return (_dir / (name + ".usda")).string();
    }

private:
    std::filesystem::path _dir;
};

U64
walkedDigest(const std::string& path)
{
    SceneFileSource source;

    source.load(path);
    source.walk(path);

    return source.getDigest();
}

// The time from the walk hook, called once the closure is walked, to walk() returning.
std::chrono::milliseconds
timeAfterHook(const std::string& path)
{
    SceneFileSource source;
    std::chrono::steady_clock::time_point hooked;

    source.load(path);
    source.setWalkHookForTesting([&hooked]() { hooked = std::chrono::steady_clock::now(); });
    source.walk(path);

    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - hooked);
}
} // anonymous namespace

TEST(SceneFileSourceTest, TheWalkDelayReadsPositiveWholeMilliseconds)
{
    EXPECT_EQ(SceneFileSource::parseWalkDelay(nullptr).count(), 0);
    EXPECT_EQ(SceneFileSource::parseWalkDelay("").count(), 0);
    EXPECT_EQ(SceneFileSource::parseWalkDelay("0").count(), 0);
    EXPECT_EQ(SceneFileSource::parseWalkDelay("-40").count(), 0);
    EXPECT_EQ(SceneFileSource::parseWalkDelay("12ms").count(), 0);
    EXPECT_EQ(SceneFileSource::parseWalkDelay("abc").count(), 0);
    EXPECT_EQ(SceneFileSource::parseWalkDelay("250").count(), 250);
}

TEST(SceneFileSourceTest, AWalkWaitsForTheDelayOnlyWhenOneIsSet)
{
    const TwoFiles files;
    const std::string a = files.path("a");
    const std::chrono::milliseconds delay(400);
    const std::chrono::milliseconds previous = SceneFileSource::getWalkDelay();

    SceneFileSource::setWalkDelayForTesting(delay);
    const std::chrono::milliseconds delayed = timeAfterHook(a);
    SceneFileSource::setWalkDelayForTesting(std::chrono::milliseconds(0));
    const std::chrono::milliseconds undelayed = timeAfterHook(a);
    SceneFileSource::setWalkDelayForTesting(previous);

    EXPECT_GE(delayed.count(), delay.count());
    // Publishing a two-file closure takes nowhere near the delay.
    EXPECT_LT(undelayed.count(), delay.count() / 2);
}

TEST(SceneFileSourceTest, AWalkOfAFileNoLongerNamedLeavesTheNewFilesDigest)
{
    const TwoFiles files;
    const std::string a = files.path("a");
    const std::string b = files.path("b");
    const U64 walkedA = walkedDigest(a);
    const U64 walkedB = walkedDigest(b);
    ASSERT_NE(walkedA, walkedB);

    SceneFileSource source;
    source.load(a);
    source.load(b);
    const U64 unwalkedB = source.getDigest();
    EXPECT_EQ(source.walk(a), SceneFileSource::eWalkUnchanged);
    EXPECT_EQ(source.getDigest(), unwalkedB);
    EXPECT_EQ(source.walk(b), SceneFileSource::eWalkDigestMoved);
    EXPECT_EQ(source.getDigest(), walkedB);
}

TEST(SceneFileSourceTest, AWalkOvertakenByALoadLeavesTheNewFilesDigest)
{
    const TwoFiles files;
    const std::string a = files.path("a");
    const std::string b = files.path("b");
    const U64 walkedA = walkedDigest(a);
    const U64 walkedB = walkedDigest(b);
    ASSERT_NE(walkedA, walkedB);

    SceneFileSource source;
    source.load(a);
    bool overtaken = false;
    source.setWalkHookForTesting([&]() {
        source.load(b);
        overtaken = true;
    });
    EXPECT_EQ(source.walk(a), SceneFileSource::eWalkUnchanged);
    source.setWalkHookForTesting(std::function<void()>());
    ASSERT_TRUE(overtaken);
    EXPECT_NE(source.getDigest(), walkedA);
    EXPECT_EQ(source.walk(b), SceneFileSource::eWalkDigestMoved);
    EXPECT_EQ(source.getDigest(), walkedB);
}

TEST(SceneFileSourceTest, AWalkTakesTheDigestOfItsClosure)
{
    const TwoFiles files;
    SceneFileSource source;
    const std::string a = files.path("a");

    source.load(a);
    const U64 unwalked = source.getDigest();
    EXPECT_NE(unwalked, U64(0));
    EXPECT_EQ(source.walk(a), SceneFileSource::eWalkDigestMoved);
    EXPECT_EQ(source.getDigest(), walkedDigest(a));
    // Nothing was reloaded: the second walk has nothing to do.
    EXPECT_EQ(source.walk(a), SceneFileSource::eWalkUnchanged);
}

// Purging caches runs on the main thread, which must not wait on the disk.
TEST(SceneFileSourceTest, APurgeLeavesTheStampingToTheNextWalk)
{
    const TwoFiles files;
    SceneFileSource source;
    const std::string a = files.path("a");

    source.load(a);
    source.walk(a);
    const U64 walked = source.getDigest();
    const std::uint64_t accesses = FileStampRegistry::instance().diskAccessCount();
    source.purgeStamps();
    EXPECT_EQ(accesses, FileStampRegistry::instance().diskAccessCount());
    EXPECT_NE(walked, source.getDigest());
    EXPECT_EQ(source.walk(a), SceneFileSource::eWalkDigestMoved);
    EXPECT_EQ(source.getDigest(), walkedDigest(a));
}

TEST(SceneFileSourceTest, AWalkOvertakenByAPurgeIsDoneAgain)
{
    const TwoFiles files;
    SceneFileSource source;
    const std::string a = files.path("a");

    source.load(a);
    U64 purged = 0;
    source.setWalkHookForTesting([&]() {
        source.purgeStamps();
        purged = source.getDigest();
    });
    EXPECT_EQ(source.walk(a), SceneFileSource::eWalkUnchanged);
    source.setWalkHookForTesting(std::function<void()>());
    ASSERT_NE(purged, U64(0));
    EXPECT_EQ(source.getDigest(), purged);
    EXPECT_EQ(source.walk(a), SceneFileSource::eWalkDigestMoved);
    EXPECT_EQ(source.getDigest(), walkedDigest(a));
}

TEST(SceneFileSourceTest, ALensMapFileChangedOnDiskMovesTheDigestOnceItsStampIsDropped)
{
    const TwoFiles files;
    const std::string a = files.path("a");
    for (const char* attribute : { "undistortMap = @./map.exr@", "redistortMap.timeSamples = { 1: @./map.exr@ }" }) {
        const std::string map = std::filesystem::path(a).parent_path().string() + "/map.exr";
        std::ofstream(map, std::ios::trunc) << "one";
        const std::string scene = files.path(std::string("lens_") + std::string(attribute).substr(0, 9));
        std::ofstream(scene) << "#usda 1.0\ndef Camera \"Cam\"\n{\n    def \"lens\"\n    {\n        asset " << attribute << "\n    }\n}\n";

        const U64 before = walkedDigest(scene);
        EXPECT_EQ(before, walkedDigest(scene)) << attribute;
        std::ofstream(map, std::ios::trunc) << "another map";
        // Nothing watches the file: only a Reload or a relaunch looks at it again.
        EXPECT_EQ(before, walkedDigest(scene)) << attribute;
        FileStampRegistry::instance().invalidate(map);
        EXPECT_NE(before, walkedDigest(scene)) << attribute;
        FileStampRegistry::instance().invalidate(map);
    }
}
