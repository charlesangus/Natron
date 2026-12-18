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

#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/Nodes/Scene/SceneClips.h"

NATRON_NAMESPACE_USING

namespace {
std::string
numbered(const QTemporaryDir& dir,
         int number)
{
    char name[64];

    std::snprintf(name, sizeof(name), "ball.%04d.usda", number);

    return dir.filePath(QString::fromUtf8(name)).toStdString();
}

std::string
pattern(const QTemporaryDir& dir,
        const char* name = "ball.####.usda")
{
    return dir.filePath(QString::fromUtf8(name)).toStdString();
}

// A clip file: /Root/Ball's radius sampled at each of times, to 10 x the time.
void
writeBall(const std::string& path,
          const std::vector<double>& times)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);

    ASSERT_TRUE(out.good()) << path;
    out << "#usda 1.0\n\ndef Xform \"Root\"\n{\n    def Sphere \"Ball\"\n    {\n        double radius.timeSamples = {\n";
    for (double time : times) {
        out << "            " << time << ": " << time * 10. << ",\n";
    }
    out << "        }\n    }\n}\n";
}

// Clip files numbered first to last, every step, each sampled at its own number.
void
writeBalls(const QTemporaryDir& dir,
           int first,
           int last,
           int step = 1)
{
    for (int n = first; n <= last; n += step) {
        writeBall(numbered(dir, n), { (double)n });
    }
}

SceneClips::DiscoverArgs
discoverArgs(const std::string& pattern,
             int startFrame,
             int endFrame)
{
    SceneClips::DiscoverArgs args;

    args.pattern = pattern;
    args.startFrame = startFrame;
    args.endFrame = endFrame;

    return args;
}

std::vector<int>
numbersOf(const SceneClips::Sequence& sequence)
{
    std::vector<int> numbers;

    for (const SceneClips::ClipFile& file : sequence.files) {
        numbers.push_back(file.number);
    }

    return numbers;
}

std::vector<int>
spansOf(const SceneClips::Sequence& sequence)
{
    std::vector<int> spans;

    for (const SceneClips::ClipFile& file : sequence.files) {
        spans.push_back(file.span);
    }

    return spans;
}

std::vector<PXR_NS::GfVec2d>
pairs(const PXR_NS::VtVec2dArray& array)
{
    return std::vector<PXR_NS::GfVec2d>(array.begin(), array.end());
}

// A sequence of count files of span one numbered from 1, of which only the first is on disk:
// enough to author in Frame Number mode with a manifest from the first file.
SceneClips::Sequence
fabricatedSequence(const QTemporaryDir& dir,
                   int count)
{
    SceneClips::Sequence sequence;

    writeBall(numbered(dir, 1), { 1. });
    for (int n = 1; n <= count; ++n) {
        SceneClips::ClipFile file;
        file.number = n;
        file.path = numbered(dir, n);
        sequence.files.push_back(file);
    }

    return sequence;
}

SceneClips::AuthorArgs
authorArgs(const SceneClips::Sequence& sequence)
{
    SceneClips::AuthorArgs args;

    args.layer = PXR_NS::SdfLayer::CreateAnonymous("clips.usda");
    args.clipPrimPath = PXR_NS::SdfPath("/Root");
    args.clipSourcePrim = PXR_NS::SdfPath("/Root");
    args.sequence = sequence;
    args.stageTimeOfFrame = [](double frame) { return frame; };

    return args;
}

// The radius of /Root/Ball at time, on a stage whose root layer is args.layer sublayering the
// first file, as USDRead composes it.
double
radiusAt(const SceneClips::AuthorArgs& args,
         double time)
{
    args.layer->InsertSubLayerPath(args.sequence.files.front().path);
    double radius = -1.;
    {
        PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(args.layer);
        PXR_NS::UsdPrim prim = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath("/Root/Ball")) : PXR_NS::UsdPrim();
        if (!prim.IsValid() || !prim.GetAttribute(PXR_NS::TfToken("radius")).Get(&radius, PXR_NS::UsdTimeCode(time))) {
            radius = -1.;
        }
    }
    args.layer->RemoveSubLayerPath(0);

    return radius;
}
} // anonymous namespace

class SceneClipsTest
    : public BaseTest {
};

TEST_F(SceneClipsTest, DiscoversAContiguousSequence)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 10);

    SceneClips::Sequence sequence;
    std::string error;
    ASSERT_TRUE(SceneClips::discover(discoverArgs(pattern(dir), 1, 10), &sequence, &error)) << error;
    EXPECT_EQ((std::vector<int> { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 }), numbersOf(sequence));
    EXPECT_EQ(std::vector<int>(10, 1), spansOf(sequence));
    EXPECT_EQ(numbered(dir, 4), sequence.files[3].path);
    EXPECT_TRUE(sequence.warnings.empty());
}

