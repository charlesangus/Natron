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

#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QtCore/QDir>
#include <QtCore/QTemporaryDir>

#include "Engine/Nodes/Scene/UdimFileTiles.h"

NATRON_NAMESPACE_USING

namespace {
bool
writeFile(const std::string& path)
{
    std::ofstream file(path.c_str());

    file << "tile";

    return bool(file);
}

// Makes directory the working directory for as long as it lives.
class WorkingDirectory {
public:
    explicit WorkingDirectory(const QString& directory)
        : _previous(QDir::currentPath())
        , _changed(QDir::setCurrent(directory))
    {
    }

    ~WorkingDirectory()
    {
        QDir::setCurrent(_previous);
    }

    bool changed() const
    {
        return _changed;
    }

private:
    const QString _previous;
    const bool _changed;
};
} // anonymous namespace

TEST(UdimFileTilesTest, FindsTheTilesOnDiskAndTheGapsBelowTheHighest)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    ASSERT_TRUE(writeFile(dir + "/albedo.1001.exr"));
    ASSERT_TRUE(writeFile(dir + "/albedo.1003.exr"));
    ASSERT_TRUE(writeFile(dir + "/other.1002.exr"));

    const UdimFileTiles tiles = listUdimFileTiles(dir + "/albedo.<UDIM>.exr");
    EXPECT_EQ(std::vector<int>({ 1001, 1003 }), tiles.found);
    EXPECT_EQ(std::vector<int>({ 1002 }), tiles.gaps);
    EXPECT_TRUE(tiles.beyond.empty());
    EXPECT_EQ(std::vector<int>({ 1001, 1002, 1003 }), tiles.laidOut());
}

TEST(UdimFileTilesTest, TilesBelowTheFirstFoundAreGaps)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    ASSERT_TRUE(writeFile(dir + "/albedo.1003.exr"));

    const UdimFileTiles tiles = listUdimFileTiles(dir + "/albedo.<UDIM>.exr");
    EXPECT_EQ(std::vector<int>({ 1003 }), tiles.found);
    EXPECT_EQ(std::vector<int>({ 1001, 1002 }), tiles.gaps);
}

TEST(UdimFileTilesTest, TilesAboveWhatUsdReadsAreApart)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    ASSERT_TRUE(writeFile(dir + "/albedo.1001.exr"));
    ASSERT_TRUE(writeFile(dir + "/albedo.1100.exr"));
    ASSERT_TRUE(writeFile(dir + "/albedo.1101.exr"));
    ASSERT_TRUE(writeFile(dir + "/albedo.1205.exr"));
    ASSERT_TRUE(writeFile(dir + "/albedo.12050.exr"));
    ASSERT_TRUE(QDir(tmp.path()).mkdir(QString::fromUtf8("albedo.1300.exr")));

    const UdimFileTiles tiles = listUdimFileTiles(dir + "/albedo.<UDIM>.exr");
    ASSERT_EQ(2u, tiles.found.size());
    EXPECT_EQ(1001, tiles.found.front());
    EXPECT_EQ(1100, tiles.found.back());
    EXPECT_EQ(98u, tiles.gaps.size());
    EXPECT_EQ(std::vector<int>({ 1101, 1205 }), tiles.beyond);
    EXPECT_EQ(100u, tiles.laidOut().size());
}

TEST(UdimFileTilesTest, APathWithoutTheTokenHasNoTiles)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    ASSERT_TRUE(writeFile(dir + "/albedo.1001.exr"));
    ASSERT_TRUE(writeFile(dir + "/albedo.exr"));

    const UdimFileTiles tiles = listUdimFileTiles(dir + "/albedo.exr");
    EXPECT_TRUE(tiles.found.empty());
    EXPECT_TRUE(tiles.gaps.empty());
    EXPECT_TRUE(tiles.beyond.empty());
    EXPECT_TRUE(tiles.laidOut().empty());
}

