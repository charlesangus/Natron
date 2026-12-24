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
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <list>
#include <memory>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QCoreApplication>
#include <QImage>
#include <QString>
#include <QTemporaryDir>

#include <sqlite3.h>

#include <ofxImageEffect.h>

#include "BaseTest.h"
#include "Native/RawFixtures.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Filter/DenoiseProfiled.h"
#include "Engine/Nodes/IO/NativeWrite.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/Nodes/Merge/Switch.h"
#include "Engine/Nodes/Raw/RawColorCalibration.h"
#include "Engine/Nodes/Raw/RawDemosaic.h"
#include "Engine/Nodes/Raw/RawHighlights.h"
#include "Engine/Nodes/Raw/RawInputColor.h"
#include "Engine/Nodes/Raw/RawNeuralDenoise.h"
#include "Engine/Nodes/Raw/RawPrepare.h"
#include "Engine/Nodes/Raw/RawTemperature.h"
#include "Engine/Nodes/Transform/StillsCrop.h"
#include "Engine/Nodes/Transform/StillsOrient.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoTakes.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
void
touch(const std::string& path)
{
    std::ofstream(path.c_str()).put('x');
}

std::vector<std::string>
names(const char* a)
{
    return std::vector<std::string>(1, a);
}

TakeName
make(const std::string& image, const std::string& take, int version)
{
    TakeName n;
    n.imagePath = image;
    n.take = take;
    n.version = version;

    return n;
}

class TakeFixture : public BaseTest {
protected:
    NodesList projectNodes()
    {
        NodesList nodes;
        getApp()->getProject()->getNodes_recursive(nodes, true);

        return nodes;
    }

    NodesList nodesOf(const char* pluginID)
    {
        NodesList out;
        NodesList nodes = projectNodes();
        for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
            if ((*it)->getPluginID() == pluginID) {
                out.push_back(*it);
            }
        }

        return out;
    }

    NodesList readers()
    {
        NodesList out;
        NodesList nodes = projectNodes();
        for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
            if ((*it)->getEffectInstance() && (*it)->getEffectInstance()->isReader()) {
                out.push_back(*it);
            }
        }

        return out;
    }

    static std::string readerFile(const NodePtr& node)
    {
        return dynamic_cast<KnobFile*>(node->getKnobByName(kOfxImageEffectFileParamName).get())->getValue();
    }

    // The file of app's one bake Write; empty when it has none or several.
    static std::string bakeFileIn(const AppInstancePtr& app)
    {
        NodesList nodes;
        app->getProject()->getNodes_recursive(nodes, true);
        std::vector<std::string> files;
        for (const NodePtr& node : nodes) {
            if (isBakeWrite(node)) {
                files.push_back(dynamic_cast<KnobOutputFile*>(node->getKnobByName(kOfxImageEffectFileParamName).get())->getValue());
            }
        }

        return files.size() == 1 ? files.front() : std::string();
    }

    static NodePtr addWrite(const AppInstancePtr& app, const std::string& file)
    {
        CreateNodeArgs args(PLUGINID_NATRON_WRITE, app->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        const NodePtr write = app->createNode(args);
        if (write) {
            write->setOutputFilesForWriter(file);
        }

        return write;
    }

    static std::string writeFileOf(const NodePtr& node)
    {
        return dynamic_cast<KnobOutputFile*>(node->getKnobByName(kOfxImageEffectFileParamName).get())->getValue();
    }

    std::string copyRawFixture(const QTemporaryDir& dir) const
    {
        const std::string image = dir.path().toStdString() + "/" + bayerFixture().file;
        std::error_code ec;
        EXPECT_TRUE(std::filesystem::copy_file(bayerFixture().path(), image, ec)) << ec.message();

        return image;
    }

    static void sqlExec(const std::string& path, const std::string& sql)
    {
        sqlite3* db = nullptr;
        ASSERT_EQ(SQLITE_OK, sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr));
        EXPECT_EQ(SQLITE_OK, sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr));
        sqlite3_close(db);
    }

    static std::vector<std::string> sqlRows(const std::string& path, const std::string& sql)
    {
        std::vector<std::string> rows;
        sqlite3* db = nullptr;
        if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
            return rows;
        }
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) == SQLITE_OK) {
            const int columns = sqlite3_column_count(stmt);
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                std::string row;
                for (int c = 0; c < columns; ++c) {
                    const unsigned char* text = sqlite3_column_text(stmt, c);
                    row += (c ? "|" : "") + std::string(text ? reinterpret_cast<const char*>(text) : "");
                }
                rows.push_back(row);
            }
        }
        sqlite3_finalize(stmt);
        sqlite3_close(db);

        return rows;
    }

    // Saves the raw take of image, in dir, as a template whose Read is the placeholder; its bake
    // Write still names image's bake file. Empty on failure.
    std::string saveRawTakeTemplate(const QTemporaryDir& dir, const std::string& image)
    {
        TakeName created;
        if (!createTake(image, "", std::string(), &created).empty() || !getApp()->loadProject(created.format())) {
            return std::string();
        }
        const NodesList reads = readers();
        if ((reads.size() != 1) || (bakeFileIn(getApp()) != image + ".v001.develop.exr")) {
            return std::string();
        }
        dynamic_cast<KnobFile*>(reads.front()->getKnobByName(kOfxImageEffectFileParamName).get())->setValue(kPhotoTemplateImagePlaceholder);
        QString saved;
        if (!getApp()->getProject()->saveProject(dir.path() + QString::fromUtf8("/"), QString::fromUtf8("baked.ntpz"), &saved)) {
            return std::string();
        }

        return dir.path().toStdString() + "/baked.ntpz";
    }

    // A 16x12 image, where writeImage() gives one of 8x8.
    std::string writeLargerImage(const QTemporaryDir& dir) const
    {
        const std::string path = dir.path().toStdString() + "/IMG_0002.png";
        QImage image(16, 12, QImage::Format_RGB32);
        image.fill(Qt::gray);
        image.save(QString::fromStdString(path));

        return path;
    }

    std::string writeImage(const QTemporaryDir& dir) const
    {
        const std::string path = dir.path().toStdString() + "/IMG_0001.png";
        QImage image(8, 8, QImage::Format_RGB32);
        image.fill(Qt::gray);
        image.save(QString::fromStdString(path));

        return path;
    }
};
} // namespace

TEST(PhotoTakesName, FormatsMainAndNamedTakes)
{
    EXPECT_EQ("/p/IMG_0001.CR3.v001.ntpz", make("/p/IMG_0001.CR3", "", 1).format());
    EXPECT_EQ("/p/IMG_0001.CR3.bw.v003.ntpz", make("/p/IMG_0001.CR3", "bw", 3).format());
    EXPECT_EQ("/p/a.v1000.ntpz", make("/p/a", "", 1000).format());
    EXPECT_EQ("/p/a.v042.ntpz", make("/p/a", "", 42).format());
}

TEST(PhotoTakesName, RoundTrips)
{
    const int versions[] = { 1, 7, 42, 999, 1000, 12345, 1000000000, 2147483647 };
    const char* takes[] = { "", "bw", "Print_2-final" };
    for (int v : versions) {
        for (const char* take : takes) {
            const TakeName in = make("/lib/IMG_0001.CR3", take, v);
            TakeName out;
            ASSERT_TRUE(TakeName::parse(in.format(), names("IMG_0001.CR3"), &out)) << in.format();
            EXPECT_EQ(in.imagePath, out.imagePath);
            EXPECT_EQ(in.take, out.take);
            EXPECT_EQ(in.version, out.version);
        }
    }
}

TEST(PhotoTakesName, DottedImageNamesParse)
{
    TakeName out;
    ASSERT_TRUE(TakeName::parse("/d/a.b.CR3.v002.ntpz", names("a.b.CR3"), &out));
    EXPECT_EQ("/d/a.b.CR3", out.imagePath);
    EXPECT_EQ("", out.take);
    EXPECT_EQ(2, out.version);

    ASSERT_TRUE(TakeName::parse("/d/a.b.CR3.bw.v010.ntpz", names("a.b.CR3"), &out));
    EXPECT_EQ("bw", out.take);
    EXPECT_EQ(10, out.version);

    // The image name is matched first: "bw" here belongs to the image's name, not to a take.
    std::vector<std::string> known;
    known.push_back("a");
    known.push_back("a.bw");
    ASSERT_TRUE(TakeName::parse("/d/a.bw.v001.ntpz", known, &out));
    EXPECT_EQ("/d/a.bw", out.imagePath);
    EXPECT_EQ("", out.take);

    TakeName inferred;
    ASSERT_TRUE(TakeName::parse("/d/a.b.CR3.bw.v003.ntpz", std::vector<std::string>(), &inferred));
    EXPECT_EQ("/d/a.b.CR3", inferred.imagePath);
    EXPECT_EQ("bw", inferred.take);
    EXPECT_EQ(3, inferred.version);
}

TEST(PhotoTakesName, RejectsMalformedNames)
{
    TakeName out;
    EXPECT_FALSE(TakeName::parse("IMG.CR3.v01.ntpz", names("IMG.CR3"), &out));
    EXPECT_FALSE(TakeName::parse("IMG.CR3.v000.ntpz", names("IMG.CR3"), &out));
    EXPECT_FALSE(TakeName::parse("IMG.CR3.001.ntpz", names("IMG.CR3"), &out));
    EXPECT_FALSE(TakeName::parse("IMG.CR3.v001.ntp", names("IMG.CR3"), &out));
    EXPECT_FALSE(TakeName::parse("IMG.CR3.v001.ntpz.bak", names("IMG.CR3"), &out));
    EXPECT_FALSE(TakeName::parse("IMG.CR3.b w.v001.ntpz", names("IMG.CR3"), &out));
    EXPECT_FALSE(TakeName::parse("IMG.CR3.v001.v002.ntpz", names("IMG.CR3"), &out));
    EXPECT_FALSE(TakeName::parse("OTHER.CR3.v001.ntpz", names("IMG.CR3"), &out));
    EXPECT_FALSE(TakeName::parse("IMG.CR3.v0000000001.ntpz", names("IMG.CR3"), &out));
    EXPECT_FALSE(TakeName::parse("IMG.CR3.v0001.ntpz", names("IMG.CR3"), &out));
    EXPECT_FALSE(TakeName::parse("IMG.CR3.v2147483648.ntpz", names("IMG.CR3"), &out));
    EXPECT_FALSE(TakeName::parse("IMG.CR3.v99999999999.ntpz", names("IMG.CR3"), &out));
}

TEST(PhotoTakesName, ValidatesTakeNames)
{
    EXPECT_TRUE(TakeName::isValidTakeName("bw"));
    EXPECT_TRUE(TakeName::isValidTakeName("Print_2-final"));
    EXPECT_TRUE(TakeName::isValidTakeName("v"));
    EXPECT_TRUE(TakeName::isValidTakeName("v2x"));
    EXPECT_TRUE(TakeName::isValidTakeName("1"));
    EXPECT_FALSE(TakeName::isValidTakeName(""));
    EXPECT_FALSE(TakeName::isValidTakeName("v001"));
    EXPECT_FALSE(TakeName::isValidTakeName("v2"));
    EXPECT_FALSE(TakeName::isValidTakeName("a.b"));
    EXPECT_FALSE(TakeName::isValidTakeName("a b"));
    EXPECT_FALSE(TakeName::isValidTakeName("a/b"));
    EXPECT_FALSE(TakeName::isValidTakeName("\xc3\xa9"));
}

TEST(PhotoTakesName, ListTakesGroupsAFolder)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string d = dir.path().toStdString() + "/";
    const char* files[] = {
        "a.CR3",
        "a.CR3.v001.ntpz",
        "a.CR3.v003.ntpz",
        "a.CR3.v002.ntpz",
        "a.CR3.bw.v001.ntpz",
        "a.CR3.bw.v1000.ntpz",
        "a.CR3.v1.ntpz",
        "a.CR3.xmp",
        "a.CR3.bw.xmp",
        "a.CR3.v004.ntpz.bak",
        "a.CR3.v v005.ntpz",
        "b.CR3.v001.ntpz",
        "a.CR3x.v001.ntpz",
        "a.CR3.warm.v002.ntpz",
    };
    for (const char* f : files) {
        touch(d + f);
    }

    const std::vector<TakeVersions> takes = listTakes(d + "a.CR3");
    ASSERT_EQ(3u, takes.size());
    EXPECT_EQ("", takes[0].take);
    ASSERT_EQ(3u, takes[0].versions.size());
    EXPECT_EQ(1, takes[0].versions[0]);
    EXPECT_EQ(2, takes[0].versions[1]);
    EXPECT_EQ(3, takes[0].versions[2]);
    EXPECT_EQ("bw", takes[1].take);
    ASSERT_EQ(2u, takes[1].versions.size());
    EXPECT_EQ(1, takes[1].versions[0]);
    EXPECT_EQ(1000, takes[1].versions[1]);
    EXPECT_EQ("warm", takes[2].take);
    ASSERT_EQ(1u, takes[2].versions.size());
    EXPECT_EQ(2, takes[2].versions[0]);

    EXPECT_TRUE(listTakes(d + "missing.CR3").empty());
    EXPECT_TRUE(listTakes(d + "nodir/x.CR3").empty());
}

