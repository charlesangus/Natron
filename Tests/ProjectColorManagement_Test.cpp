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

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <list>
#include <map>
#include <vector>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Icc/IccCube.h"
#include "Engine/Icc/IccProfile.h"
#include "Engine/Icc/IccTransform.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/LogEntry.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/Settings.h"
#include "IccTestProfiles.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kStudioURI = "ocio://studio-config-v4.0.0_aces-v2.0_ocio-v2.5";
const char* const kCGURI = "ocio://cg-config-v4.0.0_aces-v2.0_ocio-v2.5";
const char* const kCustomConfigID = "Custom config";
const char* const kSRGBEncoded = "sRGB Encoded Rec.709 (sRGB)";

bool
contains(const std::vector<std::string>& v,
         const std::string& s)
{
    return std::find(v.begin(), v.end(), s) != v.end();
}
}

TEST(ProjectColorManagement, StudioURIResolvesRolesAndDefaults)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    EXPECT_EQ(std::string(kStudioURI), cm.getConfigSource());
    EXPECT_TRUE(cm.getConfigDirectory().empty());
    EXPECT_EQ("ACEScg", cm.resolveRoleOrName("scene_linear"));
    EXPECT_EQ("ACEScct", cm.resolveRoleOrName("compositing_log"));
    EXPECT_EQ("ACEScg", cm.resolveRoleOrName("ACEScg"));
    EXPECT_TRUE(cm.resolveRoleOrName("no such colourspace").empty());
    EXPECT_EQ("sRGB - Display", cm.getDefaultDisplay());
    EXPECT_EQ("ACES 2.0 - SDR 100 nits (Rec.709)", cm.getDefaultView(cm.getDefaultDisplay()));
    EXPECT_TRUE(contains(cm.getColorSpaces(), "ACEScg"));
    EXPECT_TRUE(contains(cm.getRoles(), "scene_linear"));
    EXPECT_TRUE(contains(cm.getDisplays(), "sRGB - Display"));
    EXPECT_TRUE(contains(cm.getViews("sRGB - Display"), "ACES 2.0 - SDR 100 nits (Rec.709)"));
    EXPECT_FALSE(cm.getLooks().empty());
}

TEST(ProjectColorManagement, CustomConfigResolvesByAbsoluteAndRelativePath)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString file = QDir(dir.path()).filePath(QString::fromUtf8("custom.ocio"));
    {
        std::ofstream out(file.toStdString());
        OCIO_NAMESPACE::Config::CreateRaw()->serialize(out);
    }

    ProjectColorManagement absolute;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, absolute.load(file.toStdString(), std::string(), &error)) << error;
    EXPECT_EQ(QDir(dir.path()).absolutePath().toStdString(), absolute.getConfigDirectory());
    EXPECT_TRUE(contains(absolute.getColorSpaces(), "raw"));

    ProjectColorManagement relative;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, relative.load("custom.ocio", dir.path().toStdString(), &error)) << error;
    EXPECT_EQ(absolute.getConfigSource(), relative.getConfigSource());
}

TEST(ProjectColorManagement, ATransformFileIsFoundAsOpenColorIOFindsIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QDir root(QFileInfo(dir.path()).canonicalFilePath());
    ASSERT_TRUE(root.mkdir(QString::fromUtf8("luts")));
    const std::string profile = root.filePath(QString::fromUtf8("luts/printer.icc")).toStdString();
    const IccTestProfiles::Bytes bytes = IccTestProfiles::hybridRgb();
    {
        std::ofstream out(profile, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        ASSERT_TRUE(out.good());
    }
    const std::string configPath = root.filePath(QString::fromUtf8("config.ocio")).toStdString();
    const std::string archivePath = root.filePath(QString::fromUtf8("config.ocioz")).toStdString();
    {
        const OCIO_NAMESPACE::ConfigRcPtr config = OCIO_NAMESPACE::Config::CreateRaw()->createEditableCopy();
        config->setSearchPath("luts");
        config->setWorkingDir(root.path().toStdString().c_str());
        std::ofstream out(configPath);
        config->serialize(out);
        std::ofstream archived(archivePath, std::ios::binary);
        config->archive(archived);
        ASSERT_TRUE(out.good());
        ASSERT_TRUE(archived.good());
    }
    const std::vector<std::pair<std::string, std::string>> none;
    const std::vector<std::pair<std::string, std::string>> look(1, std::make_pair(std::string("LOOK"), std::string("printer")));

    ProjectColorManagement cm;
    EXPECT_TRUE(cm.findTransformFile(profile, none).path.empty());
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(configPath, std::string(), &error)) << error;
    EXPECT_EQ(profile, cm.findTransformFile(profile, none).path);
    EXPECT_EQ(profile, cm.findTransformFile("printer.icc", none).path);
    EXPECT_EQ(profile, cm.findTransformFile("$LOOK.icc", look).path);
    EXPECT_FALSE(bool(cm.findTransformFile("printer.icc", none).archive));
    EXPECT_TRUE(cm.findTransformFile("$LOOK.icc", none).path.empty());
    EXPECT_TRUE(cm.findTransformFile("missing.icc", none).path.empty());
    EXPECT_TRUE(cm.findTransformFile(std::string(), none).path.empty());

    // The archive holds a copy, so the profile is found without the one on disk.
    ASSERT_TRUE(QFile::remove(QString::fromStdString(profile)));
    OCIO_NAMESPACE::ClearAllCaches();
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(archivePath, std::string(), &error)) << error;
    const ProjectColorManagement::TransformFile archived = cm.findTransformFile("$LOOK.icc", look);
    EXPECT_TRUE(bool(archived.archive));
    EXPECT_FALSE(archived.archiveHash.empty());
    EXPECT_TRUE(bytes == archived.archivedBytes());
    EXPECT_TRUE(cm.findTransformFile("missing.icc", none).path.empty());
    OCIO_NAMESPACE::ClearAllCaches();
}

TEST(ProjectColorManagement, BadPathReturnsAnErrorAndKeepsThePreviousConfig)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;

    error.clear();
    EXPECT_EQ(ProjectColorManagement::eLoadErrorNoSuchFile, cm.load("/no/such/dir/config.ocio", std::string(), &error));
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(std::string(kStudioURI), cm.getConfigSource());

    error.clear();
    EXPECT_NE(ProjectColorManagement::eLoadErrorNone, cm.load("ocio://no-such-builtin-config", std::string(), &error));
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(std::string(kStudioURI), cm.getConfigSource());
}

TEST(ProjectColorManagement, DisplayProcessorMatchesADirectlyBuiltOCIOProcessor)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    const std::string display = cm.getDefaultDisplay();
    const std::string view = cm.getDefaultView(display);

    ProjectColorManagement::DisplayProcessorPtr dp = cm.getDisplayProcessor("ACEScg", display, view, std::string(), &error);
    ASSERT_TRUE(dp != nullptr) << error;
    ASSERT_TRUE(dp->cpu != nullptr);
    EXPECT_FALSE(dp->cacheID.empty());

    OCIO_NAMESPACE::DisplayViewTransformRcPtr transform = OCIO_NAMESPACE::DisplayViewTransform::Create();
    transform->setSrc("ACEScg");
    transform->setDisplay(display.c_str());
    transform->setView(view.c_str());
    OCIO_NAMESPACE::ConstCPUProcessorRcPtr direct = cm.getConfig()->getProcessor(transform, OCIO_NAMESPACE::TRANSFORM_DIR_FORWARD)->getOptimizedCPUProcessor(OCIO_NAMESPACE::BIT_DEPTH_F32, OCIO_NAMESPACE::BIT_DEPTH_F32, OCIO_NAMESPACE::OPTIMIZATION_DEFAULT);

    float expected[3] = { 0.18f, 0.18f, 0.18f };
    float actual[3] = { 0.18f, 0.18f, 0.18f };
    direct->applyRGB(expected);
    dp->cpu->applyRGB(actual);
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(expected[c], actual[c], 1e-5);
    }
}

namespace {
ProjectColorManagement::TransformProcessorPtr
slopeProcessor(const ProjectColorManagement& cm,
               int i)
{
    OCIO_NAMESPACE::CDLTransformRcPtr cdl = OCIO_NAMESPACE::CDLTransform::Create();
    const double slope[3] = { 1. + 0.001 * i, 1., 1. };
    cdl->setSlope(slope);
    std::string error;
    ProjectColorManagement::TransformProcessorPtr p = cm.getTransformProcessor(cdl, std::vector<std::pair<std::string, std::string>>(), &error);
    EXPECT_TRUE(p && p->cpu) << error;

    return p;
}

void
expectSlope(const ProjectColorManagement::TransformProcessorPtr& p,
            int i)
{
    ASSERT_TRUE(p && p->cpu);
    float rgb[3] = { 0.5f, 0.5f, 0.5f };
    p->cpu->applyRGB(rgb);
    EXPECT_NEAR(0.5 * (1. + 0.001 * i), rgb[0], 1e-5) << i;
    EXPECT_NEAR(0.5, rgb[1], 1e-6) << i;
}
}