TEST_F(SceneClipsTest, DiscoversAPrintfPattern)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 4);

    SceneClips::Sequence sequence;
    std::string error;
    ASSERT_TRUE(SceneClips::discover(discoverArgs(pattern(dir, "ball.%04d.usda"), 1, 4), &sequence, &error)) << error;
    EXPECT_EQ((std::vector<int> { 1, 2, 3, 4 }), numbersOf(sequence));
}

TEST_F(SceneClipsTest, StartAndEndFrameClipTheSequence)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 10);

    SceneClips::Sequence sequence;
    std::string error;
    ASSERT_TRUE(SceneClips::discover(discoverArgs(pattern(dir), 3, 7), &sequence, &error)) << error;
    EXPECT_EQ((std::vector<int> { 3, 4, 5, 6, 7 }), numbersOf(sequence));

    EXPECT_FALSE(SceneClips::discover(discoverArgs(pattern(dir), 7, 3), &sequence, &error));
    EXPECT_NE(std::string::npos, error.find("Start Frame 7")) << error;
}

TEST_F(SceneClipsTest, AMissingFrameIsAnErrorNamingIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 4);
    writeBalls(dir, 6, 10);

    SceneClips::Sequence sequence;
    std::string error;
    EXPECT_FALSE(SceneClips::discover(discoverArgs(pattern(dir), 1, 10), &sequence, &error));
    EXPECT_NE(std::string::npos, error.find("No file numbered 5")) << error;
    EXPECT_TRUE(sequence.files.empty());
}

TEST_F(SceneClipsTest, HoldPreviousCoversAGapWithTheFileBefore)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 4);
    writeBalls(dir, 6, 10);

    SceneClips::DiscoverArgs args = discoverArgs(pattern(dir), 1, 10);
    args.missingFrames = SceneClips::eMissingFramesHoldPrevious;
    SceneClips::Sequence sequence;
    std::string error;
    ASSERT_TRUE(SceneClips::discover(args, &sequence, &error)) << error;
    EXPECT_EQ((std::vector<int> { 1, 2, 3, 4, 6, 7, 8, 9, 10 }), numbersOf(sequence));
    EXPECT_EQ((std::vector<int> { 1, 1, 1, 2, 1, 1, 1, 1, 1 }), spansOf(sequence));

    // Nothing comes before a missing first file.
    args.startFrame = 0;
    EXPECT_FALSE(SceneClips::discover(args, &sequence, &error));
    EXPECT_NE(std::string::npos, error.find("No file numbered 0")) << error;
}

TEST_F(SceneClipsTest, FrameStepSkipsFiles)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 10);

    SceneClips::DiscoverArgs args = discoverArgs(pattern(dir), 1, 10);
    args.frameStep = 2;
    SceneClips::Sequence sequence;
    std::string error;
    ASSERT_TRUE(SceneClips::discover(args, &sequence, &error)) << error;
    EXPECT_EQ((std::vector<int> { 1, 3, 5, 7, 9 }), numbersOf(sequence));
    EXPECT_EQ(std::vector<int>(5, 2), spansOf(sequence));
}

TEST_F(SceneClipsTest, FramesPerFileSpansEachFile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 11, 5);

    SceneClips::DiscoverArgs args = discoverArgs(pattern(dir), 1, 15);
    args.framesPerFile = 5;
    SceneClips::Sequence sequence;
    std::string error;
    ASSERT_TRUE(SceneClips::discover(args, &sequence, &error)) << error;
    EXPECT_EQ((std::vector<int> { 1, 6, 11 }), numbersOf(sequence));
    EXPECT_EQ(std::vector<int>(3, 5), spansOf(sequence));
}

TEST_F(SceneClipsTest, NoMatchOrNoPatternIsAnError)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());

    SceneClips::Sequence sequence;
    std::string error;
    EXPECT_FALSE(SceneClips::discover(discoverArgs(pattern(dir), 1, 10), &sequence, &error));
    EXPECT_NE(std::string::npos, error.find("No file matches")) << error;

    EXPECT_FALSE(SceneClips::discover(discoverArgs(pattern(dir, "ball.usda"), 1, 10), &sequence, &error));
    EXPECT_NE(std::string::npos, error.find("has no frame number")) << error;
}

