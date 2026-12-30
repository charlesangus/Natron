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

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QByteArray>
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QString>
#include <QTemporaryDir>
#include <QTimer>

#include "BaseTest.h"
#include "ImageFileTestUtils.h"
#include "Native/RawFixtures.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Icc/IccProfile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/IO/IoColorSpace.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/Nodes/Transform/StillsCrop.h"
#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoExport.h"
#include "Engine/Photo/PhotoTakes.h"
#include "Engine/Photo/PhotoTemplates.h"
#include "Engine/ProcessHandler.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_USING

namespace {
class PhotoExportFixture : public BaseTest {
protected:
    std::string folder;
    std::shared_ptr<PhotoCatalog> catalog;

    void makeCatalog(const QTemporaryDir& dir)
    {
        folder = std::filesystem::canonical(dir.path().toStdString()).string();
        catalog.reset(new PhotoCatalog);
        ASSERT_EQ(std::string(), catalog->create(folder + "/lib" + PhotoCatalog::extension()));
    }

    // A 64x32 image in the catalog.
    void addImage(const std::string& filename, std::int64_t* imageId)
    {
        QImage image(64, 32, QImage::Format_RGB32);
        image.fill(QColor(90, 140, 200));
        ASSERT_TRUE(image.save(QString::fromStdString(folder + "/" + filename)));
        {
            PhotoCatalog::ImageWriter writer(*catalog);
            ASSERT_EQ(std::string(), writer.error());
            PhotoCatalog::ImageRecord record;
            record.folder = folder;
            record.filename = filename;
            bool inserted = false;
            ASSERT_EQ(std::string(), writer.begin());
            ASSERT_EQ(std::string(), writer.insert(record, &inserted));
            ASSERT_EQ(std::string(), writer.commit());
        }
        ASSERT_EQ(std::string(), catalog->imageIdForPath(folder + "/" + filename, imageId));
        ASSERT_TRUE(*imageId != 0);
    }

    // A copy of the Bayer raw fixture in the catalog.
    void addRawImage(const std::string& filename, std::int64_t* imageId)
    {
        std::error_code ec;
        ASSERT_TRUE(std::filesystem::copy_file(bayerFixture().path(), folder + "/" + filename, ec)) << ec.message();
        {
            PhotoCatalog::ImageWriter writer(*catalog);
            ASSERT_EQ(std::string(), writer.error());
            PhotoCatalog::ImageRecord record;
            record.folder = folder;
            record.filename = filename;
            bool inserted = false;
            ASSERT_EQ(std::string(), writer.begin());
            ASSERT_EQ(std::string(), writer.insert(record, &inserted));
            ASSERT_EQ(std::string(), writer.commit());
        }
        ASSERT_EQ(std::string(), catalog->imageIdForPath(folder + "/" + filename, imageId));
        ASSERT_TRUE(*imageId != 0);
    }

    static std::vector<std::string> bakeFilesUnder(const std::string& root)
    {
        std::vector<std::string> found;
        const std::string suffix = kPhotoBakeSuffix;
        std::error_code ec;
        for (std::filesystem::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().string();
            if (name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
                found.push_back(it->path().string());
            }
        }

        return found;
    }

    static KnobChoice* choice(const NodePtr& node, const char* name)
    {
        return dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());
    }

    // The main take: the default graph, its RenderOutput marked web (jpg, long edge 32) and a
    // second one marked print (16 bit tif, full size).
    void addWebPrintTake(std::int64_t imageId, const std::string& filename)
    {
        const std::string image = folder + "/" + filename;
        TakeName created;
        ASSERT_EQ(std::string(), createTake(image, "", "", &created));
        ASSERT_EQ(std::string(), catalog->setTakeLatestVersion(imageId, "", created.version));

        AppInstancePtr opened;
        ASSERT_EQ(std::string(), openTake(getApp(), created, &opened));
        ASSERT_TRUE(opened != nullptr);
        const ProjectPtr project = opened->getProject();
        NodesList nodes;
        project->getNodes_recursive(nodes, true);
        NodePtr web;
        for (const NodePtr& node : nodes) {
            if (node->getPluginID() == PLUGINID_NATRON_RENDEROUTPUT) {
                web = node;
            }
        }
        ASSERT_TRUE(web != nullptr);
        const NodePtr source = web->getInput(0);
        ASSERT_TRUE(source != nullptr);

        CreateNodeArgs args(PLUGINID_NATRON_RENDEROUTPUT, project);
        const NodePtr print = opened->createNode(args);
        ASSERT_TRUE(print != nullptr);
        ASSERT_TRUE(NodeCollection::connectNodes(0, source, print));

        dynamic_cast<KnobString*>(web->getKnobByName(kRenderOutputParamPurpose).get())->setValue("web");
        dynamic_cast<KnobBool*>(web->getKnobByName(kRenderOutputParamUseOutputSettings).get())->setValue(true);
        choice(web, kRenderOutputParamFileType)->setValueFromID("jpg", 0);
        choice(web, kRenderOutputParamResize)->setValueFromID(kRenderOutputResizeLongEdge, 0);
        dynamic_cast<KnobInt*>(web->getKnobByName(kRenderOutputParamResizeValue).get())->setValue(32);

        dynamic_cast<KnobString*>(print->getKnobByName(kRenderOutputParamPurpose).get())->setValue("print");
        dynamic_cast<KnobBool*>(print->getKnobByName(kRenderOutputParamUseOutputSettings).get())->setValue(true);
        choice(print, kRenderOutputParamFileType)->setValueFromID("tif", 0);
        choice(print, kRenderOutputParamBitDepth)->setValueFromID("16i", 0);

        ASSERT_EQ(std::string(), saveTake(opened));
    }

    static PhotoExportPreset allPurposes(const std::string& folderTemplate, PhotoExportPreset::ConflictPolicy conflict)
    {
        PhotoExportPreset preset;
        preset.name = "test";
        preset.folderTemplate = folderTemplate;
        preset.conflict = conflict;

        return preset;
    }

    static PhotoExportPreset exportSubfolders()
    {
        PhotoExportPreset preset = allPurposes(std::string(), PhotoExportPreset::eConflictUniqueName);
        preset.fileNameTemplate = "export/{purpose}/";

        return preset;
    }

    // usePreference keeps the template the job took from Photo Default Template when it was made.
    static void runJob(PhotoExportJob& job, bool usePreference = false)
    {
        QEventLoop loop;
        QTimer giveUp;
        giveUp.setSingleShot(true);
        QObject::connect(&job, &PhotoExportJob::finished, &loop, &QEventLoop::quit);
        QObject::connect(&giveUp, &QTimer::timeout, &loop, &QEventLoop::quit);
        if (!usePreference) {
            job.setDefaultTemplate(std::string());
        }
        job.start();
        giveUp.start(120000);
        if (!job.isFinished()) {
            loop.exec();
        }
    }

    static PhotoExportItem templateItem(const std::string& imagePath)
    {
        PhotoExportItem item;
        item.imagePath = imagePath;
        item.label = QFileInfo(QString::fromStdString(imagePath)).fileName().toStdString();

        return item;
    }

    static std::string describe(const PhotoExportJob& job)
    {
        std::string out;
        for (int i = 0; i < job.itemCount(); ++i) {
            out += "[" + job.item(i).label + " state " + std::to_string(job.item(i).state) + " " + job.item(i).message + "] ";
        }

        return out;
    }

    static void expectImage(const std::string& path, const char* format, int width, int height, int bits)
    {
        ImageFileInfo info;
        std::string error;
        ASSERT_TRUE(readImageFileInfo(path, &info, &error)) << path << ": " << error;
        EXPECT_EQ(std::string(format), info.format) << path;
        EXPECT_EQ(width, info.width) << path;
        EXPECT_EQ(height, info.height) << path;
        if (bits > 0) {
            EXPECT_EQ(bits, info.bitsPerSample) << path;
        }
    }

    static bool exists(const std::string& path)
    {
        return QFileInfo::exists(QString::fromStdString(path));
    }
};
} // namespace