// Every distinct transform, such as each value a CDL slider passes through, would otherwise stay cached for the
// session. Past the cap the least recently used processor goes, and one a caller still holds keeps working.
TEST(ProjectColorManagement, TransformCacheEvictsTheLeastRecentlyUsedPastItsCap)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    const int cap = static_cast<int>(ProjectColorManagement::kTransformCacheCapacity);

    const ProjectColorManagement::TransformProcessorPtr first = slopeProcessor(cm, 0);
    const ProjectColorManagement::TransformProcessorPtr second = slopeProcessor(cm, 1);
    for (int i = 2; i < cap; ++i) {
        slopeProcessor(cm, i);
    }
    EXPECT_EQ(ProjectColorManagement::kTransformCacheCapacity, cm.getTransformCacheSize());
    // Using the first makes the second the oldest.
    EXPECT_EQ(first, slopeProcessor(cm, 0));

    const ProjectColorManagement::TransformProcessorPtr overflow = slopeProcessor(cm, cap);
    EXPECT_EQ(ProjectColorManagement::kTransformCacheCapacity, cm.getTransformCacheSize());
    expectSlope(overflow, cap);
    EXPECT_EQ(first, slopeProcessor(cm, 0));
    EXPECT_EQ(overflow, slopeProcessor(cm, cap));

    expectSlope(second, 1);
    const ProjectColorManagement::TransformProcessorPtr rebuilt = slopeProcessor(cm, 1);
    EXPECT_NE(second, rebuilt);
    expectSlope(rebuilt, 1);
    EXPECT_EQ(ProjectColorManagement::kTransformCacheCapacity, cm.getTransformCacheSize());
}

TEST(ProjectColorManagement, EqualLookupsShareACacheID)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    const std::string display = cm.getDefaultDisplay();
    const std::string view = cm.getDefaultView(display);

    ProjectColorManagement::DisplayProcessorPtr a = cm.getDisplayProcessor("ACEScg", display, view, std::string(), &error);
    ProjectColorManagement::DisplayProcessorPtr b = cm.getDisplayProcessor("ACEScg", display, view, std::string(), &error);
    ASSERT_TRUE(a && b);
    EXPECT_EQ(a->cacheID, b->cacheID);
    EXPECT_EQ(a->cacheHash, b->cacheHash);

    ProjectColorManagement::DisplayProcessorPtr other = cm.getDisplayProcessor("ACEScct", display, view, std::string(), &error);
    ASSERT_TRUE(other != nullptr);
    EXPECT_NE(a->cacheID, other->cacheID);
}

namespace {
typedef ProjectColorManagement::DisplayTail DisplayTail;
typedef ProjectColorManagement::DisplayProcessorPtr DisplayProcessorPtr;

const char* const kSRGBDisplay = "sRGB - Display";
const char* const kSDRView = "ACES 2.0 - SDR 100 nits (Rec.709)";

IccProfile::Ptr
profileFrom(const IccTestProfiles::Bytes& bytes,
            const char* name)
{
    QString error;
    const IccProfile::Ptr p = IccProfile::fromBytes(bytes, QString::fromLatin1(name), &error);
    EXPECT_TRUE(p != nullptr) << error.toStdString();

    return p;
}

IccProfile::Ptr
sRGBProfile()
{
    return IccProfile::builtin(IccProfile::eBuiltinSRGB);
}

IccTransform::Step
stepTo(const IccProfile::Ptr& profile)
{
    IccTransform::Step step;
    step.profile = profile;

    return step;
}

IccCube::Description
proofOf(const IccProfile::Ptr& input,
        int gridSize)
{
    IccCube::Description d;
    d.content = IccCube::eContentProof;
    d.input = input;
    d.file = stepTo(sRGBProfile());
    d.paper = stepTo(profileFrom(IccTestProfiles::printerRgbLut(), "printer.icc"));
    d.simulation = IccTransform::eSimulatePaperAndInk;
    d.gridSize = gridSize;

    return d;
}

IccCube::Description
monitorOf(const IccProfile::Ptr& input,
          const IccProfile::Ptr& monitor,
          int gridSize)
{
    IccCube::Description d;
    d.content = IccCube::eContentMonitor;
    d.input = input;
    d.monitor = stepTo(monitor);
    d.gridSize = gridSize;

    return d;
}

IccCube::Ptr
bakeCube(const IccCube::Description& d)
{
    QString error;
    const IccCube::Ptr cube = IccCube::bake(d, nullptr, &error);
    EXPECT_TRUE(cube != nullptr) << error.toStdString();

    return cube;
}

DisplayTail::Ptr
makeTail(const IccProfile::Ptr& input,
         const IccCube::Ptr& proof,
         const IccCube::Ptr& monitorCube)
{
    DisplayTail::Monitor monitor;
    monitor.cube = monitorCube;
    std::string error;
    const DisplayTail::Ptr tail = DisplayTail::create(input, proof, monitor, &error);
    EXPECT_TRUE(tail != nullptr) << error;

    return tail;
}

DisplayTail::Ptr
monitorTail(const IccProfile::Ptr& monitor,
            int gridSize)
{
    const IccProfile::Ptr input = IccTransform::wideContainer();

    return makeTail(input, IccCube::Ptr(), bakeCube(monitorOf(input, monitor, gridSize)));
}

// Scene-linear RGBA over the range a picture covers, with some negative and very bright values.
std::vector<float>
scenePixels(int count)
{
    std::vector<float> v(4 * static_cast<std::size_t>(count), 1.f);
    std::uint32_t state = 2026u;
    for (int i = 0; i < count; ++i) {
        for (int c = 0; c < 3; ++c) {
            state = state * 1664525u + 1013904223u;
            const float u = (state >> 8) / 16777216.f;
            v[4 * i + c] = (i % 16 == 0) ? 4.f * u - 1.f : std::exp2(14.f * u - 10.f);
        }
        if (i % 5 == 0) {
            v[4 * i + 1] = v[4 * i + 2] = v[4 * i];
        }
    }

    return v;
}

std::vector<float>
applyExact(const DisplayProcessorPtr& processor,
           std::vector<float> rgba)
{
    OCIO_NAMESPACE::PackedImageDesc image(rgba.data(), static_cast<long>(rgba.size() / 4), 1, 4);
    processor->cpu->apply(image);

    return rgba;
}

// What the profiles say the shown picture becomes, computed without a cube.
std::vector<float>
applyIcc(const std::vector<IccTransform::Ptr>& steps,
         const std::vector<float>& rgba)
{
    const std::size_t count = rgba.size() / 4;
    std::vector<float> rgb(3 * count);
    for (std::size_t i = 0; i < count; ++i) {
        std::copy(&rgba[4 * i], &rgba[4 * i] + 3, &rgb[3 * i]);
    }
    for (const IccTransform::Ptr& step : steps) {
        step->apply(rgb.data(), rgb.data(), count);
    }
    std::vector<float> out(rgba);
    for (std::size_t i = 0; i < count; ++i) {
        std::copy(&rgb[3 * i], &rgb[3 * i] + 3, &out[4 * i]);
    }

    return out;
}

struct Difference {
    double mean;
    double max;
};

Difference
differenceOf(const std::vector<float>& a,
             const std::vector<float>& b)
{
    Difference d = { 0., 0. };
    for (std::size_t i = 0; i < a.size(); ++i) {
        const double x = std::min(1., std::max(0., static_cast<double>(a[i])));
        const double y = std::min(1., std::max(0., static_cast<double>(b[i])));
        d.mean += std::fabs(x - y) / a.size();
        d.max = std::max(d.max, std::fabs(x - y));
    }

    return d;
}

template <typename T>
std::string
printed(const T& transform)
{
    std::ostringstream s;
    s << *transform;

    return s.str();
}

ProjectColorManagement::LoadErrorEnum
loadEdited(ProjectColorManagement& cm,
           const QTemporaryDir& dir,
           const OCIO_NAMESPACE::ConstConfigRcPtr& config)
{
    const std::string file = QDir(dir.path()).filePath(QString::fromUtf8("edited.ocio")).toStdString();
    {
        std::ofstream out(file);
        config->serialize(out);
    }
    std::string error;
    const ProjectColorManagement::LoadErrorEnum result = cm.load(file, std::string(), &error);
    EXPECT_EQ(ProjectColorManagement::eLoadErrorNone, result) << error;

    return result;
}
}