TEST_F(TakeFixture, CreateTakeWithoutTemplateBuildsReadRenderOutputViewer)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);

    TakeName created;
    ASSERT_EQ(std::string(), createTake(image, "", std::string(), &created));
    EXPECT_EQ(image + ".v001.ntpz", created.format());
    ASSERT_TRUE(std::filesystem::exists(created.format()));

    ASSERT_TRUE(getApp()->loadProject(created.format()) != nullptr);
    const NodesList reads = readers();
    ASSERT_EQ(1u, reads.size());
    EXPECT_EQ(image, readerFile(reads.front()));
    ASSERT_EQ(1u, nodesOf(PLUGINID_NATRON_RENDEROUTPUT).size());
    EXPECT_EQ(1u, nodesOf(PLUGINID_NATRON_VIEWER).size());
    NodePtr output = nodesOf(PLUGINID_NATRON_RENDEROUTPUT).front();
    ASSERT_EQ(1u, nodesOf(PLUGINID_NATRON_STILLSCROP).size());
    const NodePtr crop = nodesOf(PLUGINID_NATRON_STILLSCROP).front();
    EXPECT_NE(std::string("crop"), crop->getScriptName());
    ASSERT_EQ(1u, nodesOf(PLUGINID_NATRON_STILLSORIENT).size());
    const NodePtr orient = nodesOf(PLUGINID_NATRON_STILLSORIENT).front();
    EXPECT_EQ(reads.front(), orient->getInput(0));
    EXPECT_EQ(orient, crop->getInput(0));
    EXPECT_EQ(crop, output->getInput(0));
    KnobBool* setsFormat = dynamic_cast<KnobBool*>(crop->getKnobByName(kStillsCropParamSetsProjectFormat).get());
    ASSERT_TRUE(setsFormat != nullptr);
    EXPECT_FALSE(setsFormat->getValue());
    EXPECT_EQ(0u, nodesOf(PLUGINID_NATRON_WRITE).size());

    const ProjectPtr project = getApp()->getProject();
    Format format;
    project->getProjectDefaultFormat(&format);
    EXPECT_EQ(8, format.width());
    EXPECT_EQ(8, format.height());
    double first = 0., last = 0.;
    project->getFrameRange(&first, &last);
    EXPECT_EQ(1., first);
    EXPECT_EQ(1., last);
    EXPECT_TRUE(project->isFrameRangeLocked());
}

TEST_F(TakeFixture, ChangingTheCropsMarginLeavesTheProjectFormat)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);

    TakeName created;
    ASSERT_EQ(std::string(), createTake(image, "", std::string(), &created));
    ASSERT_TRUE(getApp()->loadProject(created.format()) != nullptr);
    const ProjectPtr project = getApp()->getProject();
    Format format;
    project->getProjectDefaultFormat(&format);
    ASSERT_EQ(8, format.width());
    ASSERT_EQ(8, format.height());

    ASSERT_EQ(1u, nodesOf(PLUGINID_NATRON_STILLSCROP).size());
    const NodePtr crop = nodesOf(PLUGINID_NATRON_STILLSCROP).front();
    KnobChoice* aspect = dynamic_cast<KnobChoice*>(crop->getKnobByName(kStillsCropParamAspect).get());
    ASSERT_TRUE(aspect != nullptr);
    aspect->setValueFromID("free", 0);
    KnobDouble* marginLeft = dynamic_cast<KnobDouble*>(crop->getKnobByName(kStillsCropParamMarginLeft).get());
    ASSERT_TRUE(marginLeft != nullptr);
    marginLeft->setValue(25.);

    project->getProjectDefaultFormat(&format);
    EXPECT_EQ(8, format.width());
    EXPECT_EQ(8, format.height());
}

TEST_F(TakeFixture, ATakeWhoseImageIsMissingKeepsItsFormat)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);

    TakeName created;
    ASSERT_EQ(std::string(), createTake(image, "", std::string(), &created));
    ASSERT_TRUE(getApp()->loadProject(created.format()) != nullptr);
    const QString folder = dir.path() + QString::fromUtf8("/");
    const QString file = QString::fromStdString(std::filesystem::path(created.format()).filename().string());
    {
        ASSERT_EQ(1u, nodesOf(PLUGINID_NATRON_STILLSCROP).size());
        const NodePtr crop = nodesOf(PLUGINID_NATRON_STILLSCROP).front();
        dynamic_cast<KnobChoice*>(crop->getKnobByName(kStillsCropParamAspect).get())->setValueFromID("free", 0);
        dynamic_cast<KnobDouble*>(crop->getKnobByName(kStillsCropParamMarginLeft).get())->setValue(25.);
    }
    QString saved;
    ASSERT_TRUE(getApp()->getProject()->saveProject(folder, file, &saved));
    ASSERT_TRUE(std::filesystem::remove(image));

    for (int i = 0; i < 2; ++i) {
        ASSERT_TRUE(getApp()->loadProject(created.format()) != nullptr);
        QCoreApplication::processEvents();
        Format format;
        getApp()->getProject()->getProjectDefaultFormat(&format);
        EXPECT_EQ(8, format.width()) << "load " << i;
        EXPECT_EQ(8, format.height()) << "load " << i;
        ASSERT_TRUE(getApp()->getProject()->saveProject(folder, file, &saved));
    }
}

TEST_F(TakeFixture, ATakeFollowsTheSizeOfItsReadsFile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);
    const std::string larger = writeLargerImage(dir);

    TakeName created;
    ASSERT_EQ(std::string(), createTake(image, "", std::string(), &created));
    ASSERT_TRUE(getApp()->loadProject(created.format()) != nullptr);
    ASSERT_EQ(1u, readers().size());
    ASSERT_EQ(1u, nodesOf(PLUGINID_NATRON_STILLSCROP).size());

    dynamic_cast<KnobFile*>(readers().front()->getKnobByName(kOfxImageEffectFileParamName).get())->setValue(larger);
    const QString folder = dir.path() + QString::fromUtf8("/");
    const QString file = QString::fromStdString(std::filesystem::path(created.format()).filename().string());
    QString saved;
    ASSERT_TRUE(getApp()->getProject()->saveProject(folder, file, &saved));

    ASSERT_TRUE(getApp()->loadProject(created.format()) != nullptr);
    QCoreApplication::processEvents();
    Format format;
    getApp()->getProject()->getProjectDefaultFormat(&format);
    EXPECT_EQ(16, format.width());
    EXPECT_EQ(12, format.height());
}

TEST_F(TakeFixture, ATemplateTakeHasItsOwnImagesFormat)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);
    const std::string larger = writeLargerImage(dir);

    TakeName created;
    ASSERT_EQ(std::string(), createTake(image, "", std::string(), &created));
    ASSERT_TRUE(getApp()->loadProject(created.format()) != nullptr);
    ASSERT_EQ(1u, readers().size());
    dynamic_cast<KnobFile*>(readers().front()->getKnobByName(kOfxImageEffectFileParamName).get())->setValue(kPhotoTemplateImagePlaceholder);
    QString saved;
    ASSERT_TRUE(getApp()->getProject()->saveProject(dir.path() + QString::fromUtf8("/"), QString::fromUtf8("template.ntpz"), &saved));
    ASSERT_TRUE(getApp()->resetProject());

    ASSERT_EQ(std::string(), buildTakeGraph(getApp(), larger, dir.path().toStdString() + "/template.ntpz"));
    Format format;
    getApp()->getProject()->getProjectDefaultFormat(&format);
    EXPECT_EQ(16, format.width());
    EXPECT_EQ(12, format.height());
}

TEST_F(TakeFixture, RawTakeBuildsTheDevelopGraph)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = dir.path().toStdString() + "/" + bayerFixture().file;
    std::error_code ec;
    ASSERT_TRUE(std::filesystem::copy_file(bayerFixture().path(), image, ec)) << ec.message();

    TakeName created;
    ASSERT_EQ(std::string(), createTake(image, "", std::string(), &created));
    ASSERT_TRUE(getApp()->loadProject(created.format()) != nullptr);

    const char* const singles[] = {
        PLUGINID_NATRON_RAWPREPARE,
        PLUGINID_NATRON_RAWTEMPERATURE,
        PLUGINID_NATRON_RAWHIGHLIGHTS,
        PLUGINID_NATRON_RAWDEMOSAIC,
        PLUGINID_NATRON_DENOISEPROFILED,
        PLUGINID_NATRON_RAWNEURALDENOISE,
        PLUGINID_NATRON_SWITCH,
        PLUGINID_NATRON_RAWINPUTCOLOR,
        PLUGINID_NATRON_RAWCOLORCALIBRATION,
        PLUGINID_NATRON_WRITE,
        PLUGINID_NATRON_STILLSCROP,
        PLUGINID_NATRON_STILLSORIENT,
        PLUGINID_NATRON_RENDEROUTPUT,
        PLUGINID_NATRON_VIEWER,
    };
    for (const char* id : singles) {
        ASSERT_EQ(1u, nodesOf(id).size()) << id;
    }
    const NodesList reads = readers();
    ASSERT_EQ(1u, reads.size());
    const NodePtr read = reads.front();
    EXPECT_EQ(image, readerFile(read));

    const NodePtr prepare = nodesOf(PLUGINID_NATRON_RAWPREPARE).front();
    const NodePtr temperature = nodesOf(PLUGINID_NATRON_RAWTEMPERATURE).front();
    const NodePtr highlights = nodesOf(PLUGINID_NATRON_RAWHIGHLIGHTS).front();
    const NodePtr demosaic = nodesOf(PLUGINID_NATRON_RAWDEMOSAIC).front();
    const NodePtr profiled = nodesOf(PLUGINID_NATRON_DENOISEPROFILED).front();
    const NodePtr neural = nodesOf(PLUGINID_NATRON_RAWNEURALDENOISE).front();
    const NodePtr denoise = nodesOf(PLUGINID_NATRON_SWITCH).front();
    const NodePtr inputColor = nodesOf(PLUGINID_NATRON_RAWINPUTCOLOR).front();
    const NodePtr calibration = nodesOf(PLUGINID_NATRON_RAWCOLORCALIBRATION).front();
    const NodePtr bake = nodesOf(PLUGINID_NATRON_WRITE).front();
    const NodePtr crop = nodesOf(PLUGINID_NATRON_STILLSCROP).front();
    const NodePtr orient = nodesOf(PLUGINID_NATRON_STILLSORIENT).front();
    const NodePtr output = nodesOf(PLUGINID_NATRON_RENDEROUTPUT).front();
    const NodePtr viewer = nodesOf(PLUGINID_NATRON_VIEWER).front();

    EXPECT_EQ(read, prepare->getInput(0));
    EXPECT_EQ(prepare, temperature->getInput(0));
    EXPECT_EQ(temperature, highlights->getInput(0));
    EXPECT_EQ(highlights, demosaic->getInput(0));
    EXPECT_EQ(demosaic, profiled->getInput(0));
    EXPECT_EQ(highlights, neural->getInput(0));
    EXPECT_EQ(demosaic, denoise->getInput(0));
    EXPECT_EQ(profiled, denoise->getInput(1));
    EXPECT_EQ(neural, denoise->getInput(2));
    EXPECT_EQ(denoise, inputColor->getInput(0));
    EXPECT_EQ(inputColor, calibration->getInput(0));
    EXPECT_EQ(calibration, orient->getInput(0));
    EXPECT_EQ(orient, bake->getInput(0));
    EXPECT_EQ(bake, crop->getInput(0));
    EXPECT_EQ(crop, output->getInput(0));
    EXPECT_EQ(output, viewer->getInput(0));

    EXPECT_NE(std::string("crop"), crop->getScriptName());
    KnobBool* setsFormat = dynamic_cast<KnobBool*>(crop->getKnobByName(kStillsCropParamSetsProjectFormat).get());
    ASSERT_TRUE(setsFormat != nullptr);
    EXPECT_FALSE(setsFormat->getValue());

    EXPECT_NE(std::string("denoise"), denoise->getScriptName());
    KnobInt* which = dynamic_cast<KnobInt*>(denoise->getKnobByName(kSwitchParamWhich).get());
    ASSERT_TRUE(which != nullptr);
    EXPECT_EQ(0, which->getValue());

    EXPECT_NE(std::string("developBake"), bake->getScriptName());
    KnobBool* readBack = dynamic_cast<KnobBool*>(bake->getKnobByName(kNatronWriteParamReadBack).get());
    ASSERT_TRUE(readBack != nullptr);
    EXPECT_TRUE(readBack->getValue());
    KnobOutputFile* bakeFile = dynamic_cast<KnobOutputFile*>(bake->getKnobByName(kOfxImageEffectFileParamName).get());
    ASSERT_TRUE(bakeFile != nullptr);
    EXPECT_EQ(image + ".v001.develop.exr", bakeFile->getValue());
    EXPECT_TRUE(isBakeWrite(bake));
    const std::pair<const char*, const char*> choices[] = {
        { kNatronWriteParamBitDepth, "16f" },
        { kNatronWriteParamCompression, "zip" },
    };
    for (const std::pair<const char*, const char*>& choice : choices) {
        KnobChoice* knob = dynamic_cast<KnobChoice*>(bake->getKnobByName(choice.first).get());
        ASSERT_TRUE(knob != nullptr) << choice.first;
        EXPECT_EQ(std::string(choice.second), knob->getActiveEntry().id) << choice.first;
    }
    KnobChoice* colorspace = dynamic_cast<KnobChoice*>(bake->getKnobByName(kNatronWriteParamColorspace).get());
    ASSERT_TRUE(colorspace != nullptr);
    EXPECT_EQ(getApp()->getProject()->getWorkingColorSpace(), colorspace->getActiveEntry().id);

    std::set<std::pair<double, double>> positions;
    const NodesList nodes = projectNodes();
    for (const NodePtr& node : nodes) {
        double x = 0., y = 0.;
        node->getPosition(&x, &y);
        positions.insert(std::make_pair(x, y));
    }
    EXPECT_EQ(nodes.size(), positions.size());
}

