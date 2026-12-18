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
#include <iostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

// Value clips as the bundled USD implements them, authored by hand with UsdClipsAPI: what the
// Sequence option of USDRead and USDReference builds on.

NATRON_NAMESPACE_USING

namespace {
std::string
numbered(const QTemporaryDir& dir,
         const char* stem,
         int number,
         const char* extension)
{
    char name[256];

    std::snprintf(name, sizeof(name), "%s.%04d.%s", stem, number, extension);

    return dir.filePath(QString::fromUtf8(name)).toStdString();
}

void
writeText(const std::string& path,
          const std::string& content)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);

    ASSERT_TRUE(out.good()) << path;
    out << content;
}

// A one-frame clip: /Root/Ball's radius sampled once, at time, to value.
std::string
ballSampledAt(double time,
              double value)
{
    return "#usda 1.0\n\ndef Xform \"Root\"\n{\n    def Sphere \"Ball\"\n    {\n        double radius.timeSamples = {\n            " + std::to_string(time) + ": " + std::to_string(value) + ",\n        }\n    }\n}\n";
}

// A clip with only a default radius.
std::string
ballWithDefault(double value)
{
    return "#usda 1.0\n\ndef Xform \"Root\"\n{\n    def Sphere \"Ball\"\n    {\n        double radius = " + std::to_string(value) + "\n    }\n}\n";
}

// A stage whose root layer sublayers the first file, as USDRead's layer does, and carries the
// clips on an over of /Root: one clip per file, file i active from stage time times[i].
struct ClipStage {
    PXR_NS::SdfLayerRefPtr manifest;
    PXR_NS::UsdStageRefPtr stage;
};

ClipStage
makeClipStage(const std::vector<std::string>& files,
              const std::vector<double>& stageTimes,
              const std::vector<double>& clipTimes,
              const std::vector<PXR_NS::SdfLayerHandle>& manifestFrom)
{
    ClipStage out;
    PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("clips.usda");

    root->InsertSubLayerPath(files.front());
    out.stage = PXR_NS::UsdStage::Open(root);
    if (!out.stage) {
        return out;
    }
    PXR_NS::UsdPrim prim = out.stage->OverridePrim(PXR_NS::SdfPath("/Root"));
    PXR_NS::UsdClipsAPI clips(prim);
    PXR_NS::VtArray<PXR_NS::SdfAssetPath> assetPaths;
    PXR_NS::VtVec2dArray active, times;
    for (std::size_t i = 0; i < files.size(); ++i) {
        assetPaths.push_back(PXR_NS::SdfAssetPath(files[i]));
        active.push_back(PXR_NS::GfVec2d(stageTimes[i], (double)i));
        times.push_back(PXR_NS::GfVec2d(stageTimes[i], clipTimes[i]));
    }
    out.manifest = PXR_NS::UsdClipsAPI::GenerateClipManifestFromLayers(manifestFrom, PXR_NS::SdfPath("/Root"));
    clips.SetClipAssetPaths(assetPaths);
    clips.SetClipPrimPath("/Root");
    clips.SetClipActive(active);
    clips.SetClipTimes(times);
    if (out.manifest) {
        clips.SetClipManifestAssetPath(PXR_NS::SdfAssetPath(out.manifest->GetIdentifier()));
    }

    return out;
}

double
radiusAt(const PXR_NS::UsdStageRefPtr& stage,
         double time)
{
    double radius = -1.;
    PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/Root/Ball"));

    if (!prim.IsValid() || !prim.GetAttribute(PXR_NS::TfToken("radius")).Get(&radius, PXR_NS::UsdTimeCode(time))) {
        return -1.;
    }

    return radius;
}