TEST(ProjectColorManagement, ANullTailGivesThePlainDisplayProcessor)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    const DisplayProcessorPtr plain = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), &error);
    ASSERT_TRUE(plain != nullptr) << error;
    const std::string cacheID = plain->cacheID;
    EXPECT_TRUE(plain->tailKey.isEmpty());

    error = "stale";
    EXPECT_EQ(plain, cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), DisplayTail::Ptr(), &error));
    EXPECT_TRUE(error.empty());

    const DisplayTail::Ptr tail = monitorTail(sRGBProfile(), 9);
    ASSERT_TRUE(tail != nullptr);
    const DisplayProcessorPtr tailed = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), tail, &error);
    ASSERT_TRUE(tailed != nullptr);
    EXPECT_TRUE(error.empty()) << error;
    EXPECT_TRUE(tail->key() == tailed->tailKey);
    EXPECT_NE(cacheID, tailed->cacheID);

    // A processor with a tail leaves no trace on the plain one, not even on one built afterwards.
    EXPECT_EQ(plain, cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), &error));
    cm.reloadFile(std::string());
    const DisplayProcessorPtr rebuilt = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), &error);
    ASSERT_TRUE(rebuilt != nullptr) << error;
    EXPECT_EQ(cacheID, rebuilt->cacheID);
    EXPECT_EQ(plain->cacheHash, rebuilt->cacheHash);
}

// OpenColorIO's processor cache sees only a table's size and value range, so with that cache on the second
// tail would show the first one's colours.
TEST(ProjectColorManagement, TailsWhoseCubesDescribeThemselvesAlikeStayApart)
{
    const IccProfile::Ptr input = IccTransform::wideContainer();
    const IccCube::Ptr cubeA = bakeCube(monitorOf(input, sRGBProfile(), 17));
    const IccCube::Ptr cubeB = bakeCube(monitorOf(input, IccProfile::builtin(IccProfile::eBuiltinAdobeRgb), 17));
    ASSERT_TRUE(cubeA && cubeB);
    ASSERT_EQ(printed(cubeA->toLut3D()), printed(cubeB->toLut3D()));

    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    const DisplayProcessorPtr a = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), makeTail(input, IccCube::Ptr(), cubeA), &error);
    const DisplayProcessorPtr b = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), makeTail(input, IccCube::Ptr(), cubeB), &error);
    ASSERT_TRUE(a && b);
    EXPECT_TRUE(error.empty()) << error;
    EXPECT_NE(a->cacheID, b->cacheID);
    EXPECT_NE(a->cacheHash, b->cacheHash);
    EXPECT_NE(std::string(a->processor->getCacheID()), std::string(b->processor->getCacheID()));

    // That cache is on for getTransformProcessor(), so no table may go through it.
    EXPECT_EQ(0u, cm.getTransformCacheSize());

    const std::vector<float> green = { 0.02f, 0.4f, 0.02f, 1.f };
    EXPECT_GT(differenceOf(applyExact(a, green), applyExact(b, green)).max, 0.1);
}

TEST(ProjectColorManagement, EqualTailsShareAProcessorAndOldOnesAreDropped)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    const auto processorOf = [&](int gridSize) {
        return cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), monitorTail(sRGBProfile(), gridSize), &error);
    };
    const int capacity = static_cast<int>(ProjectColorManagement::kDisplayTailCacheCapacity);
    const DisplayProcessorPtr first = processorOf(3);
    ASSERT_TRUE(first != nullptr);
    EXPECT_FALSE(first->tailKey.isEmpty()) << error;
    EXPECT_EQ(first, processorOf(3));
    EXPECT_EQ(1u, cm.getDisplayTailCacheSize());

    const DisplayProcessorPtr second = processorOf(4);
    for (int i = 2; i < capacity; ++i) {
        processorOf(3 + i);
    }
    EXPECT_EQ(ProjectColorManagement::kDisplayTailCacheCapacity, cm.getDisplayTailCacheSize());
    // Using the first makes the second the oldest.
    EXPECT_EQ(first, processorOf(3));
    processorOf(3 + capacity);
    EXPECT_EQ(ProjectColorManagement::kDisplayTailCacheCapacity, cm.getDisplayTailCacheSize());
    EXPECT_EQ(first, processorOf(3));
    EXPECT_NE(second, processorOf(4));
}

TEST(ProjectColorManagement, ADisplayTailRefusesStagesItCannotApply)
{
    const IccProfile::Ptr wide = IccTransform::wideContainer();
    const IccProfile::Ptr synthetic = profileFrom(IccTestProfiles::monitorRgb(), "monitor.icc");
    const IccCube::Ptr cube = bakeCube(monitorOf(wide, sRGBProfile(), 3));
    const auto refused = [](const IccProfile::Ptr& input, const IccCube::Ptr& proof, const DisplayTail::Monitor& monitor) {
        std::string error;
        const bool isNull = !DisplayTail::create(input, proof, monitor, &error);

        return isNull && !error.empty();
    };
    DisplayTail::Monitor none;
    DisplayTail::Monitor ofCube;
    ofCube.cube = cube;
    DisplayTail::Monitor unnamed;
    unnamed.fromXyzD65 = OCIO_NAMESPACE::MatrixTransform::Create();
    DisplayTail::Monitor both(ofCube);
    both.fromXyzD65 = unnamed.fromXyzD65;
    both.fromXyzD65Key = QByteArray("matrix");

    EXPECT_TRUE(refused(wide, IccCube::Ptr(), none));
    EXPECT_TRUE(refused(IccProfile::Ptr(), IccCube::Ptr(), ofCube));
    EXPECT_TRUE(refused(synthetic, IccCube::Ptr(), ofCube));
    EXPECT_TRUE(refused(wide, cube, none));
    EXPECT_TRUE(refused(wide, IccCube::Ptr(), unnamed));
    EXPECT_TRUE(refused(wide, IccCube::Ptr(), both));
    EXPECT_FALSE(refused(wide, IccCube::Ptr(), ofCube));
}

TEST(ProjectColorManagement, ADisplayTailRefusesCubesBakedForAnotherInput)
{
    const IccProfile::Ptr wide = IccTransform::wideContainer();
    const IccProfile::Ptr p3 = IccProfile::builtin(IccProfile::eBuiltinDisplayP3);
    const IccProfile::Ptr monitor = profileFrom(IccTestProfiles::monitorRgb(), "monitor.icc");
    const IccCube::Ptr proofOfWide = bakeCube(proofOf(wide, 9));
    const IccCube::Ptr monitorFromWide = bakeCube(monitorOf(wide, monitor, 9));
    const IccCube::Ptr monitorFromP3 = bakeCube(monitorOf(p3, monitor, 9));
    const auto isMade = [](const IccProfile::Ptr& input, const IccCube::Ptr& proof, const IccCube::Ptr& cube) {
        DisplayTail::Monitor monitorStage;
        monitorStage.cube = cube;
        std::string error;

        return DisplayTail::create(input, proof, monitorStage, &error) != nullptr;
    };

    EXPECT_TRUE(isMade(wide, proofOfWide, IccCube::Ptr()));
    EXPECT_FALSE(isMade(p3, proofOfWide, IccCube::Ptr()));
    EXPECT_FALSE(isMade(sRGBProfile(), proofOfWide, monitorFromWide));

    EXPECT_TRUE(isMade(wide, IccCube::Ptr(), monitorFromWide));
    EXPECT_FALSE(isMade(p3, IccCube::Ptr(), monitorFromWide));
    EXPECT_TRUE(isMade(p3, IccCube::Ptr(), monitorFromP3));

    EXPECT_TRUE(isMade(wide, proofOfWide, monitorFromWide));
    EXPECT_FALSE(isMade(wide, proofOfWide, monitorFromP3));
    EXPECT_FALSE(isMade(wide, IccCube::Ptr(), monitorFromP3));
}

TEST(ProjectColorManagement, ATailedProcessorMatchesTheProfilesDirectly)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    const std::vector<float> scene = scenePixels(8000);
    const DisplayProcessorPtr plain = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), &error);
    ASSERT_TRUE(plain != nullptr) << error;
    const std::vector<float> picture = applyExact(plain, scene);

    const IccProfile::Ptr wide = IccTransform::wideContainer();
    const IccProfile::Ptr monitor = profileFrom(IccTestProfiles::monitorRgb(), "monitor.icc");
    const IccProfile::Ptr inputs[] = { sRGBProfile(), IccProfile::builtin(IccProfile::eBuiltinAdobeRgb), IccProfile::builtin(IccProfile::eBuiltinDisplayP3), wide };
    QString iccError;
    const IccTransform::Ptr shown = IccTransform::toMonitor(wide, stepTo(monitor), &iccError);
    ASSERT_TRUE(shown != nullptr) << iccError.toStdString();
    const IccCube::Ptr shownCube = bakeCube(monitorOf(wide, monitor, 65));

    for (const IccProfile::Ptr& input : inputs) {
        const IccCube::Description proof = proofOf(input, 65);
        const IccTransform::Ptr encode = IccTransform::toFile(sRGBProfile(), stepTo(input), &iccError);
        ASSERT_TRUE(encode != nullptr) << iccError.toStdString();
        const IccTransform::Ptr paper = IccTransform::proof(IccTransform::toFile(input, proof.file, &iccError), proof.paper, proof.simulation, &iccError);
        ASSERT_TRUE(paper != nullptr) << iccError.toStdString();
        const IccTransform::Ptr direct = IccTransform::toMonitor(input, stepTo(monitor), &iccError);
        ASSERT_TRUE(direct != nullptr) << iccError.toStdString();
        const IccCube::Ptr proofCube = bakeCube(proof);

        const struct {
            const char* name;
            DisplayTail::Ptr tail;
            std::vector<IccTransform::Ptr> steps;
        } cases[] = {
            { "proof", makeTail(input, proofCube, IccCube::Ptr()), { encode, paper } },
            { "proof and monitor", makeTail(input, proofCube, shownCube), { encode, paper, shown } },
            { "monitor", makeTail(input, IccCube::Ptr(), bakeCube(monitorOf(input, monitor, 65))), { encode, direct } },
        };
        for (const auto& c : cases) {
            const DisplayProcessorPtr processor = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), c.tail, &error);
            ASSERT_TRUE(processor != nullptr);
            ASSERT_TRUE(error.empty()) << error;
            const Difference d = differenceOf(applyIcc(c.steps, picture), applyExact(processor, scene));
            EXPECT_LT(d.mean, 0.002) << c.name << " from " << input->name().toStdString();
            EXPECT_LT(d.max, 0.03) << c.name << " from " << input->name().toStdString();
        }
    }
}