TEST_F(TakeFixture, RawTakeProjectIsOneFrameAtThePreparedFormat)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = dir.path().toStdString() + "/" + bayerFixture().file;
    std::error_code ec;
    ASSERT_TRUE(std::filesystem::copy_file(bayerFixture().path(), image, ec)) << ec.message();

    TakeName created;
    ASSERT_EQ(std::string(), createTake(image, "", std::string(), &created));
    ASSERT_TRUE(getApp()->loadProject(created.format()) != nullptr);

    const NodesList prepares = nodesOf(PLUGINID_NATRON_RAWPREPARE);
    ASSERT_EQ(1u, prepares.size());
    const NodesList reads = readers();
    ASSERT_EQ(1u, reads.size());
    const NodeMetadataConstPtr prepared = prepares.front()->getEffectInstance()->getMetadata(1., ViewIdx(0));
    const NodeMetadataConstPtr sensor = reads.front()->getEffectInstance()->getMetadata(1., ViewIdx(0));
    ASSERT_TRUE(prepared != nullptr);
    ASSERT_TRUE(sensor != nullptr);
    EXPECT_FALSE(prepared->getOutputFormat() == sensor->getOutputFormat()) << "the fixture's prepared format is cropped";

    const ProjectPtr project = getApp()->getProject();
    Format format;
    project->getProjectDefaultFormat(&format);
    EXPECT_EQ(prepared->getOutputFormat().x1, format.x1);
    EXPECT_EQ(prepared->getOutputFormat().y1, format.y1);
    EXPECT_EQ(prepared->getOutputFormat().x2, format.x2);
    EXPECT_EQ(prepared->getOutputFormat().y2, format.y2);
    EXPECT_EQ(prepared->getPixelAspectRatio(-1), format.getPixelAspectRatio());
    double first = 0., last = 0.;
    project->getFrameRange(&first, &last);
    EXPECT_EQ(1., first);
    EXPECT_EQ(1., last);
    EXPECT_TRUE(project->isFrameRangeLocked());
}

TEST_F(TakeFixture, ARenderedBakeIsReadBackWhileTheDevelopMatches)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = copyRawFixture(dir);
    TakeName created;
    ASSERT_EQ(std::string(), createTake(image, "", std::string(), &created));
    ASSERT_TRUE(getApp()->loadProject(created.format()) != nullptr);
    const std::string bakeFile = image + ".v001.develop.exr";
    ASSERT_EQ(bakeFile, bakeFileIn(getApp()));
    ASSERT_FALSE(std::filesystem::exists(bakeFile));

    {
        const NodesList writes = nodesOf(PLUGINID_NATRON_WRITE);
        ASSERT_EQ(1u, writes.size());
        NativeWrite* bake = dynamic_cast<NativeWrite*>(writes.front()->getEffectInstance().get());
        ASSERT_TRUE(bake != nullptr);
        std::list<AppInstance::RenderWork> works;
        works.push_back(AppInstance::RenderWork(bake, 1, 1, 1, false));
        getApp()->startWritersRendering(eRenderModeBlocking, works);
        ASSERT_TRUE(std::filesystem::exists(bakeFile));
        OIIO::ImageInput::unique_ptr in = OIIO::ImageInput::open(bakeFile);
        ASSERT_TRUE(bool(in));
        EXPECT_EQ(NativeWrite::outputHashText(bake->getOutputContentHash()), in->spec().get_string_attribute(kNatronWriteOutputHashAttribute));
    }

    ASSERT_TRUE(getApp()->loadProject(created.format()) != nullptr);
    const NodesList writes = nodesOf(PLUGINID_NATRON_WRITE);
    ASSERT_EQ(1u, writes.size());
    const NativeWrite* bake = dynamic_cast<NativeWrite*>(writes.front()->getEffectInstance().get());
    ASSERT_TRUE(bake != nullptr);
    EXPECT_FALSE(bake->outputFollowsLayerKnob(1., ViewIdx(0))) << "the reloaded take reads its bake back";

    const NodesList switches = nodesOf(PLUGINID_NATRON_SWITCH);
    ASSERT_EQ(1u, switches.size());
    KnobInt* which = dynamic_cast<KnobInt*>(switches.front()->getKnobByName(kSwitchParamWhich).get());
    ASSERT_TRUE(which != nullptr);
    which->setValue(1, ViewSpec::all(), 0);
    EXPECT_TRUE(bake->outputFollowsLayerKnob(1., ViewIdx(0))) << "another denoise passes the live develop";
    which->setValue(0, ViewSpec::all(), 0);
    EXPECT_FALSE(bake->outputFollowsLayerKnob(1., ViewIdx(0))) << "the develop the bake was made from finds it again";
}

TEST_F(TakeFixture, RepointBakeWritesMovesOnlyTheBakeWrites)
{
    const ProjectPtr project = getApp()->getProject();
    const auto makeWrite = [&](const std::string& file, bool readBack) {
        CreateNodeArgs args(PLUGINID_NATRON_WRITE, project);
        args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        NodePtr write = getApp()->createNode(args);
        EXPECT_TRUE(write != nullptr);
        if (!write) {
            return write;
        }
        write->setOutputFilesForWriter(file);
        KnobBool* knob = dynamic_cast<KnobBool*>(write->getKnobByName(kNatronWriteParamReadBack).get());
        EXPECT_TRUE(knob != nullptr);
        if (knob) {
            knob->setValue(readBack);
        }

        return write;
    };
    const NodePtr bake = makeWrite("/old/IMG_0001.CR2.v001.develop.exr", true);
    const NodePtr plate = makeWrite("/old/plate.exr", true);
    const NodePtr unread = makeWrite("/old/IMG_0001.CR2.v001.develop.exr", false);
    const NodePtr unreadPlate = makeWrite("/old/plate.exr", false);
    ASSERT_TRUE(bake && plate && unread && unreadPlate);
    EXPECT_TRUE(isBakeWrite(bake));
    EXPECT_FALSE(isBakeWrite(plate));
    EXPECT_TRUE(isBakeWrite(unread));
    EXPECT_FALSE(isBakeWrite(unreadPlate));

    repointBakeWrites(project, make("/new/IMG_0001.CR2", "bw", 2));

    EXPECT_EQ("/new/IMG_0001.CR2.bw.v002.develop.exr", writeFileOf(bake));
    EXPECT_EQ("/old/plate.exr", writeFileOf(plate));
    EXPECT_EQ("/new/IMG_0001.CR2.bw.v002.develop.exr", writeFileOf(unread));
    EXPECT_EQ("/old/plate.exr", writeFileOf(unreadPlate));
}

TEST(PhotoTakesName, RepointedBakeFileKeepsTheWritesOwnTag)
{
    const TakeName warm = make("/new/IMG_0001.CR2", "warm", 2);
    EXPECT_EQ("/new/IMG_0001.CR2.warm.v002.develop.exr", repointedBakeFile("/old/IMG_0001.CR2.v001.develop.exr", warm));
    EXPECT_EQ("/new/IMG_0001.CR2.warm.v002.graded.develop.exr", repointedBakeFile("/old/IMG_0001.CR2.bw.v001.graded.develop.exr", warm));
    EXPECT_EQ("/new/IMG_0001.CR2.warm.v002.a.b.develop.exr", repointedBakeFile("/old/shot.v001.exr.v003.a.b.develop.exr", warm));
    EXPECT_EQ("/new/IMG_0001.CR2.warm.v002.v2.develop.exr", repointedBakeFile("/old/a.v001.v2.develop.exr", warm));
    EXPECT_EQ("/new/IMG_0001.CR2.warm.v002.graded.develop.exr", repointedBakeFile("/template/graded.develop.exr", warm));
    EXPECT_EQ("/new/IMG_0001.CR2.warm.v002.develop.exr", repointedBakeFile("/template/.develop.exr", warm));
    EXPECT_EQ("/new/IMG_0001.CR2.warm.v002.develop.exr", repointedBakeFile("/old/plate.exr", warm));

    const TakeName back = make("/new/IMG_0001.CR2", "", 1);
    EXPECT_EQ("/new/IMG_0001.CR2.v001.develop.exr", repointedBakeFile("/new/IMG_0001.CR2.v1000000000.develop.exr", back));
    EXPECT_EQ("/new/IMG_0001.CR2.v001.graded.develop.exr", repointedBakeFile("/new/IMG_0001.CR2.v1000000000.graded.develop.exr", back));
    EXPECT_EQ("/new/IMG_0001.CR2.v1000000000.develop.exr", repointedBakeFile("/new/IMG_0001.CR2.v001.develop.exr", make("/new/IMG_0001.CR2", "", 1000000000)));
}

TEST_F(TakeFixture, TwoBakeWritesOfATakeKeepTheirOwnFiles)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);
    TakeName first;
    ASSERT_EQ(std::string(), createTake(image, "", std::string(), &first));
    AppInstancePtr opened;
    ASSERT_EQ(std::string(), openTake(getApp(), first, &opened));
    ASSERT_TRUE(opened != nullptr);
    const NodePtr bake = addWrite(opened, image + ".v001.develop.exr");
    const NodePtr graded = addWrite(opened, image + ".v001.graded.develop.exr");
    ASSERT_TRUE(bake && graded);

    ASSERT_EQ(std::string(), versionUpTake(opened));
    EXPECT_EQ(image + ".v002.develop.exr", writeFileOf(bake));
    EXPECT_EQ(image + ".v002.graded.develop.exr", writeFileOf(graded));

    ASSERT_EQ(std::string(), saveAsTake(opened, "warm"));
    EXPECT_EQ(image + ".warm.v001.develop.exr", writeFileOf(bake));
    EXPECT_EQ(image + ".warm.v001.graded.develop.exr", writeFileOf(graded));
}

