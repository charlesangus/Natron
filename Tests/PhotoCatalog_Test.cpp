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

#include <cstdlib>
#include <filesystem>
#include <string>

#include <gtest/gtest.h>

#include <sqlite3.h>

#include "Engine/Photo/PhotoCatalog.h"

NATRON_NAMESPACE_USING

namespace {

class PhotoCatalogTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        std::string tmpl = (std::filesystem::temp_directory_path() / "natron_photocat_XXXXXX").string();
        ASSERT_TRUE(mkdtemp(&tmpl[0]) != nullptr);
        _dir = tmpl;
        _path = (_dir / (std::string("lib") + PhotoCatalog::extension())).string();
    }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove_all(_dir, ec);
    }

    std::int64_t countRows(const std::string& table)
    {
        sqlite3* db = nullptr;
        EXPECT_EQ(SQLITE_OK, sqlite3_open_v2(_path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr));
        sqlite3_stmt* stmt = nullptr;
        const std::string sql = "SELECT count(*) FROM " + table;
        std::int64_t n = -1;
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW) {
            n = sqlite3_column_int64(stmt, 0);
        }
        sqlite3_finalize(stmt);
        sqlite3_close(db);
        return n;
    }

    std::filesystem::path _dir;
    std::string _path;
};

} // namespace

TEST_F(PhotoCatalogTest, CreateCloseReopenKeepsSchema)
{
    {
        PhotoCatalog catalog;
        EXPECT_EQ("", catalog.create(_path));
        EXPECT_TRUE(catalog.isOpen());
        catalog.close();
        EXPECT_FALSE(catalog.isOpen());
    }
    EXPECT_EQ(1, countRows("meta"));
    EXPECT_EQ(0, countRows("images"));
    EXPECT_EQ(0, countRows("thumbnails"));

    PhotoCatalog reopened;
    EXPECT_EQ("", reopened.open(_path));
    EXPECT_TRUE(reopened.isOpen());
}

TEST_F(PhotoCatalogTest, CreateRefusesExistingFile)
{
    PhotoCatalog first;
    ASSERT_EQ("", first.create(_path));
    first.close();
    PhotoCatalog second;
    EXPECT_NE("", second.create(_path));
    EXPECT_FALSE(second.isOpen());
}

TEST_F(PhotoCatalogTest, OpenMissingFileFails)
{
    PhotoCatalog catalog;
    EXPECT_NE("", catalog.open(_path));
    EXPECT_FALSE(std::filesystem::exists(_path));
}

TEST_F(PhotoCatalogTest, OtherSchemaVersionIsRefused)
{
    {
        PhotoCatalog catalog;
        ASSERT_EQ("", catalog.create(_path));
    }
    sqlite3* db = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(_path.c_str(), &db));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(db, "UPDATE meta SET schema_version = 999", nullptr, nullptr, nullptr));
    sqlite3_close(db);

    PhotoCatalog catalog;
    const std::string error = catalog.open(_path);
    EXPECT_NE(std::string::npos, error.find("schema version 999")) << error;
    EXPECT_FALSE(catalog.isOpen());
}

TEST_F(PhotoCatalogTest, NonCatalogFileIsRefused)
{
    sqlite3* db = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(_path.c_str(), &db));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(db, "CREATE TABLE other (x INTEGER)", nullptr, nullptr, nullptr));
    sqlite3_close(db);

    PhotoCatalog catalog;
    EXPECT_NE("", catalog.open(_path));
    EXPECT_FALSE(catalog.isOpen());
}

TEST_F(PhotoCatalogTest, SecondOpenIsRefusedUntilFirstCloses)
{
    PhotoCatalog first;
    ASSERT_EQ("", first.create(_path));

    PhotoCatalog second;
    const std::string error = second.open(_path);
    EXPECT_NE(std::string::npos, error.find("in use")) << error;
    EXPECT_FALSE(second.isOpen());
    EXPECT_TRUE(first.isOpen());

    first.close();
    EXPECT_EQ("", second.open(_path));
}

TEST_F(PhotoCatalogTest, ForeignKeysAreEnforcedAndSameImageIsOneEntry)
{
    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.create(_path));
    catalog.close();

    sqlite3* db = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(_path.c_str(), &db));
    sqlite3_exec(db, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
    EXPECT_EQ(SQLITE_OK, sqlite3_exec(db, "INSERT INTO folders (id, path) VALUES (1, '/a')", nullptr, nullptr, nullptr));
    EXPECT_EQ(SQLITE_OK, sqlite3_exec(db, "INSERT INTO images (folder_id, filename) VALUES (1, 'x.cr3')", nullptr, nullptr, nullptr));
    EXPECT_NE(SQLITE_OK, sqlite3_exec(db, "INSERT INTO images (folder_id, filename) VALUES (1, 'x.cr3')", nullptr, nullptr, nullptr));
    EXPECT_NE(SQLITE_OK, sqlite3_exec(db, "INSERT INTO images (folder_id, filename) VALUES (2, 'y.cr3')", nullptr, nullptr, nullptr));
    sqlite3_close(db);
}