TEST(ProjectColorManagement, AMatrixMonitorProfileReadByOpenColorIOMatchesItsCube)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const IccTestProfiles::Bytes bytes = IccTestProfiles::monitorRgb();
    const std::string path = QDir(dir.path()).filePath(QString::fromUtf8("monitor.icc")).toStdString();
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    const IccProfile::Ptr profile = profileFrom(bytes, "monitor.icc");
    OCIO_NAMESPACE::FileTransformRcPtr file = OCIO_NAMESPACE::FileTransform::Create();
    file->setSrc(path.c_str());
    DisplayTail::Monitor monitor;
    monitor.fromXyzD65 = file;
    monitor.fromXyzD65Key = profile->sha256();

    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    const std::vector<float> scene = scenePixels(8000);
    const IccProfile::Ptr wide = IccTransform::wideContainer();
    const IccCube::Ptr proofs[] = { IccCube::Ptr(), bakeCube(proofOf(wide, 33)) };
    const IccCube::Ptr cube = bakeCube(monitorOf(wide, profile, 65));
    for (const IccCube::Ptr& proof : proofs) {
        const DisplayTail::Ptr tail = DisplayTail::create(proof ? wide : IccProfile::Ptr(), proof, monitor, &error);
        ASSERT_TRUE(tail != nullptr) << error;
        const DisplayProcessorPtr exact = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), tail, &error);
        ASSERT_TRUE(exact != nullptr);
        ASSERT_TRUE(error.empty()) << error;
        const DisplayProcessorPtr sampled = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), makeTail(wide, proof, cube), &error);
        ASSERT_TRUE(sampled != nullptr);
        ASSERT_TRUE(error.empty()) << error;
        const Difference d = differenceOf(applyExact(exact, scene), applyExact(sampled, scene));
        EXPECT_LT(d.mean, 0.002) << (proof ? "after a proof" : "alone");
        EXPECT_LT(d.max, 0.03) << (proof ? "after a proof" : "alone");
    }
}

// The default view transform here tone maps, and must not be applied again on the way to CIE XYZ.
TEST(ProjectColorManagement, ATailAfterASceneReferredViewSkipsTheDefaultViewTransform)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ProjectColorManagement cm;
    OCIO_NAMESPACE::ConfigRcPtr config = OCIO_NAMESPACE::Config::CreateFromFile(kStudioURI)->createEditableCopy();
    config->setDefaultViewTransformName(kSDRView);
    config->addDisplayView(kSRGBDisplay, "Scene", kSRGBEncoded, "");
    config->setActiveViews("");
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, loadEdited(cm, dir, config));

    std::string error;
    const DisplayProcessorPtr plain = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, "Scene", std::string(), &error);
    ASSERT_TRUE(plain != nullptr) << error;
    const IccProfile::Ptr monitor = IccProfile::builtin(IccProfile::eBuiltinDisplayP3);
    const DisplayProcessorPtr tailed = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, "Scene", std::string(), monitorTail(monitor, 65), &error);
    ASSERT_TRUE(tailed != nullptr);
    ASSERT_TRUE(error.empty()) << error;

    QString iccError;
    const IccTransform::Ptr direct = IccTransform::toMonitor(sRGBProfile(), stepTo(monitor), &iccError);
    ASSERT_TRUE(direct != nullptr) << iccError.toStdString();
    std::vector<float> scene;
    for (int i = 0; i <= 20; ++i) {
        const float v = 0.05f * i;
        const float pixels[8] = { v, v, v, 1.f, 0.4f * v + 0.2f, 0.3f, 0.5f - 0.4f * v, 1.f };
        scene.insert(scene.end(), pixels, pixels + 8);
    }
    EXPECT_LT(differenceOf(applyIcc({ direct }, applyExact(plain, scene)), applyExact(tailed, scene)).max, 0.01);
}

TEST(ProjectColorManagement, AViewWithoutKnownColoursKeepsThePlainProcessorAndSaysWhy)
{
    const DisplayTail::Ptr tail = monitorTail(sRGBProfile(), 5);
    ASSERT_TRUE(tail != nullptr);
    const auto expectPlain = [&](const ProjectColorManagement& cm, const char* display, const char* view, const char* word) {
        std::string error;
        const DisplayProcessorPtr plain = cm.getDisplayProcessor("ACEScg", display, view, std::string(), &error);
        ASSERT_TRUE(plain != nullptr) << error;
        EXPECT_EQ(plain, cm.getDisplayProcessor("ACEScg", display, view, std::string(), tail, &error)) << view;
        EXPECT_NE(std::string::npos, error.find(word)) << error;
        EXPECT_TRUE(plain->tailKey.isEmpty());
        EXPECT_EQ(0u, cm.getDisplayTailCacheSize());
    };

    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    expectPlain(cm, kSRGBDisplay, "Raw", "data");
    EXPECT_FALSE(cm.getDisplayProcessor("ACEScg", kSRGBDisplay, "no such view", std::string(), tail, &error));
    EXPECT_FALSE(error.empty());

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ProjectColorManagement bare;
    OCIO_NAMESPACE::ConfigRcPtr config = OCIO_NAMESPACE::Config::CreateFromFile(kStudioURI)->createEditableCopy();
    config->setRole("cie_xyz_d65_interchange", nullptr);
    config->setRole("aces_interchange", nullptr);
    config->addDisplayView(kSRGBDisplay, "Scene", kSRGBEncoded, "");
    config->setActiveViews("");
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, loadEdited(bare, dir, config));
    expectPlain(bare, kSRGBDisplay, kSDRView, "cie_xyz_d65_interchange");
    expectPlain(bare, kSRGBDisplay, "Scene", "aces_interchange");
}

TEST(ProjectColorManagement, ReloadingDropsDisplayProcessors)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    const DisplayTail::Ptr tail = monitorTail(IccProfile::builtin(IccProfile::eBuiltinDisplayP3), 17);
    const std::vector<float> scene = scenePixels(64);
    const DisplayProcessorPtr plain = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), &error);
    const DisplayProcessorPtr tailed = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), tail, &error);
    ASSERT_TRUE(plain && tailed);
    const std::vector<float> before = applyExact(tailed, scene);

    cm.reloadFile("/no/such/profile.icc");
    EXPECT_EQ(0u, cm.getDisplayTailCacheSize());
    EXPECT_NE(plain, cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), &error));
    const DisplayProcessorPtr rebuilt = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), tail, &error);
    ASSERT_TRUE(rebuilt != nullptr);
    EXPECT_NE(tailed, rebuilt);
    EXPECT_EQ(tailed->cacheID, rebuilt->cacheID);

    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kCGURI, std::string(), &error)) << error;
    EXPECT_EQ(0u, cm.getDisplayTailCacheSize());
    // A processor a viewer still holds outlives its config.
    EXPECT_EQ(before, applyExact(tailed, scene));
}