TEST_F(TakeFixture, CreateTakeRefusesAnExistingTakeAndBadNames)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);

    EXPECT_NE(std::string(), createTake(image, "v001", std::string()));
    EXPECT_NE(std::string(), createTake(image, "a.b", std::string()));
    EXPECT_FALSE(std::filesystem::exists(image + ".v001.ntpz"));
    EXPECT_NE(std::string(), createTake(dir.path().toStdString() + "/none.png", "", std::string()));

    ASSERT_EQ(std::string(), createTake(image, "bw", std::string()));
    EXPECT_TRUE(std::filesystem::exists(image + ".bw.v001.ntpz"));
    EXPECT_NE(std::string(), createTake(image, "bw", std::string()));
}

TEST_F(TakeFixture, CreateTakeFromTemplateRepointsThePlaceholderRead)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);

    {
        ProjectPtr project = getApp()->getProject();
        CreateNodeArgs readArgs(PLUGINID_NATRON_READ, project);
        NodePtr read = getApp()->createNode(readArgs);
        CreateNodeArgs outArgs(PLUGINID_NATRON_RENDEROUTPUT, project);
        NodePtr output = getApp()->createNode(outArgs);
        dynamic_cast<KnobString*>(output->getKnobByName("purpose").get())->setValue("web");
        ASSERT_TRUE(read && output && output->connectInput(read, 0));
        QString saved;
        ASSERT_TRUE(project->saveProject(QString::fromStdString(dir.path().toStdString() + "/"), QString::fromUtf8("template.ntpz"), &saved));
    }

    TakeName created;
    ASSERT_EQ(std::string(), createTake(image, "bw", dir.path().toStdString() + "/template.ntpz", &created));
    EXPECT_EQ(image + ".bw.v001.ntpz", created.format());

    ASSERT_TRUE(getApp()->loadProject(created.format()) != nullptr);
    const NodesList reads = readers();
    ASSERT_EQ(1u, reads.size());
    EXPECT_EQ(image, readerFile(reads.front()));
    const NodesList outputs = nodesOf(PLUGINID_NATRON_RENDEROUTPUT);
    ASSERT_EQ(1u, outputs.size());
    EXPECT_EQ(std::string("web"), dynamic_cast<KnobString*>(outputs.front()->getKnobByName("purpose").get())->getValue());
    EXPECT_EQ(0u, nodesOf(PLUGINID_NATRON_VIEWER).size());
}

TEST_F(TakeFixture, CreateTakeFromABakedTakeTemplateRepointsItsBakeWrite)
{
    QTemporaryDir dirA;
    QTemporaryDir dirB;
    ASSERT_TRUE(dirA.isValid() && dirB.isValid());
    const std::string imageA = copyRawFixture(dirA);
    const std::string imageB = copyRawFixture(dirB);
    const std::string templatePath = saveRawTakeTemplate(dirA, imageA);
    ASSERT_NE(std::string(), templatePath);

    TakeName created;
    ASSERT_EQ(std::string(), createTake(imageB, "bw", templatePath, &created));
    EXPECT_EQ(imageB + ".bw.v001.ntpz", created.format());
    ASSERT_TRUE(getApp()->loadProject(created.format()) != nullptr);
    const NodesList reads = readers();
    ASSERT_EQ(1u, reads.size());
    EXPECT_EQ(imageB, readerFile(reads.front()));
    EXPECT_EQ(imageB + ".bw.v001.develop.exr", bakeFileIn(getApp()));
}

TEST_F(TakeFixture, TakeGraphFromABakedTakeTemplateNeverNamesTheTemplatesBake)
{
    QTemporaryDir dirA;
    QTemporaryDir dirB;
    ASSERT_TRUE(dirA.isValid() && dirB.isValid());
    const std::string imageA = copyRawFixture(dirA);
    const std::string imageB = copyRawFixture(dirB);
    const std::string templatePath = saveRawTakeTemplate(dirA, imageA);
    ASSERT_NE(std::string(), templatePath);

    ASSERT_EQ(std::string(), buildTakeGraph(getApp(), imageB, templatePath));
    const NodesList reads = readers();
    ASSERT_EQ(1u, reads.size());
    EXPECT_EQ(imageB, readerFile(reads.front()));
    EXPECT_EQ(imageB + ".v001.develop.exr", bakeFileIn(getApp()));
}

TEST_F(TakeFixture, OpenVersionUpAndSaveAsTake)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);
    ASSERT_EQ(std::string(), createTake(image, "", std::string()));

    TakeName current;
    EXPECT_FALSE(getApp()->getCurrentTake(&current));

    TakeName mainTake;
    ASSERT_TRUE(catalogTakeName(image, "", 1, &mainTake));
    AppInstancePtr opened;
    ASSERT_EQ(std::string(), openTake(getApp(), mainTake, &opened));
    ASSERT_TRUE(opened != nullptr);
    ASSERT_TRUE(opened->getCurrentTake(&current));
    EXPECT_EQ("", current.take);
    EXPECT_EQ(1, current.version);

    TakeName saved;
    ASSERT_EQ(std::string(), versionUpTake(opened, &saved));
    EXPECT_EQ(image + ".v002.ntpz", saved.format());
    EXPECT_TRUE(std::filesystem::exists(image + ".v002.ntpz"));
    ASSERT_TRUE(opened->getCurrentTake(&current));
    EXPECT_EQ(2, current.version);

    touch(image + ".v003.ntpz");
    ASSERT_EQ(std::string(), versionUpTake(opened, &saved));
    EXPECT_EQ(4, saved.version);
    EXPECT_TRUE(std::filesystem::exists(image + ".v004.ntpz"));

    EXPECT_NE(std::string(), saveAsTake(opened, "v002"));
    EXPECT_NE(std::string(), saveAsTake(opened, ""));
    ASSERT_EQ(std::string(), saveAsTake(opened, "bw", &saved));
    EXPECT_EQ(image + ".bw.v001.ntpz", saved.format());
    EXPECT_TRUE(std::filesystem::exists(image + ".bw.v001.ntpz"));
    ASSERT_TRUE(opened->getCurrentTake(&current));
    EXPECT_EQ("bw", current.take);
    EXPECT_EQ(1, current.version);
    EXPECT_NE(std::string(), saveAsTake(opened, "bw"));

    ASSERT_EQ(std::string(), saveTake(opened));
    EXPECT_FALSE(std::filesystem::exists(image + ".bw.v002.ntpz"));

    TakeName fourth;
    ASSERT_TRUE(catalogTakeName(image, "", 4, &fourth));
    AppInstancePtr reopened;
    ASSERT_EQ(std::string(), openTake(getApp(), fourth, &reopened));
    ASSERT_TRUE(reopened->getCurrentTake(&current));
    EXPECT_EQ(4, current.version);
}

TEST_F(TakeFixture, NewTakeNamesRepointTheBakeWrite)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = copyRawFixture(dir);

    TakeName created;
    ASSERT_EQ(std::string(), createTake(image, "bw", std::string(), &created));
    ASSERT_TRUE(getApp()->loadProject(created.format()) != nullptr);
    EXPECT_EQ(image + ".bw.v001.develop.exr", bakeFileIn(getApp()));

    AppInstancePtr opened;
    ASSERT_EQ(std::string(), openTake(getApp(), created, &opened));
    ASSERT_TRUE(opened != nullptr);
    TakeName saved;
    ASSERT_EQ(std::string(), versionUpTake(opened, &saved));
    EXPECT_EQ(image + ".bw.v002.ntpz", saved.format());
    EXPECT_EQ(image + ".bw.v002.develop.exr", bakeFileIn(opened));

    ASSERT_EQ(std::string(), saveAsTake(opened, "warm", &saved));
    EXPECT_EQ(image + ".warm.v001.ntpz", saved.format());
    EXPECT_EQ(image + ".warm.v001.develop.exr", bakeFileIn(opened));

    ASSERT_EQ(std::string(), saveTake(opened));
    EXPECT_EQ(image + ".warm.v001.develop.exr", bakeFileIn(opened));
    EXPECT_NE(std::string(), saveAsTake(opened, "bw"));
    EXPECT_EQ(image + ".warm.v001.develop.exr", bakeFileIn(opened));

    const AppInstancePtr second = getApp()->loadProject(image + ".bw.v002.ntpz");
    ASSERT_TRUE(second != nullptr);
    EXPECT_EQ(image + ".bw.v002.develop.exr", bakeFileIn(second));
    const AppInstancePtr warm = getApp()->loadProject(image + ".warm.v001.ntpz");
    ASSERT_TRUE(warm != nullptr);
    EXPECT_EQ(image + ".warm.v001.develop.exr", bakeFileIn(warm));
    const AppInstancePtr first = getApp()->loadProject(created.format());
    ASSERT_TRUE(first != nullptr);
    EXPECT_EQ(image + ".bw.v001.develop.exr", bakeFileIn(first));
}

TEST_F(TakeFixture, SavingANewVersionNeverReplacesAFileThatAppearedMeanwhile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);
    TakeName first;
    ASSERT_EQ(std::string(), createTake(image, "", std::string(), &first));
    EXPECT_NE(std::string(), createTake(image, "", std::string()));

    const std::string target = image + ".v002.ntpz";
    touch(target);
    QString saved;
    bool exists = false;
    EXPECT_FALSE(getApp()->getProject()->saveNewProject(QString::fromStdString(dir.path().toStdString() + "/"), QString::fromStdString(std::filesystem::path(target).filename().string()), &saved, &exists));
    EXPECT_TRUE(exists);
    EXPECT_EQ(1u, std::filesystem::file_size(target));

    const AppInstancePtr opened = getApp()->loadProject(first.format());
    ASSERT_TRUE(opened != nullptr);
    opened->setCurrentTake(first);
    TakeName next;
    ASSERT_EQ(std::string(), versionUpTake(opened, &next));
    EXPECT_EQ(3, next.version);
    EXPECT_EQ(1u, std::filesystem::file_size(target));
}

TEST_F(TakeFixture, ASaveThatWritesNoFilePointsTheBakeWritesBack)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    // The new take files are one byte past the 255-byte file name limit, so their saves fail
    // with nothing at the target, whatever the user's permissions; the open take's file fits.
    const std::string image = dir.path().toStdString() + "/" + std::string(235, 'a') + ".png";
    QImage pixels(8, 8, QImage::Format_RGB32);
    pixels.fill(Qt::gray);
    ASSERT_TRUE(pixels.save(QString::fromStdString(image)));
    TakeName first;
    ASSERT_EQ(std::string(), createTake(image, "", std::string(), &first));
    AppInstancePtr opened;
    ASSERT_EQ(std::string(), openTake(getApp(), first, &opened));
    ASSERT_TRUE(opened != nullptr);
    const NodePtr bake = addWrite(opened, image + ".v001.develop.exr");
    const NodePtr graded = addWrite(opened, image + ".v001.graded.develop.exr");
    ASSERT_TRUE(bake && graded);
    touch(image + ".v999999999.ntpz");

    TakeName current;
    EXPECT_NE(std::string(), versionUpTake(opened));
    ASSERT_TRUE(opened->getCurrentTake(&current));
    EXPECT_EQ(first.format(), current.format());
    EXPECT_EQ(image + ".v001.develop.exr", writeFileOf(bake));
    EXPECT_EQ(image + ".v001.graded.develop.exr", writeFileOf(graded));

    EXPECT_NE(std::string(), saveAsTake(opened, "longtake"));
    ASSERT_TRUE(opened->getCurrentTake(&current));
    EXPECT_EQ(first.format(), current.format());
    EXPECT_EQ(image + ".v001.develop.exr", writeFileOf(bake));
    EXPECT_EQ(image + ".v001.graded.develop.exr", writeFileOf(graded));
}