TEST(PhotoExportPresets, BuiltInsAndJsonRoundTrip)
{
    const std::vector<PhotoExportPreset> builtIns = builtInExportPresets();
    ASSERT_EQ((std::size_t)2, builtIns.size());
    EXPECT_EQ(std::string("Web JPEG 2048"), builtIns[0].name);
    EXPECT_EQ(std::string("jpg"), builtIns[0].fileType);
    EXPECT_EQ(std::string(kRenderOutputResizeLongEdge), builtIns[0].resize);
    EXPECT_EQ(2048, builtIns[0].resizeValue);
    EXPECT_EQ(std::string("Full TIFF 16-bit"), builtIns[1].name);
    EXPECT_EQ(std::string("16i"), builtIns[1].bitDepth);

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = dir.path().toStdString() + "/config/PhotoExportPresets.json";

    std::vector<PhotoExportPreset> loaded;
    ASSERT_EQ(std::string(), loadExportPresets(file, &loaded));
    EXPECT_EQ(builtIns.size(), loaded.size());

    PhotoExportPreset own;
    own.name = "Print proofs";
    own.purposes.push_back("print");
    own.fileType = "png";
    own.resize = kRenderOutputResizePercent;
    own.resizeValue = 50;
    own.colourspace = "sRGB";
    own.bitDepth = "16i";
    own.quality = 75;
    own.folderTemplate = "/tmp/proofs";
    own.fileNameTemplate = "{date}/{stem}_proof";
    own.conflict = PhotoExportPreset::eConflictSkip;
    own.matchViewer = false;
    EXPECT_TRUE(builtIns[0].matchViewer) << "exports match the viewer by default";
    PhotoExportPreset web = builtIns[0];
    web.builtIn = false;
    web.quality = 70;

    std::vector<PhotoExportPreset> saved = builtIns;
    saved.push_back(own);
    saved.push_back(web);
    ASSERT_EQ(std::string(), saveExportPresets(file, saved));
    ASSERT_EQ(std::string(), loadExportPresets(file, &loaded));
    ASSERT_EQ((std::size_t)3, loaded.size());
    EXPECT_TRUE(loaded[0] == web) << "a stored preset named like a built-in replaces it";
    EXPECT_FALSE(loaded[0].builtIn);
    EXPECT_TRUE(loaded[1] == builtIns[1]);
    EXPECT_TRUE(loaded[2] == own);

    std::vector<PhotoExportPreset> parsed;
    EXPECT_NE(std::string(), exportPresetsFromJson("not json", &parsed));
    std::vector<std::string> problems;
    EXPECT_EQ(std::string(), exportPresetsFromJson("{\"presets\": [{\"fileType\": \"jpg\"}]}", &parsed, &problems));
    EXPECT_TRUE(parsed.empty());
    EXPECT_EQ((std::size_t)1, problems.size());
}

namespace {
std::string
readText(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    return text;
}

void
writeText(const std::string& path, const std::string& text)
{
    std::ofstream out(path, std::ios::binary);
    out << text;
}
} // namespace

TEST(PhotoExportPresets, BadEntriesAreSkippedAndReported)
{
    const std::string json = "{\"version\": 1, \"presets\": ["
                             "{\"name\": \"Good\", \"fileType\": \"png\", \"purposes\": [\"web\", 7, \"print\"]},"
                             "42,"
                             "{\"fileType\": \"jpg\"},"
                             "{\"name\": \"Odd\", \"conflict\": \"explode\"},"
                             "{\"name\": \"Also good\", \"conflict\": \"skip\"}]}";
    std::vector<PhotoExportPreset> parsed;
    std::vector<std::string> problems;
    ASSERT_EQ(std::string(), exportPresetsFromJson(json, &parsed, &problems));
    ASSERT_EQ((std::size_t)2, parsed.size());
    EXPECT_EQ(std::string("Good"), parsed[0].name);
    ASSERT_EQ((std::size_t)2, parsed[0].purposes.size()) << "a purpose that is not text is dropped, not made empty";
    EXPECT_EQ(std::string("web"), parsed[0].purposes[0]);
    EXPECT_EQ(std::string("print"), parsed[0].purposes[1]);
    EXPECT_EQ(std::string("Also good"), parsed[1].name);
    EXPECT_EQ(PhotoExportPreset::eConflictSkip, parsed[1].conflict);
    EXPECT_EQ((std::size_t)4, problems.size()) << "the purpose, the number, the nameless entry and the unknown policy";

    problems.clear();
    ASSERT_EQ(std::string(), exportPresetsFromJson("{\"version\": 99, \"presets\": [{\"name\": \"Later\"}]}", &parsed, &problems));
    EXPECT_EQ((std::size_t)1, parsed.size()) << "a newer format is still read";
    EXPECT_EQ((std::size_t)1, problems.size()) << "a newer format is reported";

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = dir.path().toStdString() + "/PhotoExportPresets.json";
    writeText(file, json);
    std::vector<PhotoExportPreset> loaded;
    const std::string message = loadExportPresets(file, &loaded);
    EXPECT_NE(std::string(), message) << "the entries left out are reported";
    const std::size_t builtIns = builtInExportPresets().size();
    ASSERT_EQ(builtIns + 2, loaded.size()) << "the valid entries still load";
    EXPECT_EQ(std::string("Good"), loaded[builtIns].name);
}

TEST(PhotoExportPresets, SavingOverAnUnreadableFileKeepsIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = dir.path().toStdString() + "/PhotoExportPresets.json";
    const std::string partial = "{\"presets\": [{\"name\": \"Kept\"}, {\"name\": \"Odd\", \"conflict\": \"explode\"}]}";
    writeText(file, partial);

    std::vector<PhotoExportPreset> presets;
    loadExportPresets(file, &presets);
    PhotoExportPreset added;
    added.name = "Added";
    presets.push_back(added);
    std::string backup;
    ASSERT_EQ(std::string(), saveExportPresets(file, presets, &backup));
    EXPECT_EQ(file + ".bak", backup);
    EXPECT_EQ(partial, readText(backup)) << "the original file is kept as it was";

    std::vector<PhotoExportPreset> parsed;
    std::vector<std::string> problems;
    ASSERT_EQ(std::string(), exportPresetsFromJson(readText(file), &parsed, &problems));
    EXPECT_TRUE(problems.empty());
    ASSERT_EQ((std::size_t)2, parsed.size());
    EXPECT_EQ(std::string("Kept"), parsed[0].name);
    EXPECT_EQ(std::string("Added"), parsed[1].name);

    backup = "unset";
    ASSERT_EQ(std::string(), saveExportPresets(file, presets, &backup));
    EXPECT_EQ(std::string(), backup) << "a file that parses fully is replaced without a copy";

    writeText(file, "not json");
    ASSERT_EQ(std::string(), saveExportPresets(file, presets, &backup));
    EXPECT_EQ(file + ".bak2", backup) << "an earlier copy holding other data is never overwritten";
    EXPECT_EQ(partial, readText(file + ".bak"));
    EXPECT_EQ(std::string("not json"), readText(file + ".bak2"));

    writeText(file, "not json");
    ASSERT_EQ(std::string(), saveExportPresets(file, presets, &backup));
    EXPECT_EQ(file + ".bak2", backup) << "a copy already holding the same data is reused";
    EXPECT_FALSE(QFileInfo::exists(QString::fromStdString(file + ".bak3")));
}

TEST(PhotoExportPresets, SubfolderTokensStayInsideTheirFolder)
{
    EXPECT_EQ(std::string("/srv/_/x"), expandExportFolder("/srv", "{purpose}/x/{stem}", "/photos/IMG_1.jpg", "..", ""));
    EXPECT_EQ(std::string("/srv/_/x"), expandExportFolder("/srv", "{take}/x/{stem}", "/photos/IMG_1.jpg", "web", "."));
    EXPECT_EQ(std::string("/srv/.._.._etc"), expandExportFolder("/srv", "{purpose}/{stem}", "/photos/IMG_1.jpg", "../../etc", ""));
    EXPECT_EQ(std::string("/srv/a_b"), expandExportFolder("/srv", "{take}/{stem}", "/photos/IMG_1.jpg", "", "a\\b"));
    EXPECT_EQ(std::string("/srv/{take}/bw"), expandExportFolder("/srv", "{purpose}/{take}/{stem}", "/photos/IMG_1.jpg", "{take}", "bw"))
        << "a substituted value is not expanded again";
    EXPECT_EQ(std::string("/srv/{stem}"), expandExportFolder("/srv", "{purpose}/{stem}", "/photos/IMG_1.jpg", "{stem}", ""));
}