TEST_F(SceneClipsTest, OneFileIsUsedWithAWarning)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 7, 7);

    SceneClips::Sequence sequence;
    std::string error;
    ASSERT_TRUE(SceneClips::discover(discoverArgs(pattern(dir), 7, 7), &sequence, &error)) << error;
    EXPECT_EQ((std::vector<int> { 7 }), numbersOf(sequence));
    ASSERT_EQ((std::size_t)1, sequence.warnings.size());
    EXPECT_NE(std::string::npos, sequence.warnings.front().find("One file matched")) << sequence.warnings.front();
}

// Files sampled at their numbers: one straight time mapping, each file active from its number.
TEST_F(SceneClipsTest, AuthorsClipsOfOneFrameFiles)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 10);
    SceneClips::Sequence sequence;
    std::string error;
    ASSERT_TRUE(SceneClips::discover(discoverArgs(pattern(dir), 1, 10), &sequence, &error)) << error;

    SceneClips::AuthorArgs args = authorArgs(sequence);
    SceneClips::AuthorResult result;
    ASSERT_TRUE(SceneClips::author(args, &result, &error)) << error;
    EXPECT_EQ((std::vector<PXR_NS::GfVec2d> { PXR_NS::GfVec2d(1., 1.), PXR_NS::GfVec2d(11., 11.) }), pairs(result.times));
    ASSERT_EQ((std::size_t)10, result.active.size());
    EXPECT_EQ(PXR_NS::GfVec2d(4., 3.), result.active[3]);
    EXPECT_TRUE(result.warnings.empty());

    PXR_NS::SdfPrimSpecHandle spec = args.layer->GetPrimAtPath(PXR_NS::SdfPath("/Root"));
    ASSERT_TRUE(bool(spec));
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, spec->GetSpecifier());
    const PXR_NS::VtValue clips = spec->GetInfo(PXR_NS::UsdTokens->clips);
    ASSERT_TRUE(clips.IsHolding<PXR_NS::VtDictionary>());
    const PXR_NS::VtDictionary& sets = clips.UncheckedGet<PXR_NS::VtDictionary>();
    const PXR_NS::VtDictionary::const_iterator found = sets.find("default");
    ASSERT_TRUE(found != sets.end());
    ASSERT_TRUE(found->second.IsHolding<PXR_NS::VtDictionary>());
    const PXR_NS::VtDictionary& set = found->second.UncheckedGet<PXR_NS::VtDictionary>();
    const PXR_NS::VtDictionary::const_iterator primPath = set.find(PXR_NS::UsdClipsAPIInfoKeys->primPath.GetString());
    ASSERT_TRUE(primPath != set.end());
    EXPECT_EQ(PXR_NS::VtValue(std::string("/Root")), primPath->second);
    const PXR_NS::VtDictionary::const_iterator assetPaths = set.find(PXR_NS::UsdClipsAPIInfoKeys->assetPaths.GetString());
    ASSERT_TRUE(assetPaths != set.end());
    ASSERT_TRUE(assetPaths->second.IsHolding<PXR_NS::VtArray<PXR_NS::SdfAssetPath>>());
    EXPECT_EQ((std::size_t)10, assetPaths->second.UncheckedGet<PXR_NS::VtArray<PXR_NS::SdfAssetPath>>().size());

    // The manifest holds the first file's animated attributes.
    ASSERT_TRUE(bool(result.manifest));
    EXPECT_TRUE(bool(result.manifest->GetAttributeAtPath(PXR_NS::SdfPath("/Root/Ball.radius"))));

    EXPECT_DOUBLE_EQ(10., radiusAt(args, 1.));
    EXPECT_DOUBLE_EQ(50., radiusAt(args, 5.));
    EXPECT_DOUBLE_EQ(100., radiusAt(args, 10.));
}

// Every file sampled at time 0: each file's stretch starts again at clip time 0.
TEST_F(SceneClipsTest, AutomaticTimeFindsSamplesNotAtTheirNumber)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    for (int n = 1; n <= 3; ++n) {
        writeBall(numbered(dir, n), { 0. });
    }
    SceneClips::Sequence sequence;
    std::string error;
    ASSERT_TRUE(SceneClips::discover(discoverArgs(pattern(dir), 1, 3), &sequence, &error)) << error;

    SceneClips::AuthorArgs args = authorArgs(sequence);
    SceneClips::AuthorResult result;
    ASSERT_TRUE(SceneClips::author(args, &result, &error)) << error;
    EXPECT_EQ((std::vector<PXR_NS::GfVec2d> { PXR_NS::GfVec2d(1., 0.), PXR_NS::GfVec2d(2., 1.), PXR_NS::GfVec2d(2., 0.), PXR_NS::GfVec2d(3., 1.),
                                              PXR_NS::GfVec2d(3., 0.), PXR_NS::GfVec2d(4., 1.) }),
              pairs(result.times));

    // Frame Number takes the numbers for clip times, wherever the samples are.
    args.timeInFile = SceneClips::eTimeInFileFrameNumber;
    args.layer = PXR_NS::SdfLayer::CreateAnonymous("clips.usda");
    ASSERT_TRUE(SceneClips::author(args, &result, &error)) << error;
    EXPECT_EQ((std::vector<PXR_NS::GfVec2d> { PXR_NS::GfVec2d(1., 1.), PXR_NS::GfVec2d(4., 4.) }), pairs(result.times));
}