TEST_F(TakeFixture, ASavedTakeWhoseRecordFailsKeepsItsBakeWrite)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);
    const std::string folder = std::filesystem::canonical(dir.path().toStdString()).string();
    const std::string catalogPath = folder + "/lib" + PhotoCatalog::extension();

    std::shared_ptr<PhotoCatalog> catalog(new PhotoCatalog);
    ASSERT_EQ(std::string(), catalog->create(catalogPath));
    {
        PhotoCatalog::ImageWriter writer(*catalog);
        ASSERT_EQ(std::string(), writer.error());
        PhotoCatalog::ImageRecord record;
        record.folder = folder;
        record.filename = "IMG_0001.png";
        bool inserted = false;
        ASSERT_EQ(std::string(), writer.begin());
        ASSERT_EQ(std::string(), writer.insert(record, &inserted));
        ASSERT_EQ(std::string(), writer.commit());
        ASSERT_TRUE(inserted);
    }
    std::int64_t imageId = 0;
    ASSERT_EQ(std::string(), catalog->imageIdForPath(folder + "/IMG_0001.png", &imageId));
    ASSERT_TRUE(imageId != 0);
    ASSERT_EQ(std::string(), createTake(*catalog, imageId, "", std::string(), nullptr));
    ASSERT_EQ(std::string(), catalog->close());
    sqlExec(catalogPath, "CREATE TRIGGER refuseTakeInsert BEFORE INSERT ON takes BEGIN SELECT RAISE(ABORT, 'take records refused'); END");
    sqlExec(catalogPath, "CREATE TRIGGER refuseTakeUpdate BEFORE UPDATE ON takes BEGIN SELECT RAISE(ABORT, 'take records refused'); END");
    ASSERT_EQ(std::string(), catalog->open(catalogPath));
    getApp()->setPhotoCatalog(catalog);

    TakeName mainTake;
    ASSERT_TRUE(catalogTakeName(image, "", 1, &mainTake));
    AppInstancePtr opened;
    ASSERT_EQ(std::string(), openTake(getApp(), mainTake, &opened));
    ASSERT_TRUE(opened != nullptr);
    ASSERT_TRUE(addWrite(opened, image + ".v001.develop.exr") != nullptr);

    TakeName current;
    EXPECT_NE(std::string(), versionUpTake(opened));
    EXPECT_TRUE(std::filesystem::exists(image + ".v002.ntpz"));
    ASSERT_TRUE(opened->getCurrentTake(&current));
    EXPECT_EQ(2, current.version);
    EXPECT_EQ(image + ".v002.develop.exr", bakeFileIn(opened));

    EXPECT_NE(std::string(), saveAsTake(opened, "bw"));
    EXPECT_TRUE(std::filesystem::exists(image + ".bw.v001.ntpz"));
    ASSERT_TRUE(opened->getCurrentTake(&current));
    EXPECT_EQ("bw", current.take);
    EXPECT_EQ(image + ".bw.v001.develop.exr", bakeFileIn(opened));

    getApp()->setPhotoCatalog(std::shared_ptr<PhotoCatalog>());
    ASSERT_EQ(std::string(), catalog->close());
}

TEST_F(TakeFixture, ScratchInstanceLeavesTheAppVariableAlone)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);
    std::string error;
    const std::string probe = "appBefore = ('app' in globals()) and app.getAppID()\n";
    ASSERT_TRUE(NATRON_NAMESPACE::NATRON_PYTHON_NAMESPACE::interpretPythonScript(probe, &error, 0)) << error;

    ASSERT_EQ(std::string(), createTake(image, "", std::string()));

    const std::string check = "assert (('app' in globals()) and app.getAppID()) == appBefore\n";
    EXPECT_TRUE(NATRON_NAMESPACE::NATRON_PYTHON_NAMESPACE::interpretPythonScript(check, &error, 0)) << error;
}

TEST_F(TakeFixture, TakeIsRecognisedFromItsFileNameAndImage)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = dir.path().toStdString() + "/a.b.png";
    QImage pixels(8, 8, QImage::Format_RGB32);
    pixels.save(QString::fromStdString(image));
    ASSERT_EQ(std::string(), createTake(image, "bw", std::string()));

    ASSERT_TRUE(getApp()->loadProject(image + ".bw.v001.ntpz") != nullptr);
    TakeName current;
    ASSERT_TRUE(getApp()->getCurrentTake(&current));
    EXPECT_EQ(image, current.imagePath);
    EXPECT_EQ("bw", current.take);
    EXPECT_EQ(1, current.version);

    TakeName parsed;
    EXPECT_FALSE(parseTakeProjectFile(dir.path().toStdString() + "/none.png.v001.ntpz", &parsed));
}

TEST_F(TakeFixture, TakeSavesKeepTheCatalogInStep)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);
    const std::string folder = std::filesystem::canonical(dir.path().toStdString()).string();
    const std::string catalogPath = folder + "/lib" + PhotoCatalog::extension();

    std::shared_ptr<PhotoCatalog> catalog(new PhotoCatalog);
    ASSERT_EQ(std::string(), catalog->create(catalogPath));
    {
        PhotoCatalog::ImageWriter writer(*catalog);
        ASSERT_EQ(std::string(), writer.error());
        PhotoCatalog::ImageRecord record;
        record.folder = folder;
        record.filename = "IMG_0001.png";
        bool inserted = false;
        ASSERT_EQ(std::string(), writer.begin());
        ASSERT_EQ(std::string(), writer.insert(record, &inserted));
        ASSERT_EQ(std::string(), writer.commit());
        ASSERT_TRUE(inserted);
    }
    std::int64_t imageId = 0;
    ASSERT_EQ(std::string(), catalog->imageIdForPath(folder + "/IMG_0001.png", &imageId));
    ASSERT_TRUE(imageId != 0);

    ASSERT_EQ(std::string(), createTake(*catalog, imageId, "", std::string(), nullptr));
    ASSERT_EQ(std::string(), catalog->close());
    sqlExec(catalogPath, "INSERT INTO thumbnails (image_id, take_id, long_edge, data) SELECT image_id, id, 256, x'00' FROM takes WHERE name = ''");
    ASSERT_EQ(std::string(), catalog->open(catalogPath));
    EXPECT_EQ(std::string(), catalog->setTakeLatestVersion(imageId, "", 1));

    TakeName mainTake;
    ASSERT_TRUE(catalogTakeName(image, "", 1, &mainTake));
    AppInstancePtr opened;
    getApp()->setPhotoCatalog(catalog);
    ASSERT_EQ(std::string(), openTake(getApp(), mainTake, &opened));
    TakeName saved;
    ASSERT_EQ(std::string(), versionUpTake(opened, &saved));
    ASSERT_EQ(std::string(), saveAsTake(opened, "bw", &saved));
    ASSERT_EQ(std::string(), catalog->close());

    EXPECT_EQ(std::vector<std::string>({ "|2", "bw|1" }), sqlRows(catalogPath, "SELECT name, latest_version FROM takes ORDER BY name"));
    EXPECT_EQ(std::vector<std::string>({ "0" }), sqlRows(catalogPath, "SELECT count(*) FROM thumbnails"));
    getApp()->setPhotoCatalog(std::shared_ptr<PhotoCatalog>());
}

TEST_F(TakeFixture, ARescanAfterTakeSavesChangesNothing)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);
    const std::string folder = std::filesystem::canonical(dir.path().toStdString()).string();
    const std::string catalogPath = folder + "/lib" + PhotoCatalog::extension();

    std::shared_ptr<PhotoCatalog> catalog(new PhotoCatalog);
    ASSERT_EQ(std::string(), catalog->create(catalogPath));
    {
        PhotoCatalog::ImageWriter writer(*catalog);
        ASSERT_EQ(std::string(), writer.error());
        PhotoCatalog::ImageRecord record;
        record.folder = folder;
        record.filename = "IMG_0001.png";
        bool inserted = false;
        ASSERT_EQ(std::string(), writer.begin());
        ASSERT_EQ(std::string(), writer.insert(record, &inserted));
        ASSERT_EQ(std::string(), writer.commit());
        ASSERT_TRUE(inserted);
    }
    std::int64_t imageId = 0;
    ASSERT_EQ(std::string(), catalog->imageIdForPath(folder + "/IMG_0001.png", &imageId));
    ASSERT_TRUE(imageId != 0);
    ASSERT_EQ(std::string(), createTake(*catalog, imageId, "", std::string(), nullptr));

    TakeName mainTake;
    ASSERT_TRUE(catalogTakeName(image, "", 1, &mainTake));
    AppInstancePtr opened;
    getApp()->setPhotoCatalog(catalog);
    ASSERT_EQ(std::string(), openTake(getApp(), mainTake, &opened));
    TakeName saved;
    ASSERT_EQ(std::string(), versionUpTake(opened, &saved));
    ASSERT_EQ(std::string(), saveTake(opened));
    ASSERT_EQ(std::string(), saveAsTake(opened, "bw", &saved));
    ASSERT_EQ(std::string(), catalog->close());
    sqlExec(catalogPath, "INSERT INTO thumbnails (image_id, take_id, long_edge, data) SELECT image_id, id, 256, x'00' FROM takes");
    EXPECT_EQ(std::vector<std::string>({ "2" }), sqlRows(catalogPath, "SELECT count(*) FROM thumbnails"));

    ASSERT_EQ(std::string(), catalog->open(catalogPath));
    PhotoCatalog::RescanResult result;
    ASSERT_EQ(std::string(), catalog->rescan({ folder }, &result));
    EXPECT_EQ(0u, result.takesAdded);
    EXPECT_EQ(0u, result.takesUpdated) << "a take Natron saved is not seen as changed";
    EXPECT_EQ(0u, result.takesRemoved);
    ASSERT_EQ(std::string(), catalog->close());

    EXPECT_EQ(std::vector<std::string>({ "|2", "bw|1" }), sqlRows(catalogPath, "SELECT name, latest_version FROM takes ORDER BY name"));
    EXPECT_EQ(std::vector<std::string>({ "2" }), sqlRows(catalogPath, "SELECT count(*) FROM thumbnails")) << "the rescan kept the stored thumbnails";
    getApp()->setPhotoCatalog(std::shared_ptr<PhotoCatalog>());
}

TEST(PhotoTakesName, BakeFileFollowsTheTakeFile)
{
    EXPECT_EQ("/p/IMG_0001.CR3.v001.develop.exr", bakeFileFor(make("/p/IMG_0001.CR3", "", 1)));
    EXPECT_EQ("/p/IMG_0001.CR3.bw.v003.develop.exr", bakeFileFor(make("/p/IMG_0001.CR3", "bw", 3)));
    EXPECT_EQ("/p/a.v1000.develop.exr", bakeFileFor(make("/p/a", "", 1000)));
    EXPECT_EQ("/p/IMG.0001.final.CR2.warm.v002.develop.exr", bakeFileFor(make("/p/IMG.0001.final.CR2", "warm", 2)));
    EXPECT_EQ(std::string(".develop.exr"), kPhotoBakeSuffix);
}

TEST(PhotoTakesName, CatalogTakeNameUsesTheRecordedVersion)
{
    TakeName name;
    EXPECT_FALSE(catalogTakeName("/p/a.png", "bw", 0, &name));
    EXPECT_EQ(std::string(), name.imagePath);
    ASSERT_TRUE(catalogTakeName("/p/a.png", "bw", 3, &name));
    EXPECT_EQ("/p/a.png.bw.v003.ntpz", name.format());
    ASSERT_TRUE(catalogTakeName("/p/a.png", "", 2, &name));
    EXPECT_EQ("/p/a.png.v002.ntpz", name.format());
    ASSERT_TRUE(catalogTakeName("/p/a.png", "main", 1, &name));
    EXPECT_EQ("/p/a.png.main.v001.ntpz", name.format());
}

TEST_F(TakeFixture, OpenTakeOpensTheVersionAskedFor)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);
    ASSERT_EQ(std::string(), createTake(image, "", std::string()));
    TakeName mainTake;
    ASSERT_TRUE(catalogTakeName(image, "", 1, &mainTake));
    AppInstancePtr opened;
    ASSERT_EQ(std::string(), openTake(getApp(), mainTake, &opened));
    TakeName saved;
    ASSERT_EQ(std::string(), versionUpTake(opened, &saved));
    ASSERT_EQ(2, saved.version);

    TakeName first;
    ASSERT_TRUE(catalogTakeName(image, "", 1, &first));
    AppInstancePtr reopened;
    ASSERT_EQ(std::string(), openTake(opened, first, &reopened));
    TakeName current;
    ASSERT_TRUE(reopened->getCurrentTake(&current));
    EXPECT_EQ(1, current.version);

    TakeName missing;
    ASSERT_TRUE(catalogTakeName(image, "", 7, &missing));
    AppInstancePtr none;
    EXPECT_NE(std::string(), openTake(reopened, missing, &none));
    EXPECT_TRUE(none == nullptr);
    ASSERT_TRUE(reopened->getCurrentTake(&current));
    EXPECT_EQ(1, current.version);
}