TEST(PhotoExportTemporaries, OnlyTheProcessFilesAreRemoved)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string base = dir.path().toStdString();
    const std::string target = base + "/A_web.jpg";
    const std::vector<std::string> ours = { base + "/.A_web.tmp-4242-0.jpg", base + "/.A_web.tmp-4242-17.jpg" };
    const std::vector<std::string> theirs = { base + "/.A_web.tmp-4243-0.jpg", base + "/.A_web.tmp-4242-x.jpg", base + "/.A_web.tmp-4242-0.png",
                                              base + "/.B_web.tmp-4242-0.jpg", base + "/A_web.jpg" };
    for (const std::string& f : ours) {
        writeText(f, "partial");
    }
    for (const std::string& f : theirs) {
        writeText(f, "keep");
    }

    EXPECT_TRUE(removeRenderTemporaries(target, 0).empty());
    EXPECT_TRUE(QFileInfo::exists(QString::fromStdString(ours[0]))) << "no process id removes nothing";

    EXPECT_TRUE(removeRenderTemporaries(target, 4242).empty());
    for (const std::string& f : ours) {
        EXPECT_FALSE(QFileInfo::exists(QString::fromStdString(f))) << f;
    }
    for (const std::string& f : theirs) {
        EXPECT_TRUE(QFileInfo::exists(QString::fromStdString(f))) << f;
    }
    EXPECT_TRUE(removeRenderTemporaries(base + "/missing/A_web.jpg", 4242).empty());
}

TEST(PhotoExportPresets, FileNameSubfolders)
{
    EXPECT_EQ(std::string("/photos/day1/export/web"), expandExportFolder("", "export/{purpose}/{stem}", "/photos/day1/IMG_1.jpg", "web", ""));
    EXPECT_EQ(std::string("/photos/day1/export"), expandExportFolder("", "export/{purpose}/{stem}", "/photos/day1/IMG_1.jpg", "", ""));
    EXPECT_EQ(std::string("/photos/day1/out/IMG_1/bw"), expandExportFolder("out", "{stem}/{take}/{stem}", "/photos/day1/IMG_1.jpg", "web", "bw"));
    EXPECT_EQ(std::string("/srv/20261205/a_b"), expandExportFolder("/srv", "{date}/{purpose}/{stem}", "/photos/IMG_1.jpg", "a/b", "", "20261205"));
    EXPECT_EQ(std::string("/photos/day1"), expandExportFolder("", "{stem}_x", "/photos/day1/IMG_1.jpg", "web", ""));
    std::string none;
    EXPECT_EQ(std::string("{stem}_x"), splitExportFileName("{stem}_x", &none));
    EXPECT_TRUE(none.empty());

    std::string subfolders;
    EXPECT_EQ(std::string("{stem}"), splitExportFileName("export/{purpose}/{stem}", &subfolders));
    EXPECT_EQ(std::string("export/{purpose}"), subfolders);
}

TEST(PhotoExportPresets, FolderTakesNoTokens)
{
    EXPECT_FALSE(exportFolderError("{imageFolder}/export").empty());
    EXPECT_FALSE(exportFolderError("/srv/{date}").empty());
    EXPECT_TRUE(exportFolderError("/srv/proofs").empty());
    EXPECT_TRUE(exportFolderError("").empty());
}

TEST(PhotoExportPresets, BuiltInsPutSubfoldersInTheFileName)
{
    for (const PhotoExportPreset& preset : builtInExportPresets()) {
        EXPECT_TRUE(preset.folderTemplate.empty()) << preset.name;
        EXPECT_EQ(std::string("export/{purpose}/{stem}"), preset.fileNameTemplate) << preset.name;
        EXPECT_TRUE(exportFolderError(preset.folderTemplate).empty()) << preset.name;
    }
}

TEST_F(PhotoExportFixture, AllPurposesWritesEveryOutputOfEachImage)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    makeCatalog(dir);
    std::int64_t a = 0, b = 0, c = 0, gone = 0;
    addImage("A.png", &a);
    addImage("B.png", &b);
    addImage("C.png", &c);
    addImage("Gone.png", &gone);
    addWebPrintTake(a, "A.png");
    addWebPrintTake(b, "B.png");
    ASSERT_TRUE(QFile::remove(QString::fromStdString(folder + "/Gone.png")));

    std::vector<PhotoExportItem> items;
    std::vector<std::string> skipped;
    std::vector<std::int64_t> imageIds;
    imageIds.push_back(a);
    imageIds.push_back(b);
    imageIds.push_back(c);
    imageIds.push_back(gone);
    ASSERT_EQ(std::string(), resolveExportItems(*catalog, imageIds, std::vector<std::int64_t>(), &items, &skipped));
    ASSERT_EQ((std::size_t)3, items.size());
    ASSERT_EQ((std::size_t)1, skipped.size());
    EXPECT_NE(std::string::npos, skipped[0].find("Gone.png"));
    EXPECT_FALSE(items[0].takeFile.empty());
    EXPECT_FALSE(items[1].takeFile.empty());
    EXPECT_TRUE(items[2].takeFile.empty());

    std::vector<PhotoExportItemOutputs> outputs;
    for (const PhotoExportItem& item : items) {
        outputs.push_back(describeExportItem(item, std::string()));
    }
    const std::atomic<bool> keepGoing(false);
    const PhotoExportPlan counted = planExport(items, outputs, exportSubfolders(),
                                               std::string(), keepGoing);
    EXPECT_FALSE(counted.cancelled);
    EXPECT_TRUE(counted.problems.empty());
    std::vector<std::string> countedFiles = counted.files;
    EXPECT_FALSE(exists(folder + "/export")) << "planning writes nothing";
    const std::atomic<bool> stop(true);
    EXPECT_TRUE(planExport(items, outputs, exportSubfolders(), std::string(), stop)
                    .cancelled);

    PhotoExportJob job(items, exportSubfolders());
    job.setMaxParallel(2);
    runJob(job);
    ASSERT_TRUE(job.isFinished()) << describe(job);
    EXPECT_TRUE(job.errors().empty()) << describe(job);
    EXPECT_EQ(3, job.itemsDone());
    for (int i = 0; i < job.itemCount(); ++i) {
        EXPECT_EQ(PhotoExportJob::eItemDone, job.item(i).state) << describe(job);
    }

    std::vector<std::string> expected;
    expected.push_back(folder + "/export/web/A_web.jpg");
    expected.push_back(folder + "/export/print/A_print.tif");
    expected.push_back(folder + "/export/web/B_web.jpg");
    expected.push_back(folder + "/export/print/B_print.tif");
    expected.push_back(folder + "/export/C.jpg");
    std::vector<std::string> written = job.files();
    std::sort(expected.begin(), expected.end());
    std::sort(written.begin(), written.end());
    std::sort(countedFiles.begin(), countedFiles.end());
    EXPECT_EQ(expected, written);
    EXPECT_EQ(expected, countedFiles) << "the plan names the files the job writes";

    expectImage(folder + "/export/web/A_web.jpg", "jpeg", 32, 16, 8);
    expectImage(folder + "/export/web/B_web.jpg", "jpeg", 32, 16, 8);
    expectImage(folder + "/export/print/A_print.tif", "tiff", 64, 32, 16);
    expectImage(folder + "/export/print/B_print.tif", "tiff", 64, 32, 16);
    expectImage(folder + "/export/C.jpg", "jpeg", 64, 32, 0);
}