TEST(UdimFileTilesTest, AMissingSetHasNoTiles)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();

    EXPECT_TRUE(listUdimFileTiles(dir + "/albedo.<UDIM>.exr").laidOut().empty());
    EXPECT_TRUE(listUdimFileTiles(std::string()).laidOut().empty());
    const WorkingDirectory cwd(tmp.path());
    ASSERT_TRUE(cwd.changed());
    EXPECT_TRUE(listUdimFileTiles("albedo.<UDIM>.exr").laidOut().empty());
}

TEST(UdimFileTilesTest, ARelativePathWithNoLayerIsLookedForInTheWorkingDirectory)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string dir = tmp.path().toStdString();
    ASSERT_TRUE(QDir(tmp.path()).mkdir(QString::fromUtf8("textures")));
    ASSERT_TRUE(writeFile(dir + "/textures/albedo.1001.exr"));
    ASSERT_TRUE(writeFile(dir + "/textures/albedo.1003.exr"));
    ASSERT_TRUE(writeFile(dir + "/textures/albedo.1104.exr"));
    const WorkingDirectory cwd(tmp.path());
    ASSERT_TRUE(cwd.changed());

    for (const std::string& path : { std::string("textures/albedo.<UDIM>.exr"), std::string("./textures/albedo.<UDIM>.exr") }) {
        const UdimFileTiles tiles = listUdimFileTiles(path);
        EXPECT_EQ(std::vector<int>({ 1001, 1003 }), tiles.found) << path;
        EXPECT_EQ(std::vector<int>({ 1002 }), tiles.gaps) << path;
        EXPECT_EQ(std::vector<int>({ 1104 }), tiles.beyond) << path;
    }
}

// As UsdImaging anchors a UDIM asset: to the layer authoring it, wherever the working directory is.
TEST(UdimFileTilesTest, ARelativePathIsAnchoredToItsLayer)
{
    QTemporaryDir tmp;
    QTemporaryDir elsewhere;
    ASSERT_TRUE(tmp.isValid() && elsewhere.isValid());
    const std::string dir = tmp.path().toStdString();
    ASSERT_TRUE(QDir(tmp.path()).mkdir(QString::fromUtf8("textures")));
    ASSERT_TRUE(writeFile(dir + "/textures/albedo.1002.exr"));
    ASSERT_TRUE(writeFile(dir + "/textures/albedo.1101.exr"));
    ASSERT_TRUE(QDir(tmp.path()).mkdir(QString::fromUtf8("beyond")));
    ASSERT_TRUE(writeFile(dir + "/beyond/albedo.1201.exr"));
    const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateNew(dir + "/scene.usda");
    ASSERT_TRUE(layer != nullptr);
    ASSERT_TRUE(layer->Save());
    const WorkingDirectory cwd(elsewhere.path());
    ASSERT_TRUE(cwd.changed());

    for (const std::string& path : { std::string("textures/albedo.<UDIM>.exr"), std::string("./textures/albedo.<UDIM>.exr") }) {
        const UdimFileTiles tiles = listUdimFileTiles(path, layer);
        EXPECT_EQ(std::vector<int>({ 1002 }), tiles.found) << path;
        EXPECT_EQ(std::vector<int>({ 1001 }), tiles.gaps) << path;
        EXPECT_EQ(std::vector<int>({ 1101 }), tiles.beyond) << path;
        EXPECT_TRUE(listUdimFileTiles(path).laidOut().empty()) << path;
    }

    // With no tile USD looks for, the tiles above are still listed from next to the layer.
    const UdimFileTiles beyond = listUdimFileTiles("beyond/albedo.<UDIM>.exr", layer);
    EXPECT_TRUE(beyond.found.empty());
    EXPECT_TRUE(beyond.gaps.empty());
    EXPECT_EQ(std::vector<int>({ 1201 }), beyond.beyond);
}

TEST(UdimFileTilesTest, TilesJoinAsTheWarningsListThem)
{
    EXPECT_EQ(std::string("1002"), joinUdimTiles({ 1002 }));
    EXPECT_EQ(std::string("1002, 1004"), joinUdimTiles({ 1002, 1004 }));
    EXPECT_EQ(std::string(), joinUdimTiles({}));
}