TEST_F(TakeFixture, ATakeSavedWhileTheCatalogIsHeldIsRecordedOnceItIsFree)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);
    const std::string folder = std::filesystem::canonical(dir.path().toStdString()).string();
    const std::string catalogPath = folder + "/lib" + PhotoCatalog::extension();

    std::shared_ptr<PhotoCatalog> catalog(new PhotoCatalog);
    ASSERT_EQ(std::string(), catalog->create(catalogPath));
    {
        PhotoCatalog::ImageWriter writer(*catalog);
        ASSERT_EQ(std::string(), writer.error());
        PhotoCatalog::ImageRecord record;
        record.folder = folder;
        record.filename = "IMG_0001.png";
        bool inserted = false;
        ASSERT_EQ(std::string(), writer.begin());
        ASSERT_EQ(std::string(), writer.insert(record, &inserted));
        ASSERT_EQ(std::string(), writer.commit());
        ASSERT_TRUE(inserted);
    }
    std::int64_t imageId = 0;
    ASSERT_EQ(std::string(), catalog->imageIdForPath(folder + "/IMG_0001.png", &imageId));
    ASSERT_TRUE(imageId != 0);
    ASSERT_EQ(std::string(), createTake(*catalog, imageId, "", std::string(), nullptr));

    getApp()->setPhotoCatalog(catalog);
    TakeName mainTake;
    ASSERT_TRUE(catalogTakeName(image, "", 1, &mainTake));
    AppInstancePtr opened;
    ASSERT_EQ(std::string(), openTake(getApp(), mainTake, &opened));
    TakeName saved;
    {
        PhotoCatalog::ImportLease held(*catalog);
        ASSERT_TRUE(held.ok());
        EXPECT_EQ(std::string(), versionUpTake(opened, &saved));
        EXPECT_EQ(2, saved.version);
    }
    EXPECT_TRUE(waitForTakeRecords(10000));
    getApp()->setPhotoCatalog(std::shared_ptr<PhotoCatalog>());
    ASSERT_EQ(std::string(), catalog->close());
    EXPECT_EQ(std::vector<std::string>({ "|2" }), sqlRows(catalogPath, "SELECT name, latest_version FROM takes ORDER BY name"));
}

TEST_F(TakeFixture, SavesQueuedBehindAHeldCatalogNeverMoveTheVersionBack)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string image = writeImage(dir);
    const std::string folder = std::filesystem::canonical(dir.path().toStdString()).string();
    const std::string catalogPath = folder + "/lib" + PhotoCatalog::extension();

    std::shared_ptr<PhotoCatalog> catalog(new PhotoCatalog);
    ASSERT_EQ(std::string(), catalog->create(catalogPath));
    {
        PhotoCatalog::ImageWriter writer(*catalog);
        ASSERT_EQ(std::string(), writer.error());
        PhotoCatalog::ImageRecord record;
        record.folder = folder;
        record.filename = "IMG_0001.png";
        bool inserted = false;
        ASSERT_EQ(std::string(), writer.begin());
        ASSERT_EQ(std::string(), writer.insert(record, &inserted));
        ASSERT_EQ(std::string(), writer.commit());
        ASSERT_TRUE(inserted);
    }
    std::int64_t imageId = 0;
    ASSERT_EQ(std::string(), catalog->imageIdForPath(folder + "/IMG_0001.png", &imageId));
    ASSERT_TRUE(imageId != 0);
    ASSERT_EQ(std::string(), createTake(*catalog, imageId, "", std::string(), nullptr));

    TakeName mainTake;
    ASSERT_TRUE(catalogTakeName(image, "", 1, &mainTake));
    getApp()->setPhotoCatalog(catalog);
    AppInstancePtr opened;
    ASSERT_EQ(std::string(), openTake(getApp(), mainTake, &opened));
    TakeName saved;
    {
        PhotoCatalog::ImportLease held(*catalog);
        ASSERT_TRUE(held.ok());
        EXPECT_EQ(std::string(), versionUpTake(opened, &saved));
        EXPECT_EQ(std::string(), versionUpTake(opened, &saved));
        EXPECT_EQ(3, saved.version);
        EXPECT_EQ(std::string(), recordTakeSaved(opened, mainTake));
    }
    EXPECT_TRUE(waitForTakeRecords(10000));
    EXPECT_EQ(std::string(), catalog->close());
    EXPECT_EQ(std::vector<std::string>({ "|3" }), sqlRows(catalogPath, "SELECT name, latest_version FROM takes ORDER BY name"));

    // A version that reaches the disk after a record was queued is the one that record sets.
    ASSERT_EQ(std::string(), catalog->open(catalogPath));
    {
        PhotoCatalog::ImportLease held(*catalog);
        ASSERT_TRUE(held.ok());
        EXPECT_EQ(std::string(), recordTakeSaved(opened, mainTake));
        touch(image + ".v005.ntpz");
    }
    EXPECT_TRUE(waitForTakeRecords(10000));
    getApp()->setPhotoCatalog(std::shared_ptr<PhotoCatalog>());
    ASSERT_EQ(std::string(), catalog->close());
    EXPECT_EQ(std::vector<std::string>({ "|5" }), sqlRows(catalogPath, "SELECT name, latest_version FROM takes ORDER BY name"));
}

TEST_F(TakeFixture, TheAppLetsGoOfACatalogItsOwnerDrops)
{
    std::shared_ptr<PhotoCatalog> catalog(new PhotoCatalog);
    getApp()->setPhotoCatalog(catalog);
    EXPECT_TRUE(getApp()->getPhotoCatalog() == catalog);
    catalog.reset();
    EXPECT_TRUE(getApp()->getPhotoCatalog() == nullptr);
}

namespace {
class PasteFixture : public TakeFixture {
protected:
    void SetUp() override
    {
        TakeFixture::SetUp();
        ASSERT_TRUE(dir.isValid());
        folder = std::filesystem::canonical(dir.path().toStdString()).string();
        catalogPath = folder + "/lib" + PhotoCatalog::extension();
        catalog.reset(new PhotoCatalog);
        ASSERT_EQ(std::string(), catalog->create(catalogPath));
    }

    void TearDown() override
    {
        catalog.reset();
        TakeFixture::TearDown();
    }

    std::string image(const char* name) const
    {
        return folder + "/" + name;
    }

    std::string writePng(const char* name) const
    {
        QImage pixels(8, 8, QImage::Format_RGB32);
        pixels.fill(Qt::gray);
        pixels.save(QString::fromStdString(image(name)));

        return image(name);
    }

    std::int64_t addImage(const char* name)
    {
        return addImageTo(*catalog, folder, name);
    }

    static std::int64_t addImageTo(PhotoCatalog& to, const std::string& imageFolder, const char* name)
    {
        {
            PhotoCatalog::ImageWriter writer(to);
            EXPECT_EQ(std::string(), writer.error());
            PhotoCatalog::ImageRecord record;
            record.folder = imageFolder;
            record.filename = name;
            bool inserted = false;
            EXPECT_EQ(std::string(), writer.begin());
            EXPECT_EQ(std::string(), writer.insert(record, &inserted));
            EXPECT_EQ(std::string(), writer.commit());
            EXPECT_TRUE(inserted);
        }
        std::int64_t id = 0;
        EXPECT_EQ(std::string(), to.imageIdForPath(imageFolder + "/" + name, &id));
        EXPECT_NE(0, id);

        return id;
    }

    // The source graph: a Read of the source image, a Read of an unrelated overlay and a
    // RenderOutput, saved as the source image's main take.
    std::string writeSource(const std::string& sourceImage, const std::string& overlay)
    {
        return writeTake(sourceImage, sourceImage, std::vector<std::string>(1, overlay));
    }

    // Saved as takeImage's main take: a RenderOutput fed by a Read of firstRead, and a Read of
    // each of otherReads. otherReads are set once the project has a folder, so a value spelled
    // through [Project] is stored as written.
    std::string writeTake(const std::string& takeImage, const std::string& firstRead, const std::vector<std::string>& otherReads)
    {
        ProjectPtr project = getApp()->getProject();
        CreateNodeArgs readArgs(PLUGINID_NATRON_READ, project);
        NodePtr read = getApp()->createNode(readArgs);
        CreateNodeArgs outArgs(PLUGINID_NATRON_RENDEROUTPUT, project);
        NodePtr output = getApp()->createNode(outArgs);
        EXPECT_TRUE(read && output && output->connectInput(read, 0));
        if (read) {
            dynamic_cast<KnobFile*>(read->getKnobByName(kOfxImageEffectFileParamName).get())->setValue(firstRead);
        }
        const QString takeFolder = QString::fromStdString(folder + "/");
        const QString takeFile = QString::fromStdString(std::filesystem::path(takeImage).filename().string() + ".v001.ntpz");
        QString saved;
        EXPECT_TRUE(project->saveProject(takeFolder, takeFile, &saved));
        for (const std::string& other : otherReads) {
            CreateNodeArgs otherArgs(PLUGINID_NATRON_READ, project);
            NodePtr second = getApp()->createNode(otherArgs);
            EXPECT_TRUE(second != nullptr);
            if (second) {
                dynamic_cast<KnobFile*>(second->getKnobByName(kOfxImageEffectFileParamName).get())->setValue(other);
            }
        }
        EXPECT_TRUE(project->saveProject(takeFolder, takeFile, &saved));

        return takeImage + ".v001.ntpz";
    }

    std::vector<std::string> readerFiles()
    {
        std::vector<std::string> files;
        const NodesList reads = readers();
        for (NodesList::const_iterator it = reads.begin(); it != reads.end(); ++it) {
            files.push_back(readerFile(*it));
        }
        std::sort(files.begin(), files.end());

        return files;
    }

    int latestVersion(std::int64_t imageId, const std::string& take, bool* hasRow)
    {
        std::vector<PhotoCatalog::TakeRow> rows;
        EXPECT_EQ(std::string(), catalog->takesOfImage(imageId, &rows));
        *hasRow = false;
        for (const PhotoCatalog::TakeRow& row : rows) {
            if (row.name == take) {
                *hasRow = true;

                return row.latestVersion;
            }
        }

        return 0;
    }

    static PasteDevelopTarget target(std::int64_t imageId)
    {
        PasteDevelopTarget t;
        t.imageId = imageId;

        return t;
    }

    QTemporaryDir dir;
    std::string folder;
    std::string catalogPath;
    std::shared_ptr<PhotoCatalog> catalog;
};
} // namespace

TEST_F(PasteFixture, PastesTheGraphAsNewVersionsAndUndoesTheBatch)
{
    const std::string source = writePng("src.png");
    const std::string overlay = writePng("overlay.png");
    const std::string a = writePng("a.png");
    const std::string b = writePng("b.png");
    const std::string c = writePng("c.png");
    addImage("src.png");
    const std::int64_t aId = addImage("a.png");
    const std::int64_t bId = addImage("b.png");
    const std::int64_t cId = addImage("c.png");
    ASSERT_EQ(std::string(), createTake(*catalog, aId, "", std::string(), nullptr));
    const std::string sourceTake = writeSource(source, overlay);
    ASSERT_TRUE(std::filesystem::exists(sourceTake));

    std::vector<PasteDevelopTarget> targets;
    targets.push_back(target(aId));
    targets.push_back(target(bId));
    targets.push_back(target(cId));
    PasteDevelopBatch batch;
    ASSERT_EQ(std::string(), pasteDevelop(*catalog, sourceTake, targets, &batch));
    EXPECT_TRUE(batch.skipped.empty());
    ASSERT_EQ(3u, batch.versions.size());
    EXPECT_EQ(a + ".v002.ntpz", batch.versions[0].take.format());
    EXPECT_EQ(b + ".v001.ntpz", batch.versions[1].take.format());
    EXPECT_EQ(c + ".v001.ntpz", batch.versions[2].take.format());

    const std::string images[] = { a, b, c };
    for (std::size_t i = 0; i < 3; ++i) {
        const std::string& img = images[i];
        const std::string file = batch.versions[i].take.format();
        ASSERT_TRUE(std::filesystem::exists(file)) << file;
        ASSERT_TRUE(getApp()->loadProject(file) != nullptr) << file;
        std::vector<std::string> expected;
        expected.push_back(img);
        expected.push_back(overlay);
        std::sort(expected.begin(), expected.end());
        EXPECT_EQ(expected, readerFiles()) << file;
        EXPECT_EQ(1u, nodesOf(PLUGINID_NATRON_RENDEROUTPUT).size()) << file;
    }
    EXPECT_TRUE(std::filesystem::exists(a + ".v001.ntpz"));

    bool hasRow = false;
    EXPECT_EQ(2, latestVersion(aId, "", &hasRow));
    EXPECT_TRUE(hasRow);
    EXPECT_EQ(1, latestVersion(bId, "", &hasRow));
    EXPECT_TRUE(hasRow);
    EXPECT_EQ(1, latestVersion(cId, "", &hasRow));
    EXPECT_TRUE(hasRow);

    ASSERT_TRUE(getApp()->resetProject());
    std::vector<std::string> problems;
    ASSERT_EQ(std::string(), undoPaste(*catalog, batch, &problems));
    EXPECT_TRUE(problems.empty());
    EXPECT_FALSE(std::filesystem::exists(a + ".v002.ntpz"));
    EXPECT_FALSE(std::filesystem::exists(b + ".v001.ntpz"));
    EXPECT_FALSE(std::filesystem::exists(c + ".v001.ntpz"));
    EXPECT_TRUE(std::filesystem::exists(a + ".v001.ntpz"));
    EXPECT_TRUE(std::filesystem::exists(sourceTake));
    EXPECT_EQ(1, latestVersion(aId, "", &hasRow));
    EXPECT_TRUE(hasRow);
    latestVersion(bId, "", &hasRow);
    EXPECT_FALSE(hasRow);
    latestVersion(cId, "", &hasRow);
    EXPECT_FALSE(hasRow);
}