TEST_F(PhotoExportFixture, ExportOfACroppedTakeHasTheCroppedSize)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    makeCatalog(dir);
    std::int64_t id = 0;
    addImage("Cropped.png", &id);
    TakeName created;
    ASSERT_EQ(std::string(), createTake(folder + "/Cropped.png", "", "", &created));
    ASSERT_EQ(std::string(), catalog->setTakeLatestVersion(id, "", created.version));

    AppInstancePtr opened;
    ASSERT_EQ(std::string(), openTake(getApp(), created, &opened));
    ASSERT_TRUE(opened != nullptr);
    NodesList nodes;
    opened->getProject()->getNodes_recursive(nodes, true);
    NodePtr crop;
    for (const NodePtr& node : nodes) {
        if (node->getPluginID() == PLUGINID_NATRON_STILLSCROP) {
            crop = node;
        }
    }
    ASSERT_TRUE(crop != nullptr);
    KnobChoice* aspect = dynamic_cast<KnobChoice*>(crop->getKnobByName(kStillsCropParamAspect).get());
    ASSERT_TRUE(aspect != nullptr);
    aspect->setValueFromID("free", 0);
    KnobDouble* marginLeft = dynamic_cast<KnobDouble*>(crop->getKnobByName(kStillsCropParamMarginLeft).get());
    ASSERT_TRUE(marginLeft != nullptr);
    marginLeft->setValue(25.);
    ASSERT_EQ(std::string(), saveTake(opened));

    std::vector<PhotoExportItem> items;
    std::vector<std::string> skipped;
    std::vector<std::int64_t> imageIds(1, id);
    ASSERT_EQ(std::string(), resolveExportItems(*catalog, imageIds, std::vector<std::int64_t>(), &items, &skipped));
    ASSERT_EQ((std::size_t)1, items.size());
    EXPECT_FALSE(items[0].takeFile.empty());

    PhotoExportPreset preset = allPurposes(folder + "/out", PhotoExportPreset::eConflictUniqueName);
    preset.fileType = "tif";
    PhotoExportJob job(items, preset);
    runJob(job);
    ASSERT_TRUE(job.isFinished()) << describe(job);
    EXPECT_TRUE(job.errors().empty()) << describe(job);
    ASSERT_EQ((std::size_t)1, job.files().size()) << describe(job);
    expectImage(job.files().front(), "tiff", 48, 32, 0);
}

TEST_F(PhotoExportFixture, PresetSettingsAndPurposesApply)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    makeCatalog(dir);
    std::int64_t a = 0, c = 0;
    addImage("A.png", &a);
    addImage("C.png", &c);
    addWebPrintTake(a, "A.png");

    std::vector<PhotoExportItem> items;
    std::vector<std::string> skipped;
    std::vector<std::int64_t> imageIds;
    imageIds.push_back(a);
    imageIds.push_back(c);
    ASSERT_EQ(std::string(), resolveExportItems(*catalog, imageIds, std::vector<std::int64_t>(), &items, &skipped));
    ASSERT_EQ((std::size_t)2, items.size());

    // The preset's purposes pick print only; its resize and file type win over the node's, and a
    // take-less image falls back to its untagged output.
    PhotoExportPreset preset = allPurposes(folder + "/out", PhotoExportPreset::eConflictUniqueName);
    preset.purposes.push_back("print");
    preset.fileType = "png";
    preset.resize = kRenderOutputResizeLongEdge;
    preset.resizeValue = 128;
    preset.fileNameTemplate = "{stem}_{purpose}_x";
    PhotoExportJob job(items, preset);
    runJob(job);
    ASSERT_TRUE(job.isFinished()) << describe(job);
    EXPECT_TRUE(job.errors().empty()) << describe(job);
    EXPECT_FALSE(exists(folder + "/out/A_web_x.png"));
    expectImage(folder + "/out/A_print_x.png", "png", 128, 64, 0);
    expectImage(folder + "/out/C_x.png", "png", 128, 64, 0);

    // A take with none of the chosen purposes is skipped and reported.
    PhotoExportPreset other = preset;
    other.purposes.assign(1, "archive");
    std::vector<PhotoExportItem> takeOnly(1, items[0]);
    PhotoExportJob none(takeOnly, other);
    runJob(none);
    ASSERT_TRUE(none.isFinished());
    EXPECT_EQ(PhotoExportJob::eItemSkipped, none.item(0).state) << describe(none);
    ASSERT_EQ((std::size_t)1, none.errors().size());
    EXPECT_NE(std::string::npos, none.errors()[0].find("archive"));
}

TEST_F(PhotoExportFixture, FileNameSubfoldersAreCreatedAndTokenFoldersRefused)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    makeCatalog(dir);
    std::int64_t a = 0;
    addImage("A.png", &a);
    addWebPrintTake(a, "A.png");

    std::vector<PhotoExportItem> items;
    std::vector<std::string> skipped;
    std::vector<std::int64_t> imageIds(1, a);
    ASSERT_EQ(std::string(), resolveExportItems(*catalog, imageIds, std::vector<std::int64_t>(), &items, &skipped));
    ASSERT_EQ((std::size_t)1, items.size());

    PhotoExportPreset preset = allPurposes(folder + "/out", PhotoExportPreset::eConflictUniqueName);
    preset.fileType = "png";
    preset.fileNameTemplate = "sub/{purpose}/{stem}_x";
    PhotoExportJob job(items, preset);
    runJob(job);
    ASSERT_TRUE(job.isFinished()) << describe(job);
    EXPECT_TRUE(job.errors().empty()) << describe(job);
    EXPECT_TRUE(exists(folder + "/out/sub/web/A_x.png"));
    EXPECT_TRUE(exists(folder + "/out/sub/print/A_x.png"));

    PhotoExportPreset tokenFolder = preset;
    tokenFolder.folderTemplate = folder + "/{purpose}";
    PhotoExportJob refused(items, tokenFolder);
    runJob(refused);
    ASSERT_TRUE(refused.isFinished());
    EXPECT_EQ(PhotoExportJob::eItemFailed, refused.item(0).state) << describe(refused);
    EXPECT_FALSE(exists(folder + "/{purpose}"));
}

TEST_F(PhotoExportFixture, ConflictPoliciesBehave)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    makeCatalog(dir);
    std::int64_t c = 0;
    addImage("C.png", &c);
    const std::string out = folder + "/out";
    const std::string first = out + "/C.jpg";
    const std::vector<PhotoExportItem> items(1, templateItem(folder + "/C.png"));

    {
        PhotoExportJob job(items, allPurposes(out, PhotoExportPreset::eConflictUniqueName));
        runJob(job);
        ASSERT_TRUE(job.isFinished());
        ASSERT_EQ(std::vector<std::string>(1, first), job.files()) << describe(job);
    }
    // Back-dated, so that a rewrite shows in the modification time.
    const QDateTime past = QDateTime::currentDateTime().addSecs(-3600);
    {
        QFile f(QString::fromStdString(first));
        ASSERT_TRUE(f.open(QIODevice::ReadWrite));
        ASSERT_TRUE(f.setFileTime(past, QFileDevice::FileModificationTime));
    }
    {
        PhotoExportJob job(items, allPurposes(out, PhotoExportPreset::eConflictSkip));
        runJob(job);
        ASSERT_TRUE(job.isFinished());
        EXPECT_TRUE(job.files().empty());
        EXPECT_EQ(std::vector<std::string>(1, first), job.item(0).kept);
        EXPECT_EQ(PhotoExportJob::eItemDone, job.item(0).state);
        EXPECT_TRUE(job.errors().empty());
        EXPECT_EQ(past.toSecsSinceEpoch(), QFileInfo(QString::fromStdString(first)).lastModified().toSecsSinceEpoch());
        EXPECT_FALSE(exists(out + "/C_2.jpg"));
    }
    {
        PhotoExportJob job(items, allPurposes(out, PhotoExportPreset::eConflictUniqueName));
        runJob(job);
        ASSERT_TRUE(job.isFinished());
        EXPECT_EQ(std::vector<std::string>(1, out + "/C_2.jpg"), job.files()) << describe(job);
        EXPECT_TRUE(exists(out + "/C_2.jpg"));
    }
    {
        PhotoExportJob job(items, allPurposes(out, PhotoExportPreset::eConflictOverwrite));
        runJob(job);
        ASSERT_TRUE(job.isFinished());
        EXPECT_EQ(std::vector<std::string>(1, first), job.files()) << describe(job);
        EXPECT_GT(QFileInfo(QString::fromStdString(first)).lastModified().toSecsSinceEpoch(), past.toSecsSinceEpoch());
        EXPECT_FALSE(exists(out + "/C_3.jpg"));
    }
    {
        // Two outputs of one export never overwrite each other, whatever the policy.
        const std::string fresh = folder + "/fresh";
        std::vector<PhotoExportItem> twice(2, items[0]);
        PhotoExportJob job(twice, allPurposes(fresh, PhotoExportPreset::eConflictOverwrite));
        runJob(job);
        ASSERT_TRUE(job.isFinished());
        std::vector<std::string> expected;
        expected.push_back(fresh + "/C.jpg");
        expected.push_back(fresh + "/C_2.jpg");
        EXPECT_EQ(expected, job.files()) << describe(job);
        EXPECT_TRUE(exists(fresh + "/C_2.jpg"));
    }
}