TEST(ProjectColorManagement, TailsSurviveConfigsReloadingInAnotherThread)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    const DisplayTail::Ptr tails[] = { monitorTail(sRGBProfile(), 5), monitorTail(IccProfile::builtin(IccProfile::eBuiltinAdobeRgb), 5) };
    const std::vector<float> scene = scenePixels(16);
    std::vector<float> expected[2];
    for (int t = 0; t < 2; ++t) {
        expected[t] = applyExact(cm.getDisplayProcessor("ACEScg", kSRGBDisplay, "Un-tone-mapped", std::string(), tails[t], &error), scene);
        ASSERT_TRUE(error.empty()) << error;
    }

    std::atomic<bool> done(false);
    std::atomic<int> wrong(0);
    std::vector<std::thread> readers;
    for (int t = 0; t < 2; ++t) {
        readers.emplace_back([&, t]() {
            while (!done) {
                std::string readerError;
                const DisplayProcessorPtr p = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, "Un-tone-mapped", std::string(), tails[t], &readerError);
                if (!p || !readerError.empty() || (p->tailKey != tails[t]->key()) || (applyExact(p, scene) != expected[t])) {
                    ++wrong;
                }
            }
        });
    }
    for (int i = 0; i < 20; ++i) {
        cm.reloadFile(std::string());
        std::string loadError;
        EXPECT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load((i % 2) ? kStudioURI : kCGURI, std::string(), &loadError)) << loadError;
    }
    done = true;
    for (std::thread& reader : readers) {
        reader.join();
    }
    EXPECT_EQ(0, wrong.load());
}

TEST(ProjectColorManagement, ATailKeepsEightBitOutputWithinACodeValue)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    const IccProfile::Ptr wide = IccTransform::wideContainer();
    const IccProfile::Ptr p3 = IccProfile::builtin(IccProfile::eBuiltinDisplayP3);
    const IccCube::Ptr proof = bakeCube(proofOf(p3, 65));
    const IccCube::Ptr printer = bakeCube(monitorOf(wide, profileFrom(IccTestProfiles::printerRgbLut(), "printer.icc"), 65));
    const IccCube::Ptr monitor = bakeCube(monitorOf(wide, profileFrom(IccTestProfiles::monitorRgb(), "monitor.icc"), 65));
    const DisplayTail::Ptr tails[] = {
        makeTail(p3, proof, IccCube::Ptr()),
        makeTail(p3, proof, monitor),
        makeTail(wide, IccCube::Ptr(), monitor),
        makeTail(wide, IccCube::Ptr(), printer),
    };
    const std::vector<float> scene = scenePixels(200000);
    for (std::size_t t = 0; t < sizeof(tails) / sizeof(tails[0]); ++t) {
        const DisplayProcessorPtr processor = cm.getDisplayProcessor("ACEScg", kSRGBDisplay, kSDRView, std::string(), tails[t], &error);
        ASSERT_TRUE(processor != nullptr);
        ASSERT_TRUE(error.empty()) << error;
        const std::vector<float> exact = applyExact(processor, scene);
        std::vector<float> fast(scene);
        processor->applyForEightBitOutput(fast.data(), static_cast<int>(fast.size() / 4));
        int worst = 0;
        for (std::size_t i = 0; i < exact.size(); ++i) {
            const int a = static_cast<int>(std::min(1.f, std::max(0.f, exact[i])) * 255.f + 0.5f);
            const int b = static_cast<int>(std::min(1.f, std::max(0.f, fast[i])) * 255.f + 0.5f);
            worst = std::max(worst, std::abs(a - b));
        }
        EXPECT_LE(worst, 1) << "tail " << t;
    }
}

TEST(ProjectColorManagement, ColorPickingRoundTripsThroughTheWorkingSpace)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    cm.setWorkingSpace("ACEScg");

    float r = 0.18f, g = 0.18f, b = 0.18f;
    cm.workingToColorPicking(&r, &g, &b);
    EXPECT_NEAR(0.4613f, r, 1e-3);
    EXPECT_NEAR(0.4613f, g, 1e-3);
    EXPECT_NEAR(0.4613f, b, 1e-3);

    cm.colorPickingToWorking(&r, &g, &b);
    EXPECT_NEAR(0.18f, r, 1e-4);
    EXPECT_NEAR(0.18f, g, 1e-4);
    EXPECT_NEAR(0.18f, b, 1e-4);
}

TEST(ProjectColorManagement, BuiltinConfigOptionsListTheRegistryPlusCustom)
{
    const std::vector<ChoiceOption> options = ProjectColorManagement::builtinConfigOptions();
    ASSERT_EQ(9u, options.size());
    EXPECT_EQ("Custom config", options.back().id);
    int recommended = 0;
    for (std::size_t i = 0; i + 1 < options.size(); ++i) {
        EXPECT_EQ(0u, options[i].id.find("ocio://"));
        if (options[i].label.find("(recommended)") != std::string::npos) {
            ++recommended;
        }
    }
    EXPECT_GE(recommended, 1);
}

TEST(ProjectColorManagement, ConfigChangedCallbacksFireUntilRemoved)
{
    ProjectColorManagement cm;
    int calls = 0;
    const int id = cm.addConfigChangedCallback([&calls]() { ++calls; });
    cm.notifyConfigChanged();
    EXPECT_EQ(1, calls);
    cm.removeConfigChangedCallback(id);
    cm.notifyConfigChanged();
    EXPECT_EQ(1, calls);
}

namespace {
void
xyFromColumn(const double m[9],
             int column,
             double* x,
             double* y)
{
    const double X = m[0 * 3 + column];
    const double Y = m[1 * 3 + column];
    const double Z = m[2 * 3 + column];
    const double sum = X + Y + Z;

    *x = X / sum;
    *y = Y / sum;
}
} // namespace

TEST(ProjectColorManagement, ACEScgWorkingGivesTheAP1LumaAndPrimaries)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    cm.setWorkingSpace("ACEScg");

    double w[3];
    cm.getWorkingLuma(w);
    // ACEScg's own white is ACES D60; the D65 interchange role chromatically adapts to it, so
    // these are AP1's weights and chromaticities after that adaptation, not the D60-native ones
    // quoted in ST 2065-1.
    EXPECT_NEAR(0.2676722, w[0], 1e-4);
    EXPECT_NEAR(0.6743400, w[1], 1e-4);
    EXPECT_NEAR(0.0579878, w[2], 1e-4);

    double m[9];
    ASSERT_TRUE(cm.getWorkingToXYZ(m));
    const double kAP1[3][2] = {
        { 0.7131959, 0.2926889 },
        { 0.1595085, 0.8387885 },
        { 0.1286730, 0.0438956 }
    };
    for (int c = 0; c < 3; ++c) {
        double x, y;
        xyFromColumn(m, c, &x, &y);
        EXPECT_NEAR(kAP1[c][0], x, 1e-4) << "column " << c;
        EXPECT_NEAR(kAP1[c][1], y, 1e-4) << "column " << c;
    }
}

TEST(ProjectColorManagement, LinRec709WorkingGivesTheRec709Luma)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    cm.setWorkingSpace("lin_rec709");

    double m[9];
    ASSERT_TRUE(cm.getWorkingToXYZ(m));

    double w[3];
    cm.getWorkingLuma(w);
    EXPECT_NEAR(0.2126729, w[0], 1e-4);
    EXPECT_NEAR(0.7151522, w[1], 1e-4);
    EXPECT_NEAR(0.0721750, w[2], 1e-4);
    // The matrix is probed through OCIO in single precision, so its Y row only sums to 1 to
    // about 1e-7; w is that row renormalised.
    const double ySum = m[3] + m[4] + m[5];
    EXPECT_NEAR(1.0, ySum, 1e-6);
    EXPECT_NEAR(m[3] / ySum, w[0], 1e-12);
    EXPECT_NEAR(m[4] / ySum, w[1], 1e-12);
    EXPECT_NEAR(m[5] / ySum, w[2], 1e-12);
}

TEST(ProjectColorManagement, LogWorkingReportsANonlinearProbeAndTheFallbackLuma)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    const std::string logSpace = cm.resolveRoleOrName("compositing_log");
    ASSERT_FALSE(logSpace.empty());
    cm.setWorkingSpace(logSpace);

    double m[9];
    EXPECT_FALSE(cm.getWorkingToXYZ(m));

    double coefs[3] = { 0., 0., 0. };
    cm.getConfig()->getDefaultLumaCoefs(coefs);
    double sum = coefs[0] + coefs[1] + coefs[2];
    if (sum <= 1e-8) {
        coefs[0] = 0.2126;
        coefs[1] = 0.7152;
        coefs[2] = 0.0722;
        sum = coefs[0] + coefs[1] + coefs[2];
    }

    double w[3];
    cm.getWorkingLuma(w);
    EXPECT_NEAR(coefs[0] / sum, w[0], 1e-9);
    EXPECT_NEAR(coefs[1] / sum, w[1], 1e-9);
    EXPECT_NEAR(coefs[2] / sum, w[2], 1e-9);
    EXPECT_NEAR(1.0, w[0] + w[1] + w[2], 1e-9);
}