TEST_F(PasteFixture, SkipsMissingImagesAndMarksTheOpenTake)
{
    const std::string source = writePng("src.png");
    const std::string overlay = writePng("overlay.png");
    const std::string a = writePng("a.png");
    const std::string gone = writePng("gone.png");
    const std::int64_t sourceId = addImage("src.png");
    const std::int64_t aId = addImage("a.png");
    const std::int64_t goneId = addImage("gone.png");
    ASSERT_TRUE(std::filesystem::remove(gone));
    ASSERT_EQ(std::string(), createTake(*catalog, aId, "", std::string(), nullptr));
    const std::string sourceTake = writeSource(source, overlay);
    ASSERT_EQ(std::string(), catalog->setTakeLatestVersion(sourceId, "", 1));

    ASSERT_TRUE(getApp()->loadProject(a + ".v001.ntpz") != nullptr);
    TakeName open;
    ASSERT_TRUE(getApp()->getCurrentTake(&open));

    std::vector<PasteDevelopTarget> targets;
    targets.push_back(target(aId));
    targets.push_back(target(goneId));
    targets.push_back(target(sourceId));
    PasteDevelopBatch batch;
    ASSERT_EQ(std::string(), pasteDevelop(*catalog, sourceTake, targets, &batch));
    ASSERT_EQ(1u, batch.versions.size());
    EXPECT_EQ(a + ".v002.ntpz", batch.versions[0].take.format());
    EXPECT_TRUE(batch.versions[0].open);
    EXPECT_TRUE(std::filesystem::exists(a + ".v002.ntpz"));
    ASSERT_TRUE(getApp()->getCurrentTake(&open));
    EXPECT_EQ(1, open.version);
    ASSERT_EQ(2u, batch.skipped.size());
    EXPECT_EQ(std::string("gone.png: the image file is missing"), batch.skipped[0]);
    EXPECT_EQ(0u, batch.skipped[1].find("src.png"));
    EXPECT_FALSE(std::filesystem::exists(gone + ".v001.ntpz"));
    EXPECT_FALSE(std::filesystem::exists(source + ".v002.ntpz"));
}

TEST_F(PasteFixture, UndoAndRecordRefuseABatchFromAnotherCatalog)
{
    const std::string source = writePng("src.png");
    const std::string overlay = writePng("overlay.png");
    const std::string a = writePng("a.png");
    const std::string b = writePng("b.png");
    addImage("src.png");
    const std::int64_t aId = addImage("a.png");
    const std::int64_t bId = addImage("b.png");
    const std::string sourceTake = writeSource(source, overlay);

    std::vector<PasteDevelopTarget> targets;
    targets.push_back(target(aId));
    targets.push_back(target(bId));
    PasteDevelopBatch batch;
    ASSERT_EQ(std::string(), pasteDevelop(*catalog, sourceTake, targets, &batch));
    ASSERT_EQ(2u, batch.versions.size());
    EXPECT_EQ(catalog->path(), batch.catalogPath);

    // The same ids name other images in the second catalog.
    PhotoCatalog other;
    ASSERT_EQ(std::string(), other.create(folder + "/other" + PhotoCatalog::extension()));
    const std::int64_t firstId = addImageTo(other, folder, "b.png");
    const std::int64_t secondId = addImageTo(other, folder, "a.png");
    const std::int64_t thirdId = addImageTo(other, folder, "src.png");

    std::vector<std::string> problems;
    EXPECT_NE(std::string::npos, undoPaste(other, batch, &problems).find("another catalog"));
    EXPECT_TRUE(problems.empty());
    EXPECT_NE(std::string::npos, recordPaste(other, batch).find("another catalog"));
    EXPECT_TRUE(std::filesystem::exists(a + ".v001.ntpz"));
    EXPECT_TRUE(std::filesystem::exists(b + ".v001.ntpz"));
    const std::int64_t otherIds[] = { firstId, secondId, thirdId };
    for (std::int64_t id : otherIds) {
        std::vector<PhotoCatalog::TakeRow> rows;
        EXPECT_EQ(std::string(), other.takesOfImage(id, &rows));
        EXPECT_TRUE(rows.empty()) << id;
    }

    ASSERT_EQ(std::string(), undoPaste(*catalog, batch, &problems));
    EXPECT_TRUE(problems.empty());
    EXPECT_FALSE(std::filesystem::exists(a + ".v001.ntpz"));
    EXPECT_FALSE(std::filesystem::exists(b + ".v001.ntpz"));
}

TEST_F(PasteFixture, RefusesADevelopWithNoReadOfItsImage)
{
    const std::string source = writePng("src.png");
    const std::string elsewhere = writePng("elsewhere.png");
    const std::string overlay = writePng("overlay.png");
    const std::string a = writePng("a.png");
    addImage("src.png");
    const std::int64_t aId = addImage("a.png");
    const std::string sourceTake = writeTake(source, elsewhere, std::vector<std::string>(1, overlay));

    {
        PhotoDevelopPaste paste(*catalog, sourceTake, std::vector<PasteDevelopTarget>(1, target(aId)));
        EXPECT_NE(std::string::npos, paste.error().find("no Read of src.png"));
        EXPECT_FALSE(paste.step());
        EXPECT_TRUE(paste.batch().versions.empty());
    }

    PasteDevelopBatch batch;
    EXPECT_NE(std::string::npos, pasteDevelop(*catalog, sourceTake, std::vector<PasteDevelopTarget>(1, target(aId)), &batch).find("no Read of src.png"));
    EXPECT_TRUE(batch.versions.empty());
    EXPECT_FALSE(std::filesystem::exists(a + ".v001.ntpz"));
    bool hasRow = true;
    latestVersion(aId, "", &hasRow);
    EXPECT_FALSE(hasRow);
}

TEST_F(PasteFixture, RelativeFilesKeepTheirFileInATargetElsewhere)
{
    const std::string source = writePng("src.png");
    writePng("overlay.png");
    writePng("lut.png");
    const std::string sub = folder + "/sub";
    ASSERT_TRUE(std::filesystem::create_directory(sub));
    const std::string t = sub + "/t.png";
    {
        QImage pixels(8, 8, QImage::Format_RGB32);
        pixels.fill(Qt::gray);
        ASSERT_TRUE(pixels.save(QString::fromStdString(t)));
    }
    addImage("src.png");
    const std::int64_t tId = addImageTo(*catalog, sub, "t.png");
    std::vector<std::string> others;
    others.push_back("overlay.png");
    others.push_back("[Project]/lut.png");
    const std::string sourceTake = writeTake(source, source, others);

    PasteDevelopBatch batch;
    ASSERT_EQ(std::string(), pasteDevelop(*catalog, sourceTake, std::vector<PasteDevelopTarget>(1, target(tId)), &batch));
    ASSERT_EQ(1u, batch.versions.size());
    const std::string file = batch.versions[0].take.format();
    EXPECT_EQ(t + ".v001.ntpz", file);
    ASSERT_TRUE(getApp()->loadProject(file) != nullptr);
    std::vector<std::string> expected;
    expected.push_back(folder + "/lut.png");
    expected.push_back(folder + "/overlay.png");
    expected.push_back(t);
    std::sort(expected.begin(), expected.end());
    EXPECT_EQ(expected, readerFiles());
}

TEST_F(PasteFixture, EachPastedVersionBakesToItsOwnFile)
{
    const std::string source = writePng("src.png");
    const std::string a = writePng("a.png");
    const std::string b = writePng("b.png");
    addImage("src.png");
    const std::int64_t aId = addImage("a.png");
    const std::int64_t bId = addImage("b.png");
    ASSERT_EQ(std::string(), createTake(*catalog, aId, "", std::string(), nullptr));

    const std::string sourceBake = source + ".v001.develop.exr";
    {
        ProjectPtr project = getApp()->getProject();
        CreateNodeArgs readArgs(PLUGINID_NATRON_READ, project);
        NodePtr read = getApp()->createNode(readArgs);
        CreateNodeArgs writeArgs(PLUGINID_NATRON_WRITE, project);
        writeArgs.setProperty<bool>(kCreateNodeArgsPropSilent, true);
        writeArgs.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        NodePtr bake = getApp()->createNode(writeArgs);
        CreateNodeArgs outArgs(PLUGINID_NATRON_RENDEROUTPUT, project);
        NodePtr output = getApp()->createNode(outArgs);
        ASSERT_TRUE(read && bake && output);
        dynamic_cast<KnobFile*>(read->getKnobByName(kOfxImageEffectFileParamName).get())->setValue(source);
        bake->setOutputFilesForWriter(sourceBake);
        KnobBool* readBack = dynamic_cast<KnobBool*>(bake->getKnobByName(kNatronWriteParamReadBack).get());
        ASSERT_TRUE(readBack != nullptr);
        readBack->setValue(true);
        ASSERT_TRUE(bake->connectInput(read, 0));
        ASSERT_TRUE(output->connectInput(bake, 0));
        ASSERT_TRUE(isBakeWrite(bake));
        QString saved;
        ASSERT_TRUE(project->saveProject(QString::fromStdString(folder + "/"), QString::fromUtf8("src.png.v001.ntpz"), &saved));
    }
    const std::string sourceTake = source + ".v001.ntpz";

    std::vector<PasteDevelopTarget> targets;
    targets.push_back(target(aId));
    targets.push_back(target(bId));
    PasteDevelopBatch batch;
    ASSERT_EQ(std::string(), pasteDevelop(*catalog, sourceTake, targets, &batch));
    ASSERT_EQ(2u, batch.versions.size());
    EXPECT_EQ(a + ".v002.ntpz", batch.versions[0].take.format());
    EXPECT_EQ(b + ".v001.ntpz", batch.versions[1].take.format());

    const std::string bakes[] = { a + ".v002.develop.exr", b + ".v001.develop.exr" };
    for (std::size_t i = 0; i < 2; ++i) {
        const std::string file = batch.versions[i].take.format();
        ASSERT_TRUE(getApp()->loadProject(file) != nullptr) << file;
        EXPECT_EQ(bakes[i], bakeFileIn(getApp())) << file;
    }
    ASSERT_TRUE(getApp()->loadProject(sourceTake) != nullptr);
    EXPECT_EQ(sourceBake, bakeFileIn(getApp()));

    for (const std::string& bake : bakes) {
        touch(bake);
    }
    ASSERT_TRUE(getApp()->resetProject());
    std::vector<std::string> problems;
    ASSERT_EQ(std::string(), undoPaste(*catalog, batch, &problems));
    EXPECT_TRUE(problems.empty());
    EXPECT_FALSE(std::filesystem::exists(a + ".v002.ntpz"));
    EXPECT_FALSE(std::filesystem::exists(b + ".v001.ntpz"));
    for (const std::string& bake : bakes) {
        EXPECT_TRUE(std::filesystem::exists(bake)) << bake;
    }
}