TEST_F(PhotoExportFixture, CancelStopsPendingItems)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    makeCatalog(dir);
    std::vector<PhotoExportItem> items;
    for (int i = 0; i < 4; ++i) {
        std::int64_t id = 0;
        const std::string name = "I" + std::to_string(i) + ".png";
        addImage(name, &id);
        items.push_back(templateItem(folder + "/" + name));
    }
    const std::string out = folder + "/out";
    PhotoExportJob job(items, allPurposes(out, PhotoExportPreset::eConflictUniqueName));
    job.setMaxParallel(1);
    QObject::connect(&job, &PhotoExportJob::itemChanged, &job, [&job](int index) {
        if ((index == 0) && (job.item(0).state == PhotoExportJob::eItemDone)) {
            job.cancel();
        } }, Qt::QueuedConnection);
    runJob(job);
    ASSERT_TRUE(job.isFinished()) << describe(job);
    EXPECT_TRUE(job.isCancelled());
    EXPECT_EQ(PhotoExportJob::eItemDone, job.item(0).state) << describe(job);
    EXPECT_TRUE(exists(out + "/I0.jpg"));
    EXPECT_EQ(PhotoExportJob::eItemCancelled, job.item(3).state) << describe(job);
    EXPECT_FALSE(exists(out + "/I3.jpg"));
    EXPECT_TRUE(job.errors().empty()) << describe(job);
    EXPECT_EQ(job.itemCount(), job.itemsDone());
}

namespace {
// Stands in for the render processes of a job: each launch makes a process that never starts, and
// the test ends each one itself, so it decides when an output finishes and how.
struct FakeRenders {
    struct Render {
        int item;
        ProcessHandlerPtr process;
        QString file;
    };

    int running = 0;
    int peak = 0;
    int launches = 0;
    int ended = 0;
    // Whether a launch happened while an earlier output was still running.
    bool overlapped = false;
    std::vector<int> launchOrder;
    std::vector<Render> pending;
    // The item whose launch fails before the launcher returns, if any.
    int failSynchronously = -1;

    void attach(PhotoExportJob& job)
    {
        job.setRenderLauncher([this](const AppInstancePtr&, OutputEffectInstance* writer, int frame) {
            const ProcessHandlerPtr process = std::make_shared<ProcessHandler>(QString(), writer, frame, frame, 1);
            if (running > 0) {
                overlapped = true;
            }
            ++running;
            ++launches;
            peak = std::max(peak, running);
            return process;
        });
        QObject::connect(&job, &PhotoExportJob::outputRenderStarted, &job,
                         [this](int item, OutputEffectInstance*, int, const ProcessHandlerPtr& process, const QString& file) {
                             launchOrder.push_back(item);
                             Render r;
                             r.item = item;
                             r.process = process;
                             r.file = file;
                             pending.push_back(r);
                         });
    }

    enum End {
        eWritten,
        eRenderFailed,
        eFailedToStart,
    };

    void endOldest(End how)
    {
        const Render r = pending.front();
        pending.erase(pending.begin());
        --running;
        ++ended;
        switch (how) {
        case eWritten: {
            QFile out(r.file);
            out.open(QIODevice::WriteOnly);
            out.write("written");
            out.close();
            Q_EMIT r.process->processFinished(0);
            break;
        }
        case eRenderFailed:
            Q_EMIT r.process->processFinished(1);
            break;
        case eFailedToStart:
            r.process->onProcessError(QProcess::FailedToStart);
            break;
        }
    }
};
} // namespace

TEST_F(PhotoExportFixture, OneRenderProcessRunsAtATimeByDefault)
{
    PhotoExportJob job(std::vector<PhotoExportItem>(), allPurposes(std::string(), PhotoExportPreset::eConflictUniqueName));
    EXPECT_EQ(1, job.maxParallel());
    EXPECT_EQ(1, PhotoExportJob::kDefaultMaxParallel);
}

// A queued output starts only once the one before it ends, whether it was written, failed or its
// process never started, and the job finishes after the last.
TEST_F(PhotoExportFixture, QueuedOutputStartsWhenThePreviousEnds)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    makeCatalog(dir);
    std::vector<PhotoExportItem> items;
    for (int i = 0; i < 3; ++i) {
        std::int64_t id = 0;
        const std::string name = "Q" + std::to_string(i) + ".png";
        addImage(name, &id);
        items.push_back(templateItem(folder + "/" + name));
    }
    const std::string out = folder + "/out";
    PhotoExportJob job(items, allPurposes(out, PhotoExportPreset::eConflictUniqueName));
    FakeRenders renders;
    renders.attach(job);
    std::vector<int> launchesWhenEnding;
    QTimer driver;
    driver.setInterval(10);
    QObject::connect(&driver, &QTimer::timeout, &job, [&]() {
        if (renders.pending.empty()) {
            return;
        }
        launchesWhenEnding.push_back(renders.launches);
        static const FakeRenders::End ends[] = { FakeRenders::eWritten, FakeRenders::eRenderFailed, FakeRenders::eFailedToStart };
        renders.endOldest(ends[std::min(renders.ended, 2)]);
    });
    driver.start();
    runJob(job);
    driver.stop();

    ASSERT_TRUE(job.isFinished()) << describe(job);
    EXPECT_FALSE(renders.overlapped) << "an output started while the one before it was running";
    EXPECT_EQ(1, renders.peak);
    EXPECT_EQ(3, renders.launches);
    EXPECT_EQ((std::vector<int> { 0, 1, 2 }), renders.launchOrder);
    EXPECT_EQ((std::vector<int> { 1, 2, 3 }), launchesWhenEnding) << "each output waits for the one before it";
    EXPECT_EQ(PhotoExportJob::eItemDone, job.item(0).state) << describe(job);
    EXPECT_EQ(PhotoExportJob::eItemFailed, job.item(1).state) << describe(job);
    EXPECT_EQ(PhotoExportJob::eItemFailed, job.item(2).state) << describe(job);
    EXPECT_NE(std::string::npos, job.item(1).message.find("the render failed")) << describe(job);
    EXPECT_NE(std::string::npos, job.item(2).message.find("failed to start")) << describe(job);
    ASSERT_EQ((std::size_t)1, job.files().size()) << describe(job);
    EXPECT_EQ(out + "/Q0.jpg", job.files()[0]);
}