TEST_F(SceneClipsTest, FramesPerFileMapsEachFileOverItsSpan)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBall(numbered(dir, 1), { 1., 2., 3., 4., 5. });
    writeBall(numbered(dir, 6), { 6., 7., 8., 9., 10. });
    SceneClips::DiscoverArgs discover = discoverArgs(pattern(dir), 1, 10);
    discover.framesPerFile = 5;
    SceneClips::Sequence sequence;
    std::string error;
    ASSERT_TRUE(SceneClips::discover(discover, &sequence, &error)) << error;

    SceneClips::AuthorArgs args = authorArgs(sequence);
    SceneClips::AuthorResult result;
    ASSERT_TRUE(SceneClips::author(args, &result, &error)) << error;
    EXPECT_EQ((std::vector<PXR_NS::GfVec2d> { PXR_NS::GfVec2d(1., 1.), PXR_NS::GfVec2d(11., 11.) }), pairs(result.times));
    EXPECT_EQ((std::vector<PXR_NS::GfVec2d> { PXR_NS::GfVec2d(1., 0.), PXR_NS::GfVec2d(6., 1.) }), pairs(result.active));
    EXPECT_DOUBLE_EQ(30., radiusAt(args, 3.));
    EXPECT_DOUBLE_EQ(80., radiusAt(args, 8.));
}

// A file covering frames past its own, here by Frame Step, ends in a jump so it holds there
// rather than blending into the next file; files that follow on directly still blend.
TEST_F(SceneClipsTest, FrameStepHoldsEachFileUntilTheNext)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 5);
    SceneClips::DiscoverArgs discover = discoverArgs(pattern(dir), 1, 5);
    discover.frameStep = 2;
    SceneClips::Sequence sequence;
    std::string error;
    ASSERT_TRUE(SceneClips::discover(discover, &sequence, &error)) << error;

    SceneClips::AuthorArgs args = authorArgs(sequence);
    SceneClips::AuthorResult result;
    ASSERT_TRUE(SceneClips::author(args, &result, &error)) << error;
    EXPECT_EQ((std::vector<PXR_NS::GfVec2d> { PXR_NS::GfVec2d(1., 1.), PXR_NS::GfVec2d(3., 3.), PXR_NS::GfVec2d(3., 3.), PXR_NS::GfVec2d(5., 5.),
                                              PXR_NS::GfVec2d(5., 5.), PXR_NS::GfVec2d(7., 7.) }),
              pairs(result.times));
    EXPECT_DOUBLE_EQ(10., radiusAt(args, 2.));
    EXPECT_DOUBLE_EQ(30., radiusAt(args, 4.));
    EXPECT_DOUBLE_EQ(30., radiusAt(args, 4.5));
    EXPECT_DOUBLE_EQ(50., radiusAt(args, 5.));

    discover.frameStep = 1;
    ASSERT_TRUE(SceneClips::discover(discover, &args.sequence, &error)) << error;
    args.layer = PXR_NS::SdfLayer::CreateAnonymous("clips.usda");
    ASSERT_TRUE(SceneClips::author(args, &result, &error)) << error;
    EXPECT_DOUBLE_EQ(45., radiusAt(args, 4.5));
}

// The file numbered n shows at the frame stageTimeOfFrame maps it to.
TEST_F(SceneClipsTest, StageTimeOfFrameMovesTheSequence)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 10);
    SceneClips::Sequence sequence;
    std::string error;
    ASSERT_TRUE(SceneClips::discover(discoverArgs(pattern(dir), 1, 10), &sequence, &error)) << error;

    SceneClips::AuthorArgs args = authorArgs(sequence);
    args.stageTimeOfFrame = [](double frame) { return frame - 5.; };
    SceneClips::AuthorResult result;
    ASSERT_TRUE(SceneClips::author(args, &result, &error)) << error;
    EXPECT_EQ((std::vector<PXR_NS::GfVec2d> { PXR_NS::GfVec2d(-4., 1.), PXR_NS::GfVec2d(6., 11.) }), pairs(result.times));
    EXPECT_EQ(PXR_NS::GfVec2d(-4., 0.), result.active[0]);
}