// An Alembic file of /Root/Tri, whose first point's x is sampled to the time at every time of
// times.
bool
exportTriangle(const std::string& path,
               const std::vector<double>& times)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("tri.usda");
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);

    if (!stage) {
        return false;
    }
    PXR_NS::UsdGeomXform::Define(stage, PXR_NS::SdfPath("/Root"));
    PXR_NS::UsdGeomMesh mesh = PXR_NS::UsdGeomMesh::Define(stage, PXR_NS::SdfPath("/Root/Tri"));
    mesh.CreateFaceVertexCountsAttr().Set(PXR_NS::VtIntArray(1, 3));
    PXR_NS::VtIntArray indices;
    indices.push_back(0);
    indices.push_back(1);
    indices.push_back(2);
    mesh.CreateFaceVertexIndicesAttr().Set(indices);
    PXR_NS::UsdAttribute points = mesh.CreatePointsAttr();
    for (double time : times) {
        PXR_NS::VtVec3fArray at;
        at.push_back(PXR_NS::GfVec3f((float)time, 0.f, 0.f));
        at.push_back(PXR_NS::GfVec3f(1.f, 0.f, 0.f));
        at.push_back(PXR_NS::GfVec3f(0.f, 1.f, 0.f));
        points.Set(at, PXR_NS::UsdTimeCode(time));
    }

    return layer->Export(path);
}

double
firstPointXAt(const PXR_NS::UsdStageRefPtr& stage,
              double time)
{
    PXR_NS::VtVec3fArray points;
    PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/Root/Tri"));

    if (!prim.IsValid() || !prim.GetAttribute(PXR_NS::TfToken("points")).Get(&points, PXR_NS::UsdTimeCode(time)) || points.empty()) {
        return -1.;
    }

    return points[0][0];
}
} // anonymous namespace

// The clip metadata sits in the layer sublayering the first file, which holds a sample of its
// own: the clips still give every frame its file's value.
TEST(SceneClipsProbe, OneFrameFilesPlayAsOneAnimation)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::vector<std::string> files;
    std::vector<double> stageTimes;
    for (int n = 1; n <= 10; ++n) {
        files.push_back(numbered(dir, "ball", n, "usda"));
        writeText(files.back(), ballSampledAt(n, n * 10.));
        stageTimes.push_back(n);
    }
    PXR_NS::SdfLayerRefPtr first = PXR_NS::SdfLayer::FindOrOpen(files.front());
    ASSERT_TRUE(bool(first));

    ClipStage clipStage = makeClipStage(files, stageTimes, stageTimes, { first });
    ASSERT_TRUE(bool(clipStage.stage));
    ASSERT_TRUE(bool(clipStage.manifest));
    EXPECT_DOUBLE_EQ(10., radiusAt(clipStage.stage, 1.));
    EXPECT_DOUBLE_EQ(50., radiusAt(clipStage.stage, 5.));
    EXPECT_DOUBLE_EQ(100., radiusAt(clipStage.stage, 10.));
    // Between two clips the earlier one holds: its only sample.
    EXPECT_DOUBLE_EQ(50., radiusAt(clipStage.stage, 5.5));
}

// A clip whose sample is not at its number: the clip time maps the stage time onto it.
TEST(SceneClipsProbe, ClipTimesMapOntoSamplesAnywhere)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::vector<std::string> files;
    std::vector<double> stageTimes, clipTimes;
    for (int n = 1; n <= 3; ++n) {
        files.push_back(numbered(dir, "ball", n, "usda"));
        writeText(files.back(), ballSampledAt(0., n * 10.));
        stageTimes.push_back(n);
        clipTimes.push_back(0.);
    }
    PXR_NS::SdfLayerRefPtr first = PXR_NS::SdfLayer::FindOrOpen(files.front());
    ASSERT_TRUE(bool(first));

    ClipStage clipStage = makeClipStage(files, stageTimes, clipTimes, { first });
    ASSERT_TRUE(bool(clipStage.stage));
    EXPECT_DOUBLE_EQ(10., radiusAt(clipStage.stage, 1.));
    EXPECT_DOUBLE_EQ(20., radiusAt(clipStage.stage, 2.));
    EXPECT_DOUBLE_EQ(30., radiusAt(clipStage.stage, 3.));
}