// A process that fails to start inside the launcher fails its item, and the outputs queued behind
// it still render.
TEST_F(PhotoExportFixture, AFailedStartDoesNotStallTheQueue)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    makeCatalog(dir);
    std::vector<PhotoExportItem> items;
    for (int i = 0; i < 3; ++i) {
        std::int64_t id = 0;
        const std::string name = "F" + std::to_string(i) + ".png";
        addImage(name, &id);
        items.push_back(templateItem(folder + "/" + name));
    }
    PhotoExportJob job(items, allPurposes(folder + "/out", PhotoExportPreset::eConflictUniqueName));
    int launches = 0;
    std::vector<std::pair<ProcessHandlerPtr, QString>> started;
    job.setRenderLauncher([&launches](const AppInstancePtr&, OutputEffectInstance* writer, int frame) {
        const ProcessHandlerPtr process = std::make_shared<ProcessHandler>(QString(), writer, frame, frame, 1);
        if (launches++ == 0) {
            process->onProcessError(QProcess::FailedToStart);
        }
        return process;
    });
    QObject::connect(&job, &PhotoExportJob::outputRenderStarted, &job,
                     [&started](int, OutputEffectInstance*, int, const ProcessHandlerPtr& process, const QString& file) {
                         started.push_back(std::make_pair(process, file));
                     });
    QTimer driver;
    driver.setInterval(10);
    QObject::connect(&driver, &QTimer::timeout, &job, [&started]() {
        if (started.empty()) {
            return;
        }
        const std::pair<ProcessHandlerPtr, QString> r = started.front();
        started.erase(started.begin());
        QFile out(r.second);
        out.open(QIODevice::WriteOnly);
        out.write("written");
        out.close();
        Q_EMIT r.first->processFinished(0);
    });
    driver.start();
    runJob(job);
    driver.stop();

    ASSERT_TRUE(job.isFinished()) << describe(job);
    EXPECT_EQ(3, launches);
    EXPECT_EQ(PhotoExportJob::eItemFailed, job.item(0).state) << describe(job);
    EXPECT_NE(std::string::npos, job.item(0).message.find("failed to start")) << describe(job);
    EXPECT_EQ(PhotoExportJob::eItemDone, job.item(1).state) << describe(job);
    EXPECT_EQ(PhotoExportJob::eItemDone, job.item(2).state) << describe(job);
    EXPECT_EQ((std::size_t)2, job.files().size()) << describe(job);
}

// However many outputs a job has, no more than its limit render at once, and it reaches the limit.
TEST_F(PhotoExportFixture, NoMoreThanTheLimitRenderAtOnce)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    makeCatalog(dir);
    std::vector<PhotoExportItem> items;
    for (int i = 0; i < 5; ++i) {
        std::int64_t id = 0;
        const std::string name = "L" + std::to_string(i) + ".png";
        addImage(name, &id);
        items.push_back(templateItem(folder + "/" + name));
    }
    const int limit = 2;
    const int total = static_cast<int>(items.size());
    PhotoExportJob job(items, allPurposes(folder + "/out", PhotoExportPreset::eConflictUniqueName));
    job.setMaxParallel(limit);
    FakeRenders renders;
    renders.attach(job);
    QTimer driver;
    driver.setInterval(10);
    QObject::connect(&driver, &QTimer::timeout, &job, [&]() {
        // Waits until as many outputs run as the job may start before ending one.
        const int expected = std::min(limit, total - renders.ended);
        if (renders.pending.empty() || (static_cast<int>(renders.pending.size()) < expected)) {
            return;
        }
        renders.endOldest(FakeRenders::eWritten);
    });
    driver.start();
    runJob(job);
    driver.stop();

    ASSERT_TRUE(job.isFinished()) << describe(job);
    EXPECT_EQ(total, renders.launches);
    EXPECT_EQ(limit, renders.peak);
    EXPECT_EQ(total, job.itemsDone()) << describe(job);
    EXPECT_TRUE(job.errors().empty()) << describe(job);
    EXPECT_EQ((std::size_t)total, job.files().size()) << describe(job);
}

TEST_F(PhotoExportFixture, ExportingARawImageNeverWritesItsBake)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    makeCatalog(dir);
    std::int64_t taken = 0, bare = 0;
    addRawImage("taken.cr2", &taken);
    addRawImage("bare.cr2", &bare);
    TakeName created;
    ASSERT_EQ(std::string(), createTake(folder + "/taken.cr2", "", "", &created));
    ASSERT_EQ(std::string(), catalog->setTakeLatestVersion(taken, "", created.version));

    std::vector<PhotoExportItem> items;
    std::vector<std::string> skipped;
    std::vector<std::int64_t> imageIds;
    imageIds.push_back(taken);
    imageIds.push_back(bare);
    ASSERT_EQ(std::string(), resolveExportItems(*catalog, imageIds, std::vector<std::int64_t>(), &items, &skipped));
    ASSERT_EQ((std::size_t)2, items.size());
    EXPECT_FALSE(items[0].takeFile.empty());
    EXPECT_TRUE(items[1].takeFile.empty()) << "the take-less image goes through buildTakeGraph";

    PhotoExportPreset preset = allPurposes(folder + "/out", PhotoExportPreset::eConflictUniqueName);
    preset.fileType = "jpg";
    preset.resize = kRenderOutputResizeLongEdge;
    preset.resizeValue = 64;
    PhotoExportJob job(items, preset);
    runJob(job);
    ASSERT_TRUE(job.isFinished()) << describe(job);
    EXPECT_TRUE(job.errors().empty()) << describe(job);
    ASSERT_EQ((std::size_t)2, job.files().size()) << describe(job);
    for (const std::string& file : job.files()) {
        EXPECT_TRUE(exists(file)) << file;
    }
    EXPECT_EQ(std::vector<std::string>(), bakeFilesUnder(folder));
}

namespace {
// Points HOME at home until destroyed, so the templates folder is never the user's own. The
// folder itself outlives the override, for an export that reads a template after it.
class HomeOverride {
public:
    explicit HomeOverride(const QString& home)
        : _wasSet(qEnvironmentVariableIsSet("HOME"))
        , _previous(qgetenv("HOME"))
    {
        qputenv("HOME", home.toUtf8());
    }

    ~HomeOverride()
    {
        if (_wasSet) {
            qputenv("HOME", _previous);
        } else {
            qunsetenv("HOME");
        }
    }

    HomeOverride(const HomeOverride&) = delete;
    HomeOverride& operator=(const HomeOverride&) = delete;

private:
    bool _wasSet;
    QByteArray _previous;
};

// Leaves the Photo Default Template preference on the built-in take. It does not refresh the
// listing, which would read the real home.
class PhotoDefaultTemplateRestorer {
public:
    PhotoDefaultTemplateRestorer()
        : _saveSettings(appPTR->getCurrentSettings()->getSaveSettings())
    {
        appPTR->getCurrentSettings()->setSaveSettings(false);
    }

    ~PhotoDefaultTemplateRestorer()
    {
        SettingsPtr settings = appPTR->getCurrentSettings();
        settings->getKnobByNameAndType<KnobChoice>("photoDefaultTemplate")->setValue(0);
        settings->setSaveSettings(_saveSettings);
    }

    PhotoDefaultTemplateRestorer(const PhotoDefaultTemplateRestorer&) = delete;
    PhotoDefaultTemplateRestorer& operator=(const PhotoDefaultTemplateRestorer&) = delete;

private:
    bool _saveSettings;
};
} // namespace