// The project format saved is the pasted image's own. With the image gone, loading cannot correct it.
TEST_F(PasteFixture, APastedTakeIsSavedInItsImagesFormat)
{
    const std::string source = writePng("src.png");
    const std::string a = image("a.png");
    QImage pixels(16, 12, QImage::Format_RGB32);
    pixels.fill(Qt::gray);
    ASSERT_TRUE(pixels.save(QString::fromStdString(a)));
    addImage("src.png");
    const std::int64_t aId = addImage("a.png");
    TakeName created;
    ASSERT_EQ(std::string(), createTake(source, "", std::string(), &created));

    std::vector<PasteDevelopTarget> targets(1, target(aId));
    PasteDevelopBatch batch;
    ASSERT_EQ(std::string(), pasteDevelop(*catalog, created.format(), targets, &batch));
    ASSERT_EQ(1u, batch.versions.size());
    ASSERT_TRUE(std::filesystem::remove(a));

    ASSERT_TRUE(getApp()->loadProject(batch.versions[0].take.format()) != nullptr);
    Format format;
    getApp()->getProject()->getProjectDefaultFormat(&format);
    EXPECT_EQ(16, format.width());
    EXPECT_EQ(12, format.height());
}

TEST_F(PasteFixture, TheDefaultDevelopOfAnImageWithNoTakeReadsTheImage)
{
    const std::string source = writePng("src.png");
    std::string file;
    ASSERT_EQ(std::string(), writeDefaultDevelop(source, std::string(), &file));
    ASSERT_TRUE(std::filesystem::exists(file)) << file;
    EXPECT_NE(folder, std::filesystem::path(file).parent_path().string());
    EXPECT_FALSE(std::filesystem::exists(source + ".v001.ntpz"));

    ASSERT_TRUE(getApp()->loadProject(file) != nullptr);
    EXPECT_EQ(std::vector<std::string>(1, source), readerFiles());
    ASSERT_TRUE(getApp()->resetProject());
    EXPECT_TRUE(std::filesystem::remove(file));
}

TEST_F(PasteFixture, TheDefaultDevelopPastesWithItsImageGiven)
{
    const std::string source = writePng("src.png");
    const std::string elsewhere = writePng("elsewhere.png");
    const std::string a = writePng("a.png");
    const std::string b = writePng("b.png");
    const std::int64_t sourceId = addImage("src.png");
    const std::int64_t aId = addImage("a.png");
    const std::int64_t bId = addImage("b.png");
    ASSERT_EQ(std::string(), createTake(*catalog, aId, "", std::string(), nullptr));

    QTemporaryDir templateDir;
    ASSERT_TRUE(templateDir.isValid());
    const std::string templatePath = templateDir.path().toStdString() + "/baked.ntpz";
    {
        ProjectPtr project = getApp()->getProject();
        CreateNodeArgs readArgs(PLUGINID_NATRON_READ, project);
        NodePtr read = getApp()->createNode(readArgs);
        CreateNodeArgs writeArgs(PLUGINID_NATRON_WRITE, project);
        writeArgs.setProperty<bool>(kCreateNodeArgsPropSilent, true);
        writeArgs.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        NodePtr bake = getApp()->createNode(writeArgs);
        CreateNodeArgs outArgs(PLUGINID_NATRON_RENDEROUTPUT, project);
        NodePtr output = getApp()->createNode(outArgs);
        ASSERT_TRUE(read && bake && output);
        dynamic_cast<KnobFile*>(read->getKnobByName(kOfxImageEffectFileParamName).get())->setValue(elsewhere);
        bake->setOutputFilesForWriter(elsewhere + ".v001.develop.exr");
        KnobBool* readBack = dynamic_cast<KnobBool*>(bake->getKnobByName(kNatronWriteParamReadBack).get());
        ASSERT_TRUE(readBack != nullptr);
        readBack->setValue(true);
        ASSERT_TRUE(bake->connectInput(read, 0));
        ASSERT_TRUE(output->connectInput(bake, 0));
        ASSERT_TRUE(isBakeWrite(bake));
        QString saved;
        ASSERT_TRUE(project->saveProject(templateDir.path() + QString::fromUtf8("/"), QString::fromUtf8("baked.ntpz"), &saved));
        ASSERT_TRUE(getApp()->resetProject());
    }

    std::string file;
    ASSERT_EQ(std::string(), writeDefaultDevelop(source, templatePath, &file));
    ASSERT_TRUE(getApp()->loadProject(file) != nullptr);
    EXPECT_EQ(std::vector<std::string>(1, source), readerFiles());
    EXPECT_EQ(source + ".v001.develop.exr", bakeFileIn(getApp()));
    ASSERT_TRUE(getApp()->resetProject());

    std::vector<PasteDevelopTarget> targets;
    targets.push_back(target(aId));
    targets.push_back(target(bId));
    PasteDevelopBatch batch;
    ASSERT_EQ(std::string(), pasteDevelop(*catalog, file, targets, &batch, source));
    EXPECT_TRUE(batch.skipped.empty());
    ASSERT_EQ(2u, batch.versions.size());
    EXPECT_EQ(a + ".v002.ntpz", batch.versions[0].take.format());
    EXPECT_EQ(b + ".v001.ntpz", batch.versions[1].take.format());

    const std::string images[] = { a, b };
    const std::string bakes[] = { a + ".v002.develop.exr", b + ".v001.develop.exr" };
    for (std::size_t i = 0; i < 2; ++i) {
        const std::string take = batch.versions[i].take.format();
        ASSERT_TRUE(getApp()->loadProject(take) != nullptr) << take;
        EXPECT_EQ(std::vector<std::string>(1, images[i]), readerFiles()) << take;
        EXPECT_EQ(bakes[i], bakeFileIn(getApp())) << take;
    }
    EXPECT_FALSE(std::filesystem::exists(source + ".v001.ntpz"));
    bool hasRow = true;
    latestVersion(sourceId, "", &hasRow);
    EXPECT_FALSE(hasRow);

    for (const std::string& bake : bakes) {
        touch(bake);
    }
    ASSERT_TRUE(getApp()->resetProject());
    std::vector<std::string> problems;
    ASSERT_EQ(std::string(), undoPaste(*catalog, batch, &problems));
    EXPECT_TRUE(problems.empty());
    EXPECT_FALSE(std::filesystem::exists(a + ".v002.ntpz"));
    EXPECT_FALSE(std::filesystem::exists(b + ".v001.ntpz"));
    for (const std::string& bake : bakes) {
        EXPECT_TRUE(std::filesystem::exists(bake)) << bake;
    }
    EXPECT_TRUE(std::filesystem::remove(file));
}

TEST_F(PasteFixture, ATemporaryDevelopWithoutItsImageIsRefused)
{
    const std::string source = writePng("src.png");
    const std::string a = writePng("a.png");
    addImage("src.png");
    const std::int64_t aId = addImage("a.png");
    std::string file;
    ASSERT_EQ(std::string(), writeDefaultDevelop(source, std::string(), &file));

    {
        PhotoDevelopPaste paste(*catalog, file, std::vector<PasteDevelopTarget>(1, target(aId)));
        EXPECT_NE(std::string::npos, paste.error().find("is not a take of an image beside it"));
        EXPECT_FALSE(paste.step());
        EXPECT_TRUE(paste.batch().versions.empty());
    }
    PasteDevelopBatch batch;
    EXPECT_NE(std::string::npos, pasteDevelop(*catalog, file, std::vector<PasteDevelopTarget>(1, target(aId)), &batch).find("is not a take of an image beside it"));
    EXPECT_TRUE(batch.versions.empty());
    EXPECT_FALSE(std::filesystem::exists(a + ".v001.ntpz"));
    EXPECT_TRUE(std::filesystem::remove(file));
}

TEST_F(PasteFixture, NeverReplacesAVersionAheadOfTheCatalog)
{
    const std::string source = writePng("src.png");
    const std::string overlay = writePng("overlay.png");
    const std::string a = writePng("a.png");
    addImage("src.png");
    const std::int64_t aId = addImage("a.png");
    const std::string sourceTake = writeSource(source, overlay);
    touch(a + ".v003.ntpz");

    PasteDevelopBatch batch;
    ASSERT_EQ(std::string(), pasteDevelop(*catalog, sourceTake, std::vector<PasteDevelopTarget>(1, target(aId)), &batch));
    ASSERT_EQ(1u, batch.versions.size());
    EXPECT_EQ(a + ".v004.ntpz", batch.versions[0].take.format());
    EXPECT_EQ(std::uintmax_t(1), std::filesystem::file_size(a + ".v003.ntpz"));
    bool hasRow = false;
    EXPECT_EQ(4, latestVersion(aId, "", &hasRow));

    std::vector<std::string> problems;
    ASSERT_EQ(std::string(), undoPaste(*catalog, batch, &problems));
    EXPECT_FALSE(std::filesystem::exists(a + ".v004.ntpz"));
    EXPECT_TRUE(std::filesystem::exists(a + ".v003.ntpz"));
    EXPECT_EQ(3, latestVersion(aId, "", &hasRow));
}

TEST_F(PasteFixture, UndoKeepsAChangedFileAndRestoresTheHighestVersionLeft)
{
    const std::string source = writePng("src.png");
    const std::string overlay = writePng("overlay.png");
    const std::string a = writePng("a.png");
    const std::string b = writePng("b.png");
    addImage("src.png");
    const std::int64_t aId = addImage("a.png");
    const std::int64_t bId = addImage("b.png");
    ASSERT_EQ(std::string(), createTake(*catalog, aId, "", std::string(), nullptr));
    const std::string sourceTake = writeSource(source, overlay);

    std::vector<PasteDevelopTarget> targets;
    targets.push_back(target(aId));
    targets.push_back(target(bId));
    PasteDevelopBatch batch;
    ASSERT_EQ(std::string(), pasteDevelop(*catalog, sourceTake, targets, &batch));
    ASSERT_EQ(2u, batch.versions.size());
    ASSERT_EQ(a + ".v002.ntpz", batch.versions[0].take.format());
    ASSERT_EQ(b + ".v001.ntpz", batch.versions[1].take.format());

    // a is versioned up after the paste; b's pasted file is edited.
    std::filesystem::copy_file(a + ".v002.ntpz", a + ".v003.ntpz");
    ASSERT_EQ(std::string(), catalog->setTakeLatestVersion(aId, "", 3));
    const std::filesystem::path edited(b + ".v001.ntpz");
    std::filesystem::last_write_time(edited, std::filesystem::last_write_time(edited) + std::chrono::seconds(5));

    std::vector<std::string> problems;
    ASSERT_EQ(std::string(), undoPaste(*catalog, batch, &problems));
    EXPECT_FALSE(std::filesystem::exists(a + ".v002.ntpz"));
    EXPECT_TRUE(std::filesystem::exists(a + ".v003.ntpz"));
    bool hasRow = false;
    EXPECT_EQ(3, latestVersion(aId, "", &hasRow));
    EXPECT_TRUE(hasRow);
    EXPECT_TRUE(std::filesystem::exists(b + ".v001.ntpz"));
    ASSERT_EQ(1u, problems.size());
    EXPECT_NE(std::string::npos, problems[0].find("was changed after the paste and is kept"));
    EXPECT_EQ(1, latestVersion(bId, "", &hasRow));
    EXPECT_TRUE(hasRow);
}

TEST_F(PasteFixture, ATakeTargetAndItsImageArePastedOnce)
{
    const std::string source = writePng("src.png");
    const std::string overlay = writePng("overlay.png");
    const std::string a = writePng("a.png");
    addImage("src.png");
    const std::int64_t aId = addImage("a.png");
    ASSERT_EQ(std::string(), createTake(*catalog, aId, "", std::string(), nullptr));
    std::vector<PhotoCatalog::TakeRow> rows;
    ASSERT_EQ(std::string(), catalog->takesOfImage(aId, &rows));
    ASSERT_EQ(1u, rows.size());
    const std::string sourceTake = writeSource(source, overlay);

    std::vector<PasteDevelopTarget> targets;
    PasteDevelopTarget byTake;
    byTake.takeId = rows[0].id;
    targets.push_back(byTake);
    targets.push_back(target(aId));
    PhotoDevelopPaste paste(*catalog, sourceTake, targets);
    EXPECT_EQ(std::string(), paste.error());
    EXPECT_EQ(2, paste.count());
    int steps = 0;
    while (paste.step()) {
        ++steps;
    }
    EXPECT_EQ(2, steps);
    EXPECT_EQ(2, paste.done());
    ASSERT_EQ(1u, paste.batch().versions.size());
    EXPECT_EQ(a + ".v002.ntpz", paste.batch().versions[0].take.format());
    EXPECT_EQ(aId, paste.batch().versions[0].imageId);
    EXPECT_TRUE(paste.batch().versions[0].hadRow);
    EXPECT_TRUE(paste.batch().skipped.empty());
    EXPECT_FALSE(std::filesystem::exists(a + ".v003.ntpz"));
}