TEST(ProjectColorManagement, AConfigChangeRefreshesTheColorimetryCache)
{
    ProjectColorManagement cm;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(kStudioURI, std::string(), &error)) << error;
    cm.setWorkingSpace("ACEScg");

    double beforeMatrix[9];
    ASSERT_TRUE(cm.getWorkingToXYZ(beforeMatrix));
    double beforeLuma[3];
    cm.getWorkingLuma(beforeLuma);
    EXPECT_NEAR(0.2676722, beforeLuma[0], 1e-4);

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString file = QDir(dir.path()).filePath(QString::fromUtf8("raw.ocio"));
    {
        std::ofstream out(file.toStdString());
        OCIO_NAMESPACE::Config::CreateRaw()->serialize(out);
    }
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cm.load(file.toStdString(), std::string(), &error)) << error;
    cm.setWorkingSpace("raw");

    double afterMatrix[9];
    const bool afterMatrixValid = cm.getWorkingToXYZ(afterMatrix);
    double afterLuma[3];
    cm.getWorkingLuma(afterLuma);

    // The raw config has no "cie_xyz_d65_interchange" role, so the matrix falls back, and its
    // luma is nowhere near ACEScg's AP1 weights: the cache was rebuilt, not left stale.
    EXPECT_FALSE(afterMatrixValid);
    EXPECT_NEAR(1.0, afterLuma[0] + afterLuma[1] + afterLuma[2], 1e-9);
    EXPECT_GT(beforeLuma[0] - afterLuma[0], 1e-3);
}

namespace {
ProjectPtr
project()
{
    return appPTR->getTopLevelInstance()->getProject();
}

KnobChoicePtr
choiceKnob(const char* name)
{
    return project()->getKnobByNameAndType<KnobChoice>(name);
}

KnobFilePtr
configFileKnob()
{
    return project()->getKnobByNameAndType<KnobFile>("ocioConfigFile");
}

std::string
activeID(const char* name)
{
    KnobChoicePtr knob = choiceKnob(name);

    return knob ? knob->getActiveEntry().id : std::string("<missing>");
}

bool
hasEntry(const char* name,
         const std::string& id)
{
    const std::vector<ChoiceOption> entries = choiceKnob(name)->getEntries_mt_safe();

    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].id == id) {
            return true;
        }
    }

    return false;
}

std::string
firstEntryOtherThan(const char* name,
                    const std::string& id)
{
    const std::vector<ChoiceOption> entries = choiceKnob(name)->getEntries_mt_safe();

    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].id != id) {
            return entries[i].id;
        }
    }

    return std::string();
}

std::list<QString>
colorFallbackWarnings()
{
    std::list<LogEntry> log;
    std::list<QString> ret;

    appPTR->getErrorLog_mt_safe(&log);
    for (std::list<LogEntry>::const_iterator it = log.begin(); it != log.end(); ++it) {
        if (it->message.contains(QString::fromUtf8("does not define some of the project's colorspaces"))) {
            ret.push_back(it->message);
        }
    }

    return ret;
}

QString
writeRawConfig(const QTemporaryDir& dir)
{
    const QString file = QDir(dir.path()).filePath(QString::fromUtf8("raw.ocio"));

    {
        std::ofstream out(file.toStdString());
        OCIO_NAMESPACE::Config::CreateRaw()->serialize(out);
    }

    return file;
}
} // namespace

class ProjectColorManagementPageTest
    : public testing::Test {
protected:
    virtual void SetUp()
    {
        project()->reset(false, true);
        appPTR->clearErrorLog_mt_safe();
    }

    virtual void TearDown()
    {
        project()->reset(false, true);
    }

    void saveResetAndLoad(const QTemporaryDir& tmp,
                          const char* fileName)
    {
        const QString dirPath = tmp.path() + QLatin1Char('/');
        QString saved;

        ASSERT_TRUE(project()->saveProject(dirPath, QString::fromUtf8(fileName), &saved));
        ASSERT_TRUE(QFile::exists(saved));
        project()->reset(false, true);
        ASSERT_TRUE(project()->loadProject(dirPath, QString::fromUtf8(fileName)));
    }
};

TEST_F(ProjectColorManagementPageTest, NewProjectUsesStudioACEScgAndTheFileAndViewerDefaults)
{
    ProjectColorManagement reference;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, reference.load(kStudioURI, std::string(), &error)) << error;

    EXPECT_EQ(std::string(kStudioURI), activeID("ocioConfig"));
    EXPECT_EQ(std::string(kStudioURI), project()->getOCIOConfigSource());
    EXPECT_EQ(std::string(kStudioURI), project()->getColorManagement()->getConfigSource());
    EXPECT_FALSE(configFileKnob()->isEnabled(0));

    EXPECT_EQ("ACEScg", project()->getWorkingColorSpace());
    EXPECT_EQ(kSRGBEncoded, project()->getFileColorSpace(eFileColorCategory8Bit));
    EXPECT_EQ(kSRGBEncoded, project()->getFileColorSpace(eFileColorCategory16Bit));
    EXPECT_EQ("ACEScct", project()->getFileColorSpace(eFileColorCategoryLog));
    EXPECT_EQ("ACEScg", project()->getFileColorSpace(eFileColorCategoryFloat));

    std::string display, view;
    project()->getDefaultDisplayView(&display, &view);
    EXPECT_EQ(reference.getDefaultDisplay(), display);
    EXPECT_EQ(reference.getDefaultView(display), view);
    EXPECT_EQ("sRGB - Display", display);
    EXPECT_EQ("ACES 2.0 - SDR 100 nits (Rec.709)", view);
}

TEST_F(ProjectColorManagementPageTest, EveryColorKnobRoundTripsThroughSaveAndLoad)
{
    choiceKnob("ocioConfig")->setValueFromID(kCGURI, 0);
    ASSERT_EQ(std::string(kCGURI), project()->getColorManagement()->getConfigSource());
    configFileKnob()->setValue("/no/such/dir/unused.ocio");

    const char* const colorKnobs[] = { "workingSpace", "colorSpace8Bit", "colorSpace16Bit", "colorSpaceLog", "colorSpaceFloat", "viewerDisplay" };
    std::vector<std::string> expected;
    for (std::size_t i = 0; i < sizeof(colorKnobs) / sizeof(colorKnobs[0]); ++i) {
        const std::string other = firstEntryOtherThan(colorKnobs[i], activeID(colorKnobs[i]));
        ASSERT_FALSE(other.empty()) << colorKnobs[i];
        choiceKnob(colorKnobs[i])->setValueFromID(other, 0);
        ASSERT_EQ(other, activeID(colorKnobs[i])) << colorKnobs[i];
        expected.push_back(other);
    }
    const std::string view = firstEntryOtherThan("viewerView", activeID("viewerView"));
    if (!view.empty()) {
        choiceKnob("viewerView")->setValueFromID(view, 0);
    }
    const std::string expectedView = activeID("viewerView");

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    saveResetAndLoad(tmp, "color-roundtrip.ntpz");

    EXPECT_EQ(std::string(kCGURI), activeID("ocioConfig"));
    EXPECT_EQ(std::string(kCGURI), project()->getColorManagement()->getConfigSource());
    EXPECT_EQ("/no/such/dir/unused.ocio", configFileKnob()->getValue());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_EQ(expected[i], activeID(colorKnobs[i])) << colorKnobs[i];
    }
    EXPECT_EQ(expectedView, activeID("viewerView"));
    EXPECT_EQ(expected[0], project()->getWorkingColorSpace());
}

namespace {
// A raw config that also has the colourspaces lin_a and lin_b, with \p sceneLinear as its scene_linear role.
QString
writeTwoSpaceConfig(const QTemporaryDir& dir,
                    const char* fileName,
                    const char* sceneLinear)
{
    OCIO_NAMESPACE::ConfigRcPtr config = OCIO_NAMESPACE::Config::CreateRaw()->createEditableCopy();
    const char* const names[] = { "lin_a", "lin_b" };
    for (const char* name : names) {
        OCIO_NAMESPACE::ColorSpaceRcPtr space = OCIO_NAMESPACE::ColorSpace::Create();
        space->setName(name);
        space->setIsData(false);
        config->addColorSpace(space);
    }
    config->setRole("scene_linear", sceneLinear);
    const QString file = QDir(dir.path()).filePath(QString::fromUtf8(fileName));
    std::ofstream out(file.toStdString());
    config->serialize(out);

    return file;
}
}

// A menu at the outgoing config's default follows the new config's default without a warning, even when the new
// config also has the old name; a name the user picked stays.
TEST_F(ProjectColorManagementPageTest, SwitchingConfigMovesMenusStillAtTheOldDefaultEvenWhenTheNewConfigHasThem)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString fileA = writeTwoSpaceConfig(tmp, "a.ocio", "lin_a");
    const QString fileB = writeTwoSpaceConfig(tmp, "b.ocio", "lin_b");

    configFileKnob()->setValue(fileA.toStdString());
    choiceKnob("ocioConfig")->setValueFromID(kCustomConfigID, 0);
    ASSERT_EQ(QFileInfo(fileA).canonicalFilePath().toStdString(), project()->getColorManagement()->getConfigSource());
    ASSERT_EQ("lin_a", project()->getWorkingColorSpace());
    ASSERT_EQ("lin_a", activeID("colorSpaceFloat"));
    choiceKnob("colorSpace8Bit")->setValueFromID("raw", 0);
    ASSERT_EQ("raw", activeID("colorSpace8Bit"));
    appPTR->clearErrorLog_mt_safe();

    configFileKnob()->setValue(fileB.toStdString());
    ASSERT_EQ(QFileInfo(fileB).canonicalFilePath().toStdString(), project()->getColorManagement()->getConfigSource());
    ASSERT_TRUE(hasEntry("workingSpace", "lin_a"));
    EXPECT_EQ("lin_b", project()->getWorkingColorSpace());
    EXPECT_EQ("lin_b", activeID("colorSpaceFloat"));
    EXPECT_EQ("raw", activeID("colorSpace8Bit"));
    EXPECT_TRUE(colorFallbackWarnings().empty());
}