TEST_F(PhotoExportFixture, TakeLessImagesStartFromTheDefaultTemplateChosenNow)
{
    PhotoDefaultTemplateRestorer restorer;
    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    makeCatalog(dir);

    // The template's only output is a web output 32 pixels on its long edge, where the built-in
    // take writes one full-size image.
    std::int64_t source = 0;
    addImage("Source.png", &source);
    TakeName sourceTake;
    ASSERT_EQ(std::string(), createTake(folder + "/Source.png", "", "", &sourceTake));
    AppInstancePtr opened;
    ASSERT_EQ(std::string(), openTake(getApp(), sourceTake, &opened));
    ASSERT_TRUE(opened != nullptr);
    NodesList nodes;
    opened->getProject()->getNodes_recursive(nodes, true);
    NodePtr web;
    for (const NodePtr& node : nodes) {
        if (node->getPluginID() == PLUGINID_NATRON_RENDEROUTPUT) {
            web = node;
        }
    }
    ASSERT_TRUE(web != nullptr);
    dynamic_cast<KnobString*>(web->getKnobByName(kRenderOutputParamPurpose).get())->setValue("web");
    dynamic_cast<KnobBool*>(web->getKnobByName(kRenderOutputParamUseOutputSettings).get())->setValue(true);
    choice(web, kRenderOutputParamFileType)->setValueFromID("jpg", 0);
    choice(web, kRenderOutputParamResize)->setValueFromID(kRenderOutputResizeLongEdge, 0);
    dynamic_cast<KnobInt*>(web->getKnobByName(kRenderOutputParamResizeValue).get())->setValue(32);
    ASSERT_EQ(std::string(), saveTake(opened));

    std::string templatesFolder;
    {
        HomeOverride override(home.path());
        templatesFolder = photoTemplatesFolder();
    }
    std::error_code ec;
    ASSERT_TRUE(std::filesystem::copy_file(sourceTake.format(), templatesFolder + "/web.ntpz", ec)) << ec.message();

    std::int64_t bare = 0;
    addImage("C.png", &bare);
    std::vector<PhotoExportItem> items;
    items.push_back(templateItem(folder + "/C.png"));

    SettingsPtr settings = appPTR->getCurrentSettings();
    KnobChoicePtr knob = settings->getKnobByNameAndType<KnobChoice>("photoDefaultTemplate");
    ASSERT_TRUE(knob != nullptr);

    std::unique_ptr<PhotoExportJob> throughTemplate;
    {
        HomeOverride override(home.path());
        settings->refreshPhotoTemplates();
        const int entry = knob->findEntry("web.ntpz", nullptr);
        ASSERT_TRUE(entry > 0);
        knob->setValue(entry);
        throughTemplate.reset(new PhotoExportJob(items, exportSubfolders()));
    }
    runJob(*throughTemplate, true);
    ASSERT_TRUE(throughTemplate->isFinished()) << describe(*throughTemplate);
    EXPECT_TRUE(throughTemplate->errors().empty()) << describe(*throughTemplate);
    EXPECT_EQ(std::vector<std::string>(1, folder + "/export/web/C_web.jpg"), throughTemplate->files()) << describe(*throughTemplate);
    expectImage(folder + "/export/web/C_web.jpg", "jpeg", 32, 16, 8);

    std::unique_ptr<PhotoExportJob> builtIn;
    {
        HomeOverride override(home.path());
        knob->setValue(0);
        builtIn.reset(new PhotoExportJob(items, exportSubfolders()));
    }
    runJob(*builtIn, true);
    ASSERT_TRUE(builtIn->isFinished()) << describe(*builtIn);
    EXPECT_TRUE(builtIn->errors().empty()) << describe(*builtIn);
    EXPECT_EQ(std::vector<std::string>(1, folder + "/export/C.jpg"), builtIn->files()) << describe(*builtIn);
    expectImage(folder + "/export/C.jpg", "jpeg", 64, 32, 0);
}

namespace {
// The RGB of the centre pixel of an image file, as floats (8-bit codes divided by 255).
bool
centrePixel(const std::string& path,
            float rgb[3],
            std::string* error)
{
    std::unique_ptr<OIIO::ImageInput> in = OIIO::ImageInput::open(path);
    if (!in) {
        *error = "cannot open " + path;

        return false;
    }
    const OIIO::ImageSpec spec = in->spec();
    if ((spec.nchannels < 3) || (spec.width <= 0) || (spec.height <= 0)) {
        *error = path + " has no RGB pixels";

        return false;
    }
    std::vector<float> pixels((std::size_t)spec.width * spec.height * spec.nchannels);
    if (!in->read_image(0, 0, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, pixels.data())) {
        *error = in->geterror();

        return false;
    }
    in->close();
    const std::size_t centre = ((std::size_t)(spec.height / 2) * spec.width + spec.width / 2) * spec.nchannels;
    for (int c = 0; c < 3; ++c) {
        rgb[c] = pixels[centre + c];
    }

    return true;
}
} // namespace

namespace {
struct ColourExports {
    std::string working;
    ProjectColorManagementPtr colorManagement;
    std::string display;
    std::string view;
};

// The project's working space, and the display and view a viewer of the project shows.
void
colourExports(const ProjectPtr& project,
              ColourExports* out)
{
    out->colorManagement = project->getColorManagement();
    ASSERT_TRUE(out->colorManagement != nullptr);
    out->working = project->getWorkingColorSpace();
    project->getDefaultDisplayView(&out->display, &out->view);
    const std::vector<std::string> displays = out->colorManagement->getDisplays();
    if (std::find(displays.begin(), displays.end(), out->display) == displays.end()) {
        out->display = out->colorManagement->getDefaultDisplay();
    }
    const std::vector<std::string> views = out->colorManagement->getViews(out->display);
    if (std::find(views.begin(), views.end(), out->view) == views.end()) {
        out->view = out->colorManagement->getDefaultView(out->display);
    }
}
} // namespace

// Display-referred files hold what the viewer shows: the working-space pixels through the same
// display processor.
TEST_F(PhotoExportFixture, MatchingTheViewerAppliesTheDisplayViewToJpeg)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    makeCatalog(dir);
    std::int64_t a = 0;
    addImage("A.png", &a);
    std::vector<PhotoExportItem> items;
    std::vector<std::string> skipped;
    ASSERT_EQ(std::string(), resolveExportItems(*catalog, std::vector<std::int64_t>(1, a), std::vector<std::int64_t>(), &items, &skipped));
    ASSERT_EQ((std::size_t)1, items.size());

    ColourExports colours;
    colourExports(getApp()->getProject(), &colours);
    if (HasFatalFailure()) {
        return;
    }

    auto exportAs = [&](const std::string& name, PhotoExportPreset preset, std::string* file) {
        preset.name = name;
        preset.folderTemplate = folder + "/" + name;
        preset.fileNameTemplate = "{stem}";
        PhotoExportJob job(items, preset);
        runJob(job);
        ASSERT_TRUE(job.isFinished()) << name << " " << describe(job);
        EXPECT_TRUE(job.errors().empty()) << name << " " << describe(job);
        ASSERT_EQ((std::size_t)1, job.files().size()) << name << " " << describe(job);
        *file = job.files()[0];
    };

    PhotoExportPreset jpeg;
    jpeg.fileType = "jpg";
    jpeg.bitDepth = "8i";
    jpeg.quality = 100;
    ASSERT_TRUE(jpeg.matchViewer);

    PhotoExportPreset workingExr;
    workingExr.fileType = "exr";
    workingExr.bitDepth = "32f";
    workingExr.colourspace = colours.working;

    std::string jpegFile, workingFile;
    exportAs("jpeg", jpeg, &jpegFile);
    exportAs("working", workingExr, &workingFile);
    if (HasFatalFailure()) {
        return;
    }

    std::string error;
    float workingRgb[3], jpegRgb[3];
    ASSERT_TRUE(centrePixel(workingFile, workingRgb, &error)) << error;
    ASSERT_TRUE(centrePixel(jpegFile, jpegRgb, &error)) << error;

    const ProjectColorManagement::DisplayProcessorPtr shown = colours.colorManagement->getDisplayProcessor(colours.working, colours.display, colours.view, std::string(), &error);
    ASSERT_TRUE(shown != nullptr) << error;
    ASSERT_TRUE(shown->cpu != nullptr);
    float shownRgb[3] = { workingRgb[0], workingRgb[1], workingRgb[2] };
    shown->cpu->applyRGB(shownRgb);
    for (int c = 0; c < 3; ++c) {
        const int expected = (int)std::lround(std::min(std::max(shownRgb[c], 0.f), 1.f) * 255.f);
        EXPECT_NEAR(expected, (int)std::lround(jpegRgb[c] * 255.f), 2)
            << "channel " << c << " through display '" << colours.display << "' view '" << colours.view << "' from '" << colours.working << "'";
    }
}