// Loop Ends Match leaves out the last frame of each pass but the last.
TEST_F(SceneClipsTest, LoopWithEndsMatching)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    SceneClips::AuthorArgs args = authorArgs(fabricatedSequence(dir, 100));
    args.timeInFile = SceneClips::eTimeInFileFrameNumber;
    args.loop = true;
    args.loopUntilFrame = 300;
    args.loopEndsMatch = true;
    SceneClips::AuthorResult result;
    std::string error;
    ASSERT_TRUE(SceneClips::author(args, &result, &error)) << error;

    const std::vector<PXR_NS::GfVec2d> times = pairs(result.times);
    ASSERT_GE(times.size(), (std::size_t)4);
    EXPECT_EQ(PXR_NS::GfVec2d(1., 1.), times[0]);
    EXPECT_EQ(PXR_NS::GfVec2d(100., 100.), times[1]);
    EXPECT_EQ(PXR_NS::GfVec2d(100., 1.), times[2]);
    EXPECT_EQ(PXR_NS::GfVec2d(199., 100.), times[3]);
    // Passes start at 1, 100, 199 and 298; the last stops after frame 300, its third file.
    EXPECT_EQ(PXR_NS::GfVec2d(301., 4.), times.back());
    // The first pass's last file is cut to nothing: the second pass's first file follows file 99.
    EXPECT_EQ(PXR_NS::GfVec2d(99., 98.), result.active[98]);
    EXPECT_EQ(PXR_NS::GfVec2d(100., 0.), result.active[99]);
}

TEST_F(SceneClipsTest, LoopWithoutEndsMatching)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    SceneClips::AuthorArgs args = authorArgs(fabricatedSequence(dir, 100));
    args.timeInFile = SceneClips::eTimeInFileFrameNumber;
    args.loop = true;
    args.loopUntilFrame = 200;
    SceneClips::AuthorResult result;
    std::string error;
    ASSERT_TRUE(SceneClips::author(args, &result, &error)) << error;
    EXPECT_EQ((std::vector<PXR_NS::GfVec2d> { PXR_NS::GfVec2d(1., 1.), PXR_NS::GfVec2d(101., 101.), PXR_NS::GfVec2d(101., 1.), PXR_NS::GfVec2d(201., 101.) }),
              pairs(result.times));
    EXPECT_EQ((std::size_t)200, result.active.size());
}

TEST_F(SceneClipsTest, ManifestFromFileNeedsAFile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    SceneClips::AuthorArgs args = authorArgs(fabricatedSequence(dir, 3));
    args.timeInFile = SceneClips::eTimeInFileFrameNumber;
    args.manifest = SceneClips::eManifestFromFile;
    SceneClips::AuthorResult result;
    std::string error;
    EXPECT_FALSE(SceneClips::author(args, &result, &error));
    EXPECT_NE(std::string::npos, error.find("Manifest File")) << error;

    args.manifestFile = numbered(dir, 1);
    ASSERT_TRUE(SceneClips::author(args, &result, &error)) << error;
    ASSERT_TRUE(bool(result.manifest));
    EXPECT_EQ(numbered(dir, 1), result.manifest->GetIdentifier());
}

TEST_F(SceneClipsTest, AClipSourcePrimTheFirstFileLacksIsAnError)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    SceneClips::AuthorArgs args = authorArgs(fabricatedSequence(dir, 3));
    args.timeInFile = SceneClips::eTimeInFileFrameNumber;
    args.clipSourcePrim = PXR_NS::SdfPath("/Elsewhere");
    SceneClips::AuthorResult result;
    std::string error;
    EXPECT_FALSE(SceneClips::author(args, &result, &error));
    EXPECT_NE(std::string::npos, error.find("/Elsewhere")) << error;
}

TEST_F(SceneClipsTest, CancellingStopsBeforeReadingFiles)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 3);
    SceneClips::Sequence sequence;
    std::string error;
    ASSERT_TRUE(SceneClips::discover(discoverArgs(pattern(dir), 1, 3), &sequence, &error)) << error;

    SceneClips::AuthorArgs args = authorArgs(sequence);
    args.manifest = SceneClips::eManifestAllFiles;
    args.cancelled = []() { return true; };
    SceneClips::AuthorResult result;
    EXPECT_FALSE(SceneClips::author(args, &result, &error));
    EXPECT_TRUE(result.cancelled);
    EXPECT_FALSE(bool(args.layer->GetPrimAtPath(PXR_NS::SdfPath("/Root"))));
}