TEST_F(ProjectColorManagementPageTest, SwitchingToCGRepopulatesKeepsSharedNamesAndFallsBackOnceForStudioOnlyNames)
{
    ProjectColorManagement studio, cg;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, studio.load(kStudioURI, std::string(), &error)) << error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, cg.load(kCGURI, std::string(), &error)) << error;

    std::string studioOnly;
    const std::vector<std::string> studioSpaces = studio.getColorSpaces();
    const std::vector<std::string> cgSpaces = cg.getColorSpaces();
    for (std::size_t i = 0; i < studioSpaces.size() && studioOnly.empty(); ++i) {
        if (!contains(cgSpaces, studioSpaces[i])) {
            studioOnly = studioSpaces[i];
        }
    }
    ASSERT_FALSE(studioOnly.empty());

    choiceKnob("colorSpace8Bit")->setValueFromID(studioOnly, 0);
    ASSERT_EQ(studioOnly, activeID("colorSpace8Bit"));
    ASSERT_TRUE(colorFallbackWarnings().empty());

    choiceKnob("ocioConfig")->setValueFromID(kCGURI, 0);

    EXPECT_EQ(std::string(kCGURI), project()->getColorManagement()->getConfigSource());
    EXPECT_FALSE(hasEntry("colorSpace8Bit", studioOnly));
    EXPECT_EQ(cgSpaces.size(), choiceKnob("workingSpace")->getEntries_mt_safe().size());
    EXPECT_EQ("ACEScg", project()->getWorkingColorSpace());
    const std::string resolved = cg.resolveRoleOrName("texture_paint");
    ASSERT_FALSE(resolved.empty());
    EXPECT_EQ(resolved, project()->getFileColorSpace(eFileColorCategory8Bit));
    EXPECT_EQ(kSRGBEncoded, project()->getFileColorSpace(eFileColorCategory16Bit));

    const std::list<QString> warnings = colorFallbackWarnings();
    ASSERT_EQ(1u, warnings.size());
    EXPECT_TRUE(warnings.front().contains(QString::fromUtf8(studioOnly.c_str()))) << warnings.front().toStdString();
    EXPECT_TRUE(warnings.front().contains(QString::fromUtf8(resolved.c_str()))) << warnings.front().toStdString();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    saveResetAndLoad(tmp, "color-switch.ntpz");

    EXPECT_EQ(std::string(kCGURI), project()->getOCIOConfigSource());
    EXPECT_EQ(resolved, project()->getFileColorSpace(eFileColorCategory8Bit));
    EXPECT_EQ("ACEScg", project()->getWorkingColorSpace());
}

TEST_F(ProjectColorManagementPageTest, CustomConfigFileListsItsColorSpaces)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString file = writeRawConfig(tmp);

    configFileKnob()->setValue(file.toStdString());
    choiceKnob("ocioConfig")->setValueFromID(kCustomConfigID, 0);

    EXPECT_TRUE(configFileKnob()->isEnabled(0));
    EXPECT_EQ(QFileInfo(file).canonicalFilePath().toStdString(), project()->getOCIOConfigSource());
    EXPECT_EQ(project()->getOCIOConfigSource(), project()->getColorManagement()->getConfigSource());
    EXPECT_TRUE(hasEntry("workingSpace", "raw"));
    EXPECT_TRUE(hasEntry("colorSpaceFloat", "raw"));
    EXPECT_EQ("raw", project()->getWorkingColorSpace());
}

TEST_F(ProjectColorManagementPageTest, ConfigFileEnabledStateIsRederivedAfterLoadWhateverWasSerialized)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString file = writeRawConfig(tmp);
    QString saved;

    configFileKnob()->setValue(file.toStdString());
    choiceKnob("ocioConfig")->setValueFromID(kCustomConfigID, 0);
    ASSERT_TRUE(configFileKnob()->isEnabled(0));
    configFileKnob()->setAllDimensionsEnabled(false);
    ASSERT_TRUE(project()->saveProject(dirPath, QString::fromUtf8("custom.ntpz"), &saved));

    choiceKnob("ocioConfig")->setValueFromID(kStudioURI, 0);
    ASSERT_FALSE(configFileKnob()->isEnabled(0));
    configFileKnob()->setAllDimensionsEnabled(true);
    ASSERT_TRUE(project()->saveProject(dirPath, QString::fromUtf8("builtin.ntpz"), &saved));

    project()->reset(false, true);
    ASSERT_TRUE(project()->loadProject(dirPath, QString::fromUtf8("builtin.ntpz")));
    EXPECT_EQ(std::string(kStudioURI), project()->getOCIOConfigSource());
    EXPECT_EQ(file.toStdString(), configFileKnob()->getValue());
    EXPECT_FALSE(configFileKnob()->isEnabled(0));
    EXPECT_TRUE(choiceKnob("ocioConfig")->isEnabled(0));

    project()->reset(false, true);
    ASSERT_TRUE(project()->loadProject(dirPath, QString::fromUtf8("custom.ntpz")));
    EXPECT_EQ(std::string(kCustomConfigID), activeID("ocioConfig"));
    EXPECT_TRUE(configFileKnob()->isEnabled(0));
    EXPECT_TRUE(hasEntry("workingSpace", "raw"));
}

TEST_F(ProjectColorManagementPageTest, NodePreviewGoesThroughTheDefaultDisplayAndView)
{
    ASSERT_EQ(std::string("ACEScg"), project()->getWorkingColorSpace());

    CreateNodeArgs args("Constant", project());
    NodePtr constant = appPTR->getTopLevelInstance()->createNode(args);
    ASSERT_TRUE(bool(constant));
    KnobColor* color = dynamic_cast<KnobColor*>(constant->getKnobByName("color").get());
    ASSERT_TRUE(color != NULL);
    color->setValues(0.18, 0.18, 0.18, 1., ViewSpec::all(), eValueChangedReasonNatronInternalEdited);

    const int size = 64;
    std::vector<unsigned int> buffer(size * size, 0);
    int width = size;
    int height = size;
    ASSERT_TRUE(constant->makePreviewImage(1, &width, &height, &buffer[0]));
    ASSERT_GT(width, 0);
    ASSERT_GT(height, 0);

    const unsigned int centre = buffer[(height / 2) * width + width / 2];
    EXPECT_NEAR(89, (int)((centre >> 16) & 0xff), 2);
    EXPECT_NEAR(89, (int)((centre >> 8) & 0xff), 2);
    EXPECT_NEAR(89, (int)(centre & 0xff), 2);
}

namespace {
const char* const kOCIOVar = "OCIO";
const char* const kPreferenceMarkerVar = "NATRON_OCIO_ENV_IS_PREFERENCE";

struct SavedEnvVar {
    bool wasSet;
    QByteArray value;
};

SavedEnvVar
saveEnvVar(const char* name)
{
    SavedEnvVar ret;

    ret.wasSet = qEnvironmentVariableIsSet(name);
    ret.value = qgetenv(name);

    return ret;
}

void
restoreEnvVar(const char* name,
              const SavedEnvVar& saved)
{
    if (saved.wasSet) {
        qputenv(name, saved.value);
    } else {
        qunsetenv(name);
    }
}

KnobChoicePtr
preferenceConfigKnob()
{
    return appPTR->getCurrentSettings()->getKnobByNameAndType<KnobChoice>("defaultOCIOConfig");
}

std::string
overrideToolTip(const char* value)
{
    return std::string("Overridden by the OCIO environment variable (") + value + ")";
}
} // namespace