// Reading one frame of a long sequence opens the file active there and no other.
TEST(SceneClipsProbe, ReadingAFrameOpensOnlyItsFile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::vector<std::string> files;
    std::vector<double> stageTimes;
    for (int n = 1; n <= 200; ++n) {
        files.push_back(numbered(dir, "lazy", n, "usda"));
        writeText(files.back(), ballSampledAt(n, n));
        stageTimes.push_back(n);
    }
    PXR_NS::SdfLayerRefPtr first = PXR_NS::SdfLayer::FindOrOpen(files.front());
    ASSERT_TRUE(bool(first));

    ClipStage clipStage = makeClipStage(files, stageTimes, stageTimes, { first });
    ASSERT_TRUE(bool(clipStage.stage));
    EXPECT_DOUBLE_EQ(100., radiusAt(clipStage.stage, 100.));

    int open = 0;
    for (const std::string& file : files) {
        if (PXR_NS::SdfLayer::Find(file)) {
            ++open;
        }
    }
    EXPECT_LE(open, 2);
    EXPECT_TRUE(bool(PXR_NS::SdfLayer::Find(files[99])));
}

// Clips supply time samples only: a file with a default radius adds nothing, and the first
// file's own default shows at every frame.
TEST(SceneClipsProbe, ADefaultOnlyClipSuppliesNoValue)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::vector<std::string> files;
    std::vector<double> stageTimes;
    for (int n = 1; n <= 5; ++n) {
        files.push_back(numbered(dir, "still", n, "usda"));
        writeText(files.back(), ballWithDefault(n * 10.));
        stageTimes.push_back(n);
    }
    PXR_NS::SdfLayerRefPtr first = PXR_NS::SdfLayer::FindOrOpen(files.front());
    ASSERT_TRUE(bool(first));

    ClipStage clipStage = makeClipStage(files, stageTimes, stageTimes, { first });
    ASSERT_TRUE(bool(clipStage.stage));
    EXPECT_DOUBLE_EQ(10., radiusAt(clipStage.stage, 1.));
    EXPECT_DOUBLE_EQ(10., radiusAt(clipStage.stage, 4.));
}

// Alembic files of two samples each, two frames per file, play through clips.
TEST(SceneClipsProbe, AlembicChunksPlayThroughClips)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::vector<std::string> files;
    std::vector<double> stageTimes;
    for (int k = 0; k < 3; ++k) {
        const double start = 1. + 2. * k;
        files.push_back(numbered(dir, "tri", (int)start, "abc"));
        ASSERT_TRUE(exportTriangle(files.back(), { start, start + 1. })) << "USD has no Alembic file-format plug-in to write " << files.back();
        stageTimes.push_back(start);
    }
    PXR_NS::SdfLayerRefPtr first = PXR_NS::SdfLayer::FindOrOpen(files.front());
    ASSERT_TRUE(bool(first));
    EXPECT_FALSE(first->ListAllTimeSamples().empty());

    ClipStage clipStage = makeClipStage(files, stageTimes, stageTimes, { first });
    ASSERT_TRUE(bool(clipStage.stage));
    ASSERT_TRUE(bool(clipStage.manifest));
    EXPECT_NEAR(1., firstPointXAt(clipStage.stage, 1.), 1e-6);
    EXPECT_NEAR(4., firstPointXAt(clipStage.stage, 4.), 1e-6);
    EXPECT_NEAR(5., firstPointXAt(clipStage.stage, 5.), 1e-6);
    EXPECT_NEAR(6., firstPointXAt(clipStage.stage, 6.), 1e-6);
}

// What the Alembic plug-in makes of a file with one sample: the nodes warn about any clip file
// without time samples, so either answer works; this records which one the bundled USD gives.
TEST(SceneClipsProbe, OneSampleAlembicFile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = numbered(dir, "single", 1, "abc");
    ASSERT_TRUE(exportTriangle(path, { 1. })) << "USD has no Alembic file-format plug-in to write " << path;
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(path);
    ASSERT_TRUE(bool(layer));

    const bool sampled = !layer->ListAllTimeSamples().empty();
    ::testing::Test::RecordProperty("oneSampleAlembicHasTimeSamples", sampled ? "true" : "false");
    std::cout << "A one-sample Alembic file reads " << (sampled ? "with time samples" : "as constant, without time samples") << std::endl;
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    ASSERT_TRUE(bool(stage));
    EXPECT_NEAR(1., firstPointXAt(stage, 1.), 1e-6);
}
