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

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QImage>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/Photo/PhotoTakes.h"
#include "Engine/Project.h"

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
    const int versions[] = { 1, 7, 42, 999, 1000, 12345 };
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

    ASSERT_TRUE(getApp()->loadProject(created.format()));
    const NodesList reads = readers();
    ASSERT_EQ(1u, reads.size());
    EXPECT_EQ(image, readerFile(reads.front()));
    ASSERT_EQ(1u, nodesOf(PLUGINID_NATRON_RENDEROUTPUT).size());
    EXPECT_EQ(1u, nodesOf(PLUGINID_NATRON_VIEWER).size());
    NodePtr output = nodesOf(PLUGINID_NATRON_RENDEROUTPUT).front();
    EXPECT_EQ(reads.front(), output->getInput(0));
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

    ASSERT_TRUE(getApp()->loadProject(created.format()));
    const NodesList reads = readers();
    ASSERT_EQ(1u, reads.size());
    EXPECT_EQ(image, readerFile(reads.front()));
    const NodesList outputs = nodesOf(PLUGINID_NATRON_RENDEROUTPUT);
    ASSERT_EQ(1u, outputs.size());
    EXPECT_EQ(std::string("web"), dynamic_cast<KnobString*>(outputs.front()->getKnobByName("purpose").get())->getValue());
    EXPECT_EQ(0u, nodesOf(PLUGINID_NATRON_VIEWER).size());
}