class ProjectOCIOEnvOverrideTest
    : public ProjectColorManagementPageTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        _savedOCIO = saveEnvVar(kOCIOVar);
        _savedMarker = saveEnvVar(kPreferenceMarkerVar);
        ASSERT_TRUE(preferenceConfigKnob() != NULL);
        _savedPreference = preferenceConfigKnob()->getActiveEntry().id;
        setEnvironment(0, false);
        ProjectColorManagementPageTest::SetUp();
    }

    virtual void TearDown() OVERRIDE
    {
        // Setting the preference re-exports OCIO, so the environment is restored after it.
        if (preferenceConfigKnob()->getActiveEntry().id != _savedPreference) {
            preferenceConfigKnob()->setValueFromID(_savedPreference, 0);
        }
        restoreEnvVar(kOCIOVar, _savedOCIO);
        restoreEnvVar(kPreferenceMarkerVar, _savedMarker);
        Settings::recaptureOCIOEnvOverrideForTests();
        ProjectColorManagementPageTest::TearDown();
    }

    void setEnvironment(const char* ocio,
                        bool preferenceMarker)
    {
        if (ocio) {
            qputenv(kOCIOVar, QByteArray(ocio));
        } else {
            qunsetenv(kOCIOVar);
        }
        if (preferenceMarker) {
            qputenv(kPreferenceMarkerVar, QByteArray("1"));
        } else {
            qunsetenv(kPreferenceMarkerVar);
        }
        Settings::recaptureOCIOEnvOverrideForTests();
    }

    void expectConfigKnobsOverridden(const char* value)
    {
        EXPECT_FALSE(choiceKnob("ocioConfig")->isEnabled(0));
        EXPECT_FALSE(configFileKnob()->isEnabled(0));
        EXPECT_EQ(overrideToolTip(value), choiceKnob("ocioConfig")->getHintToolTip());
        EXPECT_EQ(overrideToolTip(value), configFileKnob()->getHintToolTip());
    }

private:
    SavedEnvVar _savedOCIO;
    SavedEnvVar _savedMarker;
    std::string _savedPreference;
};

TEST_F(ProjectOCIOEnvOverrideTest, WithoutOCIOANewProjectTakesThePreference)
{
    preferenceConfigKnob()->setValueFromID(kCGURI, 0);
    ASSERT_EQ(std::string(kCGURI), appPTR->getCurrentSettings()->getDefaultOCIOConfigSourceForNewProjects());
    setEnvironment(0, false);
    ASSERT_TRUE(appPTR->getCurrentSettings()->getOCIOEnvOverride().empty());

    project()->reset(false, true);

    EXPECT_EQ(std::string(kCGURI), activeID("ocioConfig"));
    EXPECT_EQ(std::string(kCGURI), project()->getOCIOConfigSource());
    EXPECT_EQ(std::string(kCGURI), project()->getColorManagement()->getConfigSource());
    EXPECT_TRUE(choiceKnob("ocioConfig")->isEnabled(0));
    EXPECT_FALSE(configFileKnob()->isEnabled(0));
    EXPECT_NE(overrideToolTip(kCGURI), choiceKnob("ocioConfig")->getHintToolTip());
}

TEST_F(ProjectOCIOEnvOverrideTest, OCIOForcesTheConfigOfANewProjectAndDisablesItsConfigKnobs)
{
    setEnvironment(kCGURI, false);
    ASSERT_EQ(std::string(kCGURI), appPTR->getCurrentSettings()->getOCIOEnvOverride());

    project()->reset(false, true);

    EXPECT_EQ(std::string(kStudioURI), activeID("ocioConfig"));
    EXPECT_EQ(std::string(kCGURI), project()->getOCIOConfigSource());
    EXPECT_EQ(std::string(kCGURI), project()->getColorManagement()->getConfigSource());
    expectConfigKnobsOverridden(kCGURI);
}

TEST_F(ProjectOCIOEnvOverrideTest, OCIOExportedFromThePreferenceIsNoOverride)
{
    setEnvironment(kCGURI, true);

    EXPECT_TRUE(appPTR->getCurrentSettings()->getOCIOEnvOverride().empty());

    project()->reset(false, true);

    EXPECT_EQ(std::string(kStudioURI), project()->getOCIOConfigSource());
    EXPECT_TRUE(choiceKnob("ocioConfig")->isEnabled(0));
}

TEST_F(ProjectOCIOEnvOverrideTest, ASavedConfigIsIgnoredUnderOCIOAndComesBackWithoutIt)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    QString saved;

    choiceKnob("ocioConfig")->setValueFromID(kCGURI, 0);
    ASSERT_EQ(std::string(kCGURI), project()->getColorManagement()->getConfigSource());
    ASSERT_TRUE(project()->saveProject(dirPath, QString::fromUtf8("cg.ntpz"), &saved));

    setEnvironment(kStudioURI, false);
    project()->reset(false, true);
    ASSERT_TRUE(project()->loadProject(dirPath, QString::fromUtf8("cg.ntpz")));

    EXPECT_EQ(std::string(kStudioURI), project()->getOCIOConfigSource());
    EXPECT_EQ(std::string(kStudioURI), project()->getColorManagement()->getConfigSource());
    EXPECT_EQ(std::string(kCGURI), activeID("ocioConfig"));
    expectConfigKnobsOverridden(kStudioURI);
    ASSERT_TRUE(project()->saveProject(dirPath, QString::fromUtf8("cg-under-override.ntpz"), &saved));

    setEnvironment(0, false);
    project()->reset(false, true);
    ASSERT_TRUE(project()->loadProject(dirPath, QString::fromUtf8("cg-under-override.ntpz")));

    EXPECT_EQ(std::string(kCGURI), activeID("ocioConfig"));
    EXPECT_EQ(std::string(kCGURI), project()->getOCIOConfigSource());
    EXPECT_EQ(std::string(kCGURI), project()->getColorManagement()->getConfigSource());
    EXPECT_TRUE(choiceKnob("ocioConfig")->isEnabled(0));
    EXPECT_FALSE(configFileKnob()->isEnabled(0));
    EXPECT_NE(overrideToolTip(kStudioURI), choiceKnob("ocioConfig")->getHintToolTip());
}

TEST_F(ProjectOCIOEnvOverrideTest, AProjectSavedOnTheStudioDefaultLoadsAsStudioWhateverThePreference)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    QString saved;

    ASSERT_EQ(std::string(kStudioURI), activeID("ocioConfig"));
    ASSERT_TRUE(project()->saveProject(dirPath, QString::fromUtf8("studio.ntpz"), &saved));

    preferenceConfigKnob()->setValueFromID(kCGURI, 0);
    setEnvironment(0, false);
    project()->reset(false, true);
    ASSERT_EQ(std::string(kCGURI), activeID("ocioConfig"));
    ASSERT_TRUE(project()->loadProject(dirPath, QString::fromUtf8("studio.ntpz")));

    EXPECT_EQ(std::string(kStudioURI), activeID("ocioConfig"));
    EXPECT_EQ(std::string(kStudioURI), project()->getColorManagement()->getConfigSource());
}

namespace {
bool
ocioPathVariable(std::string* value)
{
    std::map<std::string, std::string> env;

    project()->getEnvironmentVariables(env);
    const std::map<std::string, std::string>::const_iterator it = env.find("OCIO");
    if (it == env.end()) {
        return false;
    }
    *value = it->second;

    return true;
}
} // namespace

TEST_F(ProjectOCIOEnvOverrideTest, OCIOPathVariableFollowsTheCustomConfigDirectoryAndIsRemovedForBuiltins)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(QDir(tmp.path()).mkpath(QString::fromUtf8("cfg")));
    const QString file = QDir(tmp.path()).filePath(QString::fromUtf8("cfg/config.ocio"));
    {
        std::ofstream out(file.toStdString());
        OCIO_NAMESPACE::Config::CreateRaw()->serialize(out);
    }
    const std::string cfgDir = QFileInfo(file).absolutePath().toStdString();
    std::string value;

    EXPECT_FALSE(ocioPathVariable(&value));

    configFileKnob()->setValue(file.toStdString());
    choiceKnob("ocioConfig")->setValueFromID(kCustomConfigID, 0);
    ASSERT_TRUE(ocioPathVariable(&value));
    EXPECT_EQ(cfgDir, value);

    choiceKnob("ocioConfig")->setValueFromID(kStudioURI, 0);
    EXPECT_FALSE(ocioPathVariable(&value));

    choiceKnob("ocioConfig")->setValueFromID(kCGURI, 0);
    EXPECT_FALSE(ocioPathVariable(&value));
}

TEST_F(ProjectOCIOEnvOverrideTest, OCIOPathVariableUsesTheOverrideDirectoryAndIsRestoredOnLoad)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString file = writeRawConfig(tmp);
    const std::string cfgDir = QFileInfo(file).absolutePath().toStdString();
    QString saved;
    std::string value;

    setEnvironment(file.toStdString().c_str(), false);
    project()->reset(false, true);
    ASSERT_TRUE(ocioPathVariable(&value));
    EXPECT_EQ(cfgDir, value);
    ASSERT_TRUE(project()->saveProject(dirPath, QString::fromUtf8("override.ntpz"), &saved));

    setEnvironment(0, false);
    project()->reset(false, true);
    EXPECT_FALSE(ocioPathVariable(&value));
    ASSERT_TRUE(project()->loadProject(dirPath, QString::fromUtf8("override.ntpz")));
    EXPECT_EQ(std::string(kStudioURI), project()->getOCIOConfigSource());
    EXPECT_FALSE(ocioPathVariable(&value));
}