// An EXR export without a colourspace is written in the space the config's file rules give an
// .exr path, else the scene_linear role, and never through the viewer's view, whether the preset
// matches the viewer or takes the output's colourspace.
TEST_F(PhotoExportFixture, ExrExportsTakeTheConfigFileSpaceWithNoView)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    makeCatalog(dir);
    std::int64_t a = 0;
    addImage("A.png", &a);
    std::vector<PhotoExportItem> items;
    std::vector<std::string> skipped;
    ASSERT_EQ(std::string(), resolveExportItems(*catalog, std::vector<std::int64_t>(1, a), std::vector<std::int64_t>(), &items, &skipped));
    ASSERT_EQ((std::size_t)1, items.size());

    ColourExports colours;
    colourExports(getApp()->getProject(), &colours);
    if (HasFatalFailure()) {
        return;
    }
    std::string fileSpace = IoColorSpace::fileRuleColorSpace(colours.colorManagement->getConfig(), folder + "/A.exr");
    if (fileSpace.empty()) {
        fileSpace = colours.colorManagement->resolveRoleOrName(OCIO_NAMESPACE::ROLE_SCENE_LINEAR);
    }
    ASSERT_FALSE(fileSpace.empty()) << "the config names no space for EXR files";

    auto exportAs = [&](const std::string& name, PhotoExportPreset preset, std::string* file) {
        preset.name = name;
        preset.folderTemplate = folder + "/" + name;
        preset.fileNameTemplate = "{stem}";
        preset.fileType = "exr";
        preset.bitDepth = "32f";
        PhotoExportJob job(items, preset);
        runJob(job);
        ASSERT_TRUE(job.isFinished()) << name << " " << describe(job);
        EXPECT_TRUE(job.errors().empty()) << name << " " << describe(job);
        ASSERT_EQ((std::size_t)1, job.files().size()) << name << " " << describe(job);
        *file = job.files()[0];
    };

    PhotoExportPreset working;
    working.colourspace = colours.working;
    PhotoExportPreset matching;
    ASSERT_TRUE(matching.matchViewer);
    PhotoExportPreset fromOutput;
    fromOutput.matchViewer = false;

    std::string workingFile, matchingFile, fromOutputFile;
    exportAs("working", working, &workingFile);
    exportAs("matching", matching, &matchingFile);
    exportAs("fromOutput", fromOutput, &fromOutputFile);
    if (HasFatalFailure()) {
        return;
    }

    std::string error;
    float workingRgb[3], matchingRgb[3], fromOutputRgb[3];
    ASSERT_TRUE(centrePixel(workingFile, workingRgb, &error)) << error;
    ASSERT_TRUE(centrePixel(matchingFile, matchingRgb, &error)) << error;
    ASSERT_TRUE(centrePixel(fromOutputFile, fromOutputRgb, &error)) << error;

    float expectedRgb[3] = { workingRgb[0], workingRgb[1], workingRgb[2] };
    if (fileSpace != colours.working) {
        const OCIO_NAMESPACE::ConstCPUProcessorRcPtr toFile = colours.colorManagement->getConversionProcessor(colours.working, fileSpace);
        ASSERT_TRUE(toFile != nullptr) << colours.working << " to " << fileSpace;
        toFile->applyRGB(expectedRgb);
    }
    const ProjectColorManagement::DisplayProcessorPtr shown = colours.colorManagement->getDisplayProcessor(colours.working, colours.display, colours.view, std::string(), &error);
    ASSERT_TRUE(shown != nullptr) << error;
    ASSERT_TRUE(shown->cpu != nullptr);
    float shownRgb[3] = { workingRgb[0], workingRgb[1], workingRgb[2] };
    shown->cpu->applyRGB(shownRgb);

    float viewDistance = 0.f;
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(expectedRgb[c], matchingRgb[c], 1e-4f) << "channel " << c << " in '" << fileSpace << "' from '" << colours.working << "'";
        EXPECT_NEAR(expectedRgb[c], fromOutputRgb[c], 1e-4f) << "channel " << c << " in '" << fileSpace << "' from '" << colours.working << "'";
        viewDistance += std::fabs(matchingRgb[c] - shownRgb[c]);
    }
    EXPECT_GT(viewDistance, 0.05f) << "the EXR must not be written through the view";
}

namespace {
// The Web preset into its own folder of `root`, through the viewer display `display`.
std::string
exportWeb(const std::vector<PhotoExportItem>& items,
          const std::string& root,
          const std::string& display,
          std::vector<std::string>* warnings,
          std::vector<std::string>* errors)
{
    PhotoExportPreset preset = builtInExportPresets()[0];
    preset.folderTemplate = root + "/web";
    preset.fileNameTemplate = "{stem}";
    PhotoExportJob job(items, preset);
    job.setViewerTransform(display, std::string(), std::string());
    QEventLoop loop;
    QTimer giveUp;
    giveUp.setSingleShot(true);
    QObject::connect(&job, &PhotoExportJob::finished, &loop, &QEventLoop::quit);
    QObject::connect(&giveUp, &QTimer::timeout, &loop, &QEventLoop::quit);
    job.setDefaultTemplate(std::string());
    job.start();
    giveUp.start(120000);
    if (!job.isFinished()) {
        loop.exec();
    }
    EXPECT_TRUE(job.isFinished());
    *warnings = job.warnings();
    *errors = job.errors();
    if (job.itemCount() == 1) {
        EXPECT_EQ(PhotoExportJob::eItemDone, job.item(0).state) << job.item(0).message;
    }

    return job.files().size() == 1 ? job.files()[0] : std::string();
}

IccProfile::Bytes
profileOfFile(const std::string& path,
              OIIO::ImageSpec* spec)
{
    OIIO::ImageInput::unique_ptr input = OIIO::ImageInput::open(path);

    if (!input) {
        return IccProfile::Bytes();
    }
    *spec = input->spec();
    input->close();
    const OIIO::ParamValue* attribute = spec->find_attribute("ICCProfile");
    if (!attribute) {
        return IccProfile::Bytes();
    }
    const unsigned char* data = static_cast<const unsigned char*>(attribute->data());

    return IccProfile::Bytes(data, data + attribute->datasize());
}
} // namespace

TEST_F(PhotoExportFixture, TheWebPresetWritesTheSrgbProfileAt300PixelsPerInch)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    makeCatalog(dir);
    std::int64_t a = 0;
    addImage("A.png", &a);
    std::vector<PhotoExportItem> items;
    std::vector<std::string> skipped;
    ASSERT_EQ(std::string(), resolveExportItems(*catalog, std::vector<std::int64_t>(1, a), std::vector<std::int64_t>(), &items, &skipped));
    ASSERT_EQ((std::size_t)1, items.size());

    std::vector<std::string> warnings, errors;
    const std::string file = exportWeb(items, folder, "sRGB - Display", &warnings, &errors);
    EXPECT_TRUE(errors.empty()) << (errors.empty() ? std::string() : errors[0]);
    EXPECT_TRUE(warnings.empty()) << (warnings.empty() ? std::string() : warnings[0]);
    ASSERT_FALSE(file.empty());

    OIIO::ImageSpec spec;
    const IccProfile::Bytes profile = profileOfFile(file, &spec);
    const IccProfile::Ptr sRGB = IccProfile::builtin(IccProfile::eBuiltinSRGB);
    ASSERT_TRUE(sRGB != nullptr);
    EXPECT_TRUE(profile == sRGB->bytes()) << file;
    EXPECT_NEAR(300.f, spec.get_float_attribute("XResolution", -1.f), 0.01f);
    EXPECT_NEAR(300.f, spec.get_float_attribute("YResolution", -1.f), 0.01f);
}

TEST_F(PhotoExportFixture, ADisplayMatchingNoProfileFinishesWithOneWarningNamingIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    makeCatalog(dir);
    std::int64_t a = 0;
    addImage("A.png", &a);
    std::vector<PhotoExportItem> items;
    std::vector<std::string> skipped;
    ASSERT_EQ(std::string(), resolveExportItems(*catalog, std::vector<std::int64_t>(1, a), std::vector<std::int64_t>(), &items, &skipped));
    ASSERT_EQ((std::size_t)1, items.size());

    const std::string display = "Rec.1886 Rec.709 - Display";
    std::vector<std::string> warnings, errors;
    const std::string file = exportWeb(items, folder, display, &warnings, &errors);
    EXPECT_TRUE(errors.empty()) << (errors.empty() ? std::string() : errors[0]);
    ASSERT_FALSE(file.empty());
    ASSERT_EQ((std::size_t)1, warnings.size());
    EXPECT_NE(std::string::npos, warnings[0].find(display)) << warnings[0];

    OIIO::ImageSpec spec;
    EXPECT_TRUE(profileOfFile(file, &spec).empty()) << file;
}
