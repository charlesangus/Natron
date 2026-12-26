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
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QBuffer>
#include <QByteArray>
#include <QImage>

#include <exiv2/exiv2.hpp>
#include <fcntl.h>
#include <sqlite3.h>
#include <sys/stat.h>
#include <unistd.h>

#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoImport.h"
#include "Engine/Photo/PhotoMetadata.h"
#include "Engine/Photo/PhotoThumbnailRenderer.h"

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

    /// The first column of every row, as text.
    std::vector<std::string> column(const std::string& sql)
    {
        std::vector<std::string> values;
        sqlite3* db = nullptr;
        EXPECT_EQ(SQLITE_OK, sqlite3_open_v2(_path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr));
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) == SQLITE_OK) {
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                const unsigned char* text = sqlite3_column_text(stmt, 0);
                values.push_back(text ? reinterpret_cast<const char*>(text) : "");
            }
        }
        sqlite3_finalize(stmt);
        sqlite3_close(db);
        return values;
    }

    static const QByteArray& tinyJpeg()
    {
        static const QByteArray bytes = [] {
            QImage img(8, 6, QImage::Format_RGB32);
            img.fill(Qt::gray);
            QByteArray data;
            QBuffer buffer(&data);
            buffer.open(QIODevice::WriteOnly);
            img.save(&buffer, "JPEG");
            return data;
        }();
        return bytes;
    }

    /// Writes a tiny JPEG at _dir/relative, with an EXIF capture date when exifDate is set
    /// ("YYYY:MM:DD HH:MM:SS"), and returns its path.
    std::string makeJpeg(const std::string& relative, const char* exifDate = nullptr)
    {
        const std::filesystem::path path = _dir / relative;
        std::filesystem::create_directories(path.parent_path());
        {
            std::ofstream out(path, std::ios::binary);
            out.write(tinyJpeg().constData(), tinyJpeg().size());
        }
        if (exifDate) {
            auto image = Exiv2::ImageFactory::open(path.string());
            image->readMetadata();
            image->exifData()["Exif.Photo.DateTimeOriginal"] = exifDate;
            image->writeMetadata();
        }
        return path.string();
    }

    PhotoImportResult runImport(const PhotoImportOptions& options, const PhotoImport::ProgressCallback& progress = PhotoImport::ProgressCallback())
    {
        PhotoCatalog catalog;
        const std::string error = std::filesystem::exists(_path) ? catalog.open(_path) : catalog.create(_path);
        EXPECT_EQ("", error);
        PhotoImport importer(catalog, options);
        return importer.run(progress);
    }

    static std::size_t countFiles(const std::filesystem::path& root, const std::string& extension)
    {
        std::size_t n = 0;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
            if (entry.is_regular_file() && entry.path().extension() == extension) {
                ++n;
            }
        }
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

TEST_F(PhotoCatalogTest, PreTakeSchemaVersionIsRefused)
{
    {
        PhotoCatalog catalog;
        ASSERT_EQ("", catalog.create(_path));
    }
    sqlite3* db = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(_path.c_str(), &db));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(db, "UPDATE meta SET schema_version = 1", nullptr, nullptr, nullptr));
    sqlite3_close(db);

    PhotoCatalog catalog;
    const std::string error = catalog.open(_path);
    EXPECT_NE(std::string::npos, error.find("schema version 1")) << error;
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

namespace {
class PhotoImportTest : public PhotoCatalogTest {
};
class PhotoCatalogPerf : public PhotoCatalogTest {
};
} // namespace

TEST_F(PhotoImportTest, SupportedExtensionsCoverTheNativeReader)
{
    const std::vector<std::string> extensions = PhotoImport::supportedExtensions();
    for (const char* ext : { "jpg", "jpeg", "tif", "png", "exr", "cr2", "nef", "dng" }) {
        EXPECT_NE(extensions.end(), std::find(extensions.begin(), extensions.end(), ext)) << ext;
    }
    EXPECT_EQ(extensions.end(), std::find(extensions.begin(), extensions.end(), "xmp"));
}

TEST_F(PhotoImportTest, DateTemplate)
{
    EXPECT_EQ("", PhotoImport::checkDateTemplate("{YYYY}/{YYYY}-{MM}-{DD}"));
    EXPECT_NE("", PhotoImport::checkDateTemplate("{YYYY}/{HH}"));
    EXPECT_NE("", PhotoImport::checkDateTemplate("{YYYY"));
    EXPECT_NE("", PhotoImport::checkDateTemplate("/abs/{YYYY}"));
    EXPECT_NE("", PhotoImport::checkDateTemplate("../{YYYY}"));
    EXPECT_EQ("2021/21-05-06", PhotoImport::expandDateTemplate("{YYYY}/{YY}-{MM}-{DD}", "2021-05-06T07:08:09", 0));

    struct tm local {};
    local.tm_year = 2019 - 1900;
    local.tm_mon = 2;
    local.tm_mday = 4;
    local.tm_hour = 12;
    local.tm_isdst = -1;
    EXPECT_EQ("2019-03-04", PhotoImport::expandDateTemplate("{YYYY}-{MM}-{DD}", "", std::mktime(&local)));
}

TEST_F(PhotoImportTest, InPlaceAddsEveryFileOnceAndReimportAddsNothing)
{
    const std::string a = makeJpeg("src/a.jpg");
    makeJpeg("src/sub/b.JPG");
    makeJpeg("src/.hidden.jpg");
    makeJpeg("src/.cache/c.jpg");
    std::ofstream((_dir / "src/notes.txt").string()) << "not an image";

    PhotoUserFields fields;
    fields.rating = 3;
    fields.picked = true;
    fields.hierarchicalKeywords = { "Places|Paris" };
    fields.keywords = { "Places", "Paris", "cat" };
    ASSERT_EQ("", PhotoMetadata::writeSidecar(a, fields));

    PhotoImportOptions options;
    options.sources = { (_dir / "src").string(), a };
    PhotoImportResult result = runImport(options);
    EXPECT_EQ("", result.error);
    EXPECT_FALSE(result.cancelled);
    EXPECT_EQ(2u, result.found);
    EXPECT_EQ(2u, result.added);

    result = runImport(options);
    EXPECT_EQ("", result.error);
    EXPECT_EQ(0u, result.added);
    EXPECT_EQ(2u, result.alreadyInCatalog);

    EXPECT_EQ(2, countRows("images"));
    EXPECT_EQ(2, countRows("folders"));
    const std::string srcCanonical = std::filesystem::canonical(_dir / "src").string();
    EXPECT_EQ(std::vector<std::string>({ srcCanonical, srcCanonical + "/sub" }), column("SELECT path FROM folders ORDER BY path"));
    EXPECT_EQ(std::vector<std::string>({ "3" }), column("SELECT rating FROM images WHERE filename = 'a.jpg'"));
    EXPECT_EQ(std::vector<std::string>({ "1" }), column("SELECT pick FROM images WHERE filename = 'a.jpg'"));
    EXPECT_EQ(std::vector<std::string>({ std::to_string(PhotoCatalog::modificationTime(PhotoMetadata::sidecarPath(a))) }),
              column("SELECT sidecar_mtime_read FROM images WHERE filename = 'a.jpg'"));
    EXPECT_EQ(std::vector<std::string>({ "0" }), column("SELECT sidecar_mtime_read FROM images WHERE filename = 'b.JPG'"));
    EXPECT_EQ(std::vector<std::string>({ "8" }), column("SELECT width FROM images WHERE filename = 'b.JPG'"));
    EXPECT_EQ(3, countRows("keywords"));
    EXPECT_EQ(std::vector<std::string>({ "Places" }),
              column("SELECT p.name FROM keywords k JOIN keywords p ON k.parent_id = p.id WHERE k.name = 'Paris'"));
    EXPECT_EQ(std::vector<std::string>({ "Paris", "cat" }),
              column("SELECT k.name FROM image_keywords ik JOIN keywords k ON k.id = ik.keyword_id ORDER BY k.name"));
}

TEST_F(PhotoImportTest, NonRecursiveSkipsSubfolders)
{
    makeJpeg("src/a.jpg");
    makeJpeg("src/sub/b.jpg");
    PhotoImportOptions options;
    options.sources = { (_dir / "src").string() };
    options.recursive = false;
    const PhotoImportResult result = runImport(options);
    EXPECT_EQ(1u, result.added);
    EXPECT_EQ(std::vector<std::string>({ "a.jpg" }), column("SELECT filename FROM images"));
}

TEST_F(PhotoImportTest, CopyLandsInDatedFoldersWithSuffixesOnClashes)
{
    const std::string first = makeJpeg("card1/x.jpg", "2021:05:06 07:08:09");
    makeJpeg("card2/x.jpg", "2021:05:06 10:00:00");
    makeJpeg("lib/2021/2021-05-06/x.jpg");
    PhotoUserFields fields;
    fields.rating = 2;
    ASSERT_EQ("", PhotoMetadata::writeSidecar(first, fields));

    const std::string undated = makeJpeg("card3/y.jpg");
    struct tm local {};
    local.tm_year = 2019 - 1900;
    local.tm_mon = 2;
    local.tm_mday = 4;
    local.tm_hour = 12;
    local.tm_isdst = -1;
    const struct timespec times[2] = { { std::mktime(&local), 0 }, { std::mktime(&local), 0 } };
    ASSERT_EQ(0, utimensat(AT_FDCWD, undated.c_str(), times, 0));

    PhotoImportOptions options;
    options.mode = PhotoImportOptions::Mode::eCopy;
    options.sources = { (_dir / "card1").string(), (_dir / "card2").string(), (_dir / "card3").string() };
    options.destination = (_dir / "lib").string();
    const PhotoImportResult result = runImport(options);
    EXPECT_EQ("", result.error);
    EXPECT_EQ(3u, result.added);

    const std::filesystem::path day = std::filesystem::canonical(_dir / "lib/2021/2021-05-06");
    EXPECT_TRUE(std::filesystem::exists(day / "x_1.jpg"));
    EXPECT_TRUE(std::filesystem::exists(day / "x_1.jpg.xmp"));
    EXPECT_TRUE(std::filesystem::exists(day / "x_2.jpg"));
    EXPECT_FALSE(std::filesystem::exists(day / "x_2.jpg.xmp"));
    EXPECT_TRUE(std::filesystem::exists(_dir / "lib/2019/2019-03-04/y.jpg"));
    EXPECT_TRUE(std::filesystem::exists(first));

    EXPECT_EQ(std::vector<std::string>({ "x_1.jpg", "x_2.jpg" }),
              column("SELECT i.filename FROM images i JOIN folders f ON f.id = i.folder_id WHERE f.path = '" + day.string() + "' ORDER BY i.filename"));
    EXPECT_EQ(std::vector<std::string>({ "2" }), column("SELECT rating FROM images WHERE filename = 'x_1.jpg'"));
    EXPECT_EQ(std::vector<std::string>({ std::to_string(PhotoCatalog::modificationTime((day / "x_1.jpg.xmp").string())) }),
              column("SELECT sidecar_mtime_read FROM images WHERE filename = 'x_1.jpg'"));
    EXPECT_EQ(0, static_cast<int>(column("SELECT 1 FROM folders WHERE path LIKE '%card%'").size()));
}

TEST_F(PhotoImportTest, CopyModeSkipsDuplicatesButNotDifferentFilesWithTheSameName)
{
    makeJpeg("card1/a.jpg", "2021:05:06 07:08:09");
    makeJpeg("card1/b.jpg");

    PhotoImportOptions options;
    options.mode = PhotoImportOptions::Mode::eCopy;
    options.sources = { (_dir / "card1").string() };
    options.destination = (_dir / "lib").string();

    std::size_t reported = 0;
    PhotoImportResult result = runImport(options);
    EXPECT_EQ("", result.error);
    EXPECT_EQ(2u, result.added);
    EXPECT_EQ(0u, result.skippedDuplicates);

    result = runImport(options, [&](const PhotoImportProgress& p) {
        reported = p.skippedDuplicates;
        return true;
    });
    EXPECT_EQ("", result.error);
    EXPECT_EQ(0u, result.added);
    EXPECT_EQ(2u, result.skippedDuplicates);
    EXPECT_EQ(2u, reported);
    EXPECT_EQ(2u, countFiles(_dir / "lib", ".jpg"));
    EXPECT_EQ(2, countRows("images"));

    const std::string other = makeJpeg("card2/a.jpg", "2021:05:06 07:08:09");
    {
        std::ofstream out(other, std::ios::binary | std::ios::app);
        out << "extra";
    }
    options.sources = { (_dir / "card2").string() };
    result = runImport(options);
    EXPECT_EQ("", result.error);
    EXPECT_EQ(1u, result.added);
    EXPECT_EQ(0u, result.skippedDuplicates);
    EXPECT_TRUE(std::filesystem::exists(_dir / "lib/2021/2021-05-06/a_1.jpg"));

    options.sources = { (_dir / "card1").string(), (_dir / "card2").string() };
    result = runImport(options);
    EXPECT_EQ(0u, result.added);
    EXPECT_EQ(3u, result.skippedDuplicates);
    EXPECT_EQ(3u, countFiles(_dir / "lib", ".jpg"));
}

TEST_F(PhotoImportTest, ImageExivCannotOpenStillRecordsItsSidecar)
{
    const std::filesystem::path image = _dir / "src/odd.exr";
    std::filesystem::create_directories(image.parent_path());
    {
        std::ofstream out(image, std::ios::binary);
        out << "not an image exiv2 knows";
    }
    PhotoUserFields fields;
    fields.rating = 4;
    ASSERT_EQ("", PhotoMetadata::writeSidecar(image.string(), fields));

    PhotoImportOptions options;
    options.sources = { (_dir / "src").string() };
    const PhotoImportResult result = runImport(options);
    EXPECT_EQ("", result.error);
    EXPECT_EQ(1u, result.added);
    EXPECT_EQ(std::vector<std::string>({ std::to_string(PhotoCatalog::modificationTime(image.string() + ".xmp")) }),
              column("SELECT sidecar_mtime_read FROM images"));
    EXPECT_EQ(std::vector<std::string>({ "4" }), column("SELECT rating FROM images"));
}

TEST_F(PhotoImportTest, CancelStopsMidwayWithAConsistentCatalog)
{
    for (int i = 0; i < 50; ++i) {
        makeJpeg("src/img" + std::to_string(i) + ".jpg", "2020:01:02 03:04:05");
    }
    PhotoImportOptions options;
    options.sources = { (_dir / "src").string() };
    options.batchSize = 10;
    options.mode = PhotoImportOptions::Mode::eCopy;
    options.destination = (_dir / "lib").string();

    PhotoImportResult result = runImport(options, [](const PhotoImportProgress& p) { return p.done < 25; });
    EXPECT_EQ("", result.error);
    EXPECT_TRUE(result.cancelled);
    EXPECT_EQ(25u, result.added);
    EXPECT_EQ(25, countRows("images"));
    EXPECT_EQ(25u, countFiles(_dir / "lib", ".jpg"));

    options.mode = PhotoImportOptions::Mode::eInPlace;
    result = runImport(options);
    EXPECT_FALSE(result.cancelled);
    EXPECT_EQ(50u, result.added);
    EXPECT_EQ(75, countRows("images"));
}

TEST_F(PhotoImportTest, CancelFromAnotherThread)
{
    for (int i = 0; i < 200; ++i) {
        makeJpeg("src/img" + std::to_string(i) + ".jpg");
    }
    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.create(_path));
    PhotoImportOptions options;
    options.sources = { (_dir / "src").string() };
    options.batchSize = 7;
    PhotoImport importer(catalog, options);
    std::atomic<std::size_t> seen { 0 };
    // The worker holds at file 20 until the cancel arrives, so the stop point is deterministic.
    ASSERT_TRUE(importer.start([&](const PhotoImportProgress& p) {
        seen.store(p.done);
        while (p.done == 20 && !importer.cancelRequested()) {
            std::this_thread::yield();
        }
        return true;
    }));
    while (seen.load() < 20) {
        std::this_thread::yield();
    }
    importer.cancel();
    const PhotoImportResult result = importer.wait();
    EXPECT_EQ("", result.error);
    EXPECT_TRUE(result.cancelled);
    EXPECT_EQ(20u, result.added);
    catalog.close();
    EXPECT_EQ(static_cast<std::int64_t>(result.added), countRows("images"));
}

TEST_F(PhotoImportTest, RescanFlagsMissingRestoresAndSidecarChanges)
{
    const std::string a = makeJpeg("src/a.jpg");
    const std::string b = makeJpeg("src/sub/b.jpg");
    PhotoImportOptions options;
    options.sources = { (_dir / "src").string() };
    ASSERT_EQ("", runImport(options).error);
    const std::string src = std::filesystem::canonical(_dir / "src").string();

    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    PhotoCatalog::RescanResult result;
    EXPECT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(0u, result.added);
    EXPECT_EQ(0u, result.markedMissing);
    EXPECT_EQ(0u, result.sidecarNewer);

    const std::string keep = (_dir / "keep.jpg").string();
    std::filesystem::rename(b, keep);
    makeJpeg("src/new.jpg");
    EXPECT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(1u, result.markedMissing);
    EXPECT_EQ(1u, result.added);
    catalog.close();
    EXPECT_EQ(std::vector<std::string>({ "b.jpg" }), column("SELECT filename FROM images WHERE missing = 1"));
    EXPECT_EQ(3, countRows("images"));

    std::filesystem::rename(keep, b);
    ASSERT_EQ("", catalog.open(_path));
    EXPECT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(1u, result.restored);
    EXPECT_EQ(0u, result.added);
    catalog.close();
    EXPECT_EQ(0u, column("SELECT filename FROM images WHERE missing = 1").size());

    PhotoUserFields fields;
    fields.rating = 2;
    ASSERT_EQ("", PhotoMetadata::writeSidecar(a, fields));
    const std::filesystem::path sidecar = PhotoMetadata::sidecarPath(a);
    std::filesystem::last_write_time(sidecar, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(5));
    ASSERT_EQ("", catalog.open(_path));
    EXPECT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(1u, result.sidecarNewer);
    catalog.close();
    EXPECT_EQ(std::vector<std::string>({ "a.jpg" }), column("SELECT filename FROM images WHERE sidecar_newer = 1"));
}

TEST_F(PhotoImportTest, RescanFollowsTakeFilesOnDisk)
{
    const std::string a = makeJpeg("src/a.jpg");
    makeJpeg("src/a.jpg.png");
    PhotoImportOptions options;
    options.sources = { (_dir / "src").string() };
    ASSERT_EQ("", runImport(options).error);
    const std::string src = std::filesystem::canonical(_dir / "src").string();
    const std::string dir = src + "/";
    auto touch = [](const std::string& path) { std::ofstream(path, std::ios::binary) << "x"; };
    const char* takesSql = "SELECT i.filename || '/' || t.name || ':' || t.latest_version FROM takes t JOIN images i ON i.id = t.image_id ORDER BY i.filename, t.name";

    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    PhotoCatalog::RescanResult result;
    ASSERT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(0u, result.takesAdded);

    touch(dir + "a.jpg.v001.ntpz");
    touch(dir + "a.jpg.v002.ntpz");
    touch(dir + "a.jpg.alt.v001.ntpz");
    touch(dir + "a.jpg.png.v005.ntpz");
    ASSERT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(3u, result.takesAdded);
    EXPECT_EQ(0u, result.takesUpdated);
    EXPECT_EQ(0u, result.takesRemoved);
    catalog.close();
    EXPECT_EQ(std::vector<std::string>({ "a.jpg/:2", "a.jpg/alt:1", "a.jpg.png/:5" }), column(takesSql));

    ASSERT_EQ("", catalog.open(_path));
    ASSERT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(0u, result.takesAdded + result.takesUpdated + result.takesRemoved);

    std::filesystem::remove(dir + "a.jpg.v002.ntpz");
    ASSERT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(1u, result.takesUpdated);
    catalog.close();
    EXPECT_EQ(std::vector<std::string>({ "a.jpg/:1", "a.jpg/alt:1", "a.jpg.png/:5" }), column(takesSql));

    ASSERT_EQ("", catalog.open(_path));
    std::filesystem::last_write_time(dir + "a.jpg.v001.ntpz", std::filesystem::file_time_type::clock::now() + std::chrono::seconds(7));
    ASSERT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(1u, result.takesUpdated);
    ASSERT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(0u, result.takesUpdated);

    std::filesystem::remove(dir + "a.jpg.v001.ntpz");
    std::filesystem::remove(dir + "a.jpg.alt.v001.ntpz");
    ASSERT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(2u, result.takesRemoved);
    catalog.close();
    EXPECT_EQ(std::vector<std::string>({ "a.jpg.png/:5" }), column(takesSql));
}

TEST_F(PhotoImportTest, RescanKeepsTakesOfAFolderItCouldNotList)
{
    if (geteuid() == 0) {
        return;
    }
    makeJpeg("src/a.jpg");
    makeJpeg("src/sub/b.jpg");
    PhotoImportOptions options;
    options.sources = { (_dir / "src").string() };
    ASSERT_EQ("", runImport(options).error);
    const std::string src = std::filesystem::canonical(_dir / "src").string();
    std::ofstream(src + "/sub/b.jpg.v001.ntpz", std::ios::binary) << "x";
    std::ofstream(src + "/a.jpg.v001.ntpz", std::ios::binary) << "x";

    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    PhotoCatalog::RescanResult result;
    ASSERT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(2u, result.takesAdded);

    ASSERT_EQ(0, chmod((src + "/sub").c_str(), 0));
    std::filesystem::remove(src + "/a.jpg.v001.ntpz");
    result = PhotoCatalog::RescanResult();
    EXPECT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(0, chmod((src + "/sub").c_str(), 0700));
    EXPECT_EQ(1u, result.takesRemoved);
    EXPECT_FALSE(result.problems.empty());
    catalog.close();
    EXPECT_EQ(std::vector<std::string>({ "b.jpg" }), column("SELECT i.filename FROM takes t JOIN images i ON i.id = t.image_id"));
}

TEST_F(PhotoImportTest, ImportRecordsTheTakesBesideTheImportedImages)
{
    makeJpeg("src/a.jpg");
    makeJpeg("src/sub/b.jpg");
    makeJpeg("other/c.jpg");
    const std::string src = std::filesystem::canonical(_dir / "src").string();
    auto touch = [](const std::string& path) { std::ofstream(path, std::ios::binary) << "x"; };
    touch(src + "/a.jpg.v001.ntpz");
    touch(src + "/a.jpg.v002.ntpz");
    touch(src + "/a.jpg.alt.v001.ntpz");
    touch(src + "/sub/b.jpg.v003.ntpz");
    touch((_dir / "other/c.jpg.v001.ntpz").string());
    const char* takesSql = "SELECT i.filename || '/' || t.name || ':' || t.latest_version FROM takes t JOIN images i ON i.id = t.image_id ORDER BY i.filename, t.name";

    PhotoImportOptions options;
    options.sources = { (_dir / "src").string() };
    const PhotoImportResult imported = runImport(options);
    ASSERT_EQ("", imported.error);
    EXPECT_EQ(2u, imported.added);
    EXPECT_TRUE(imported.problems.empty());
    EXPECT_EQ(std::vector<std::string>({ "a.jpg/:2", "a.jpg/alt:1", "b.jpg/:3" }), column(takesSql));

    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    PhotoCatalog::RescanResult result;
    ASSERT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(0u, result.takesAdded + result.takesUpdated + result.takesRemoved) << "the import recorded the takes as a rescan does";
    catalog.close();

    touch(src + "/a.jpg.v003.ntpz");
    ASSERT_EQ("", runImport(options).error);
    EXPECT_EQ(std::vector<std::string>({ "a.jpg/:3", "a.jpg/alt:1", "b.jpg/:3" }), column(takesSql)) << "importing a folder again syncs its takes";
}

TEST_F(PhotoImportTest, CopyModeNeverTakesANameThatALeftoverTakeBelongsTo)
{
    makeJpeg("card/x.jpg", "2021:05:06 07:08:09");
    const std::filesystem::path dayFolder = _dir / "lib/2021/2021-05-06";
    ASSERT_TRUE(std::filesystem::create_directories(dayFolder));
    auto touch = [](const std::filesystem::path& path) { std::ofstream(path, std::ios::binary) << "x"; };
    touch(dayFolder / "x.jpg.v001.ntpz");
    touch(dayFolder / "x_1.jpg.alt.v002.ntpz");

    PhotoImportOptions options;
    options.mode = PhotoImportOptions::Mode::eCopy;
    options.sources = { (_dir / "card").string() };
    options.destination = (_dir / "lib").string();
    const PhotoImportResult result = runImport(options);
    ASSERT_EQ("", result.error);
    EXPECT_EQ(1u, result.added);

    const std::filesystem::path day = std::filesystem::canonical(dayFolder);
    EXPECT_FALSE(std::filesystem::exists(day / "x.jpg"));
    EXPECT_FALSE(std::filesystem::exists(day / "x_1.jpg"));
    EXPECT_TRUE(std::filesystem::exists(day / "x_2.jpg"));
    EXPECT_EQ(std::vector<std::string>({ "x_2.jpg" }), column("SELECT filename FROM images"));
    EXPECT_TRUE(column("SELECT id FROM takes").empty()) << "the copy adopted a take it did not come with";
}

TEST_F(PhotoImportTest, RelocateFolderFollowsAMovedTreeIncludingSubfolders)
{
    makeJpeg("old/a.jpg");
    makeJpeg("old/sub/b.jpg");
    PhotoImportOptions options;
    options.sources = { (_dir / "old").string() };
    ASSERT_EQ("", runImport(options).error);
    const std::string oldPath = std::filesystem::canonical(_dir / "old").string();

    std::filesystem::rename(_dir / "old", _dir / "moved");
    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    EXPECT_EQ("", catalog.rescan({ oldPath }));
    catalog.close();
    EXPECT_EQ(2u, column("SELECT filename FROM images WHERE missing = 1").size());

    const std::string newPath = std::filesystem::canonical(_dir / "moved").string();
    ASSERT_EQ("", catalog.open(_path));
    EXPECT_EQ("", catalog.relocateFolder(oldPath, newPath));
    catalog.close();
    EXPECT_EQ(0u, column("SELECT filename FROM images WHERE missing = 1").size());
    EXPECT_EQ(std::vector<std::string>({ newPath, newPath + "/sub" }), column("SELECT path FROM folders ORDER BY path"));
}

TEST_F(PhotoImportTest, RelocateRefusesAFolderMissingAFileAndChangesNothing)
{
    makeJpeg("old/a.jpg");
    makeJpeg("old/z.jpg");
    PhotoImportOptions options;
    options.sources = { (_dir / "old").string() };
    ASSERT_EQ("", runImport(options).error);
    const std::string oldPath = std::filesystem::canonical(_dir / "old").string();
    makeJpeg("other/a.jpg");
    const std::string other = std::filesystem::canonical(_dir / "other").string();

    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    const std::string error = catalog.relocateFolder(oldPath, other);
    EXPECT_NE(std::string::npos, error.find(other + "/z.jpg"));
    EXPECT_NE("", catalog.relocateFolder(oldPath, oldPath + "/sub"));
    catalog.close();
    EXPECT_EQ(std::vector<std::string>({ oldPath }), column("SELECT path FROM folders"));
}

namespace {
class PhotoMetadataEditTest : public PhotoCatalogTest {
protected:
    void SetUp() override
    {
        PhotoCatalogTest::SetUp();
        _a = makeJpeg("src/a.jpg");
        _b = makeJpeg("src/b.jpg");
        PhotoImportOptions options;
        options.sources = { (_dir / "src").string() };
        ASSERT_EQ("", runImport(options).error);
        _src = std::filesystem::canonical(_dir / "src").string();
        _idA = idOf("a.jpg");
        _idB = idOf("b.jpg");
    }

    std::int64_t idOf(const std::string& filename)
    {
        const std::vector<std::string> ids = column("SELECT id FROM images WHERE filename = '" + filename + "'");
        return ids.empty() ? 0 : std::stoll(ids[0]);
    }

    void execSql(const std::string& sql)
    {
        sqlite3* db = nullptr;
        ASSERT_EQ(SQLITE_OK, sqlite3_open_v2(_path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr));
        EXPECT_EQ(SQLITE_OK, sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr));
        sqlite3_close(db);
    }

    std::string _a, _b, _src;
    std::int64_t _idA = 0, _idB = 0;
};
} // namespace

TEST_F(PhotoMetadataEditTest, SettersNotifyOncePerCallAndWriteNoSidecar)
{
    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    std::vector<PhotoCatalog::Change> seen;
    const std::uint64_t token = catalog.subscribe([&seen](const PhotoCatalog::Change& c) { seen.push_back(c); });

    const std::vector<std::int64_t> both = { _idA, _idB };
    EXPECT_EQ("", catalog.setRating(PhotoCatalog::ItemKind::eImage, both, 4));
    ASSERT_EQ(1u, seen.size());
    EXPECT_EQ(both, seen[0].ids);
    EXPECT_EQ(unsigned(PhotoCatalog::eFieldRating), seen[0].fields);

    EXPECT_EQ("", catalog.setPick(PhotoCatalog::ItemKind::eImage, { _idA }, -1));
    EXPECT_EQ("", catalog.setLabel(PhotoCatalog::ItemKind::eImage, { _idA }, PhotoColorLabel::eGreen));
    EXPECT_EQ("", catalog.setTitle({ _idA }, "Title"));
    EXPECT_EQ("", catalog.setCaption({ _idA }, "Caption"));
    EXPECT_EQ("", catalog.addKeywords({ _idA, _idB }, { "Places|France|Paris", "Pets" }));
    EXPECT_EQ("", catalog.removeKeywords({ _idB }, { "Pets", "Unknown|Path" }));
    ASSERT_EQ(7u, seen.size());
    EXPECT_EQ(unsigned(PhotoCatalog::eFieldKeywords), seen[5].fields);
    EXPECT_EQ(std::vector<std::int64_t>({ _idA }), seen[1].ids);

    EXPECT_NE("", catalog.setRating(PhotoCatalog::ItemKind::eImage, { _idA, 9999 }, 1));
    EXPECT_NE("", catalog.setRating(PhotoCatalog::ItemKind::eImage, { _idA }, 6));
    EXPECT_EQ(7u, seen.size());

    catalog.unsubscribe(token);
    EXPECT_EQ("", catalog.setRating(PhotoCatalog::ItemKind::eImage, { _idA }, 5));
    EXPECT_EQ(7u, seen.size());
    catalog.close();

    EXPECT_FALSE(std::filesystem::exists(PhotoMetadata::sidecarPath(_a)));
    EXPECT_FALSE(std::filesystem::exists(PhotoMetadata::sidecarPath(_b)));
    EXPECT_EQ(std::vector<std::string>({ "5", "4" }), column("SELECT rating FROM images ORDER BY filename"));
    EXPECT_EQ(std::vector<std::string>({ "Paris" }), column("SELECT k.name FROM image_keywords ik JOIN keywords k ON k.id = ik.keyword_id WHERE ik.image_id = " + std::to_string(_idB)));
}

TEST_F(PhotoMetadataEditTest, SaveWritesSidecarAndReadTakesExternalEdits)
{
    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    ASSERT_EQ("", catalog.setRating(PhotoCatalog::ItemKind::eImage, { _idA }, 3));
    ASSERT_EQ("", catalog.setPick(PhotoCatalog::ItemKind::eImage, { _idA }, 1));
    ASSERT_EQ("", catalog.setLabel(PhotoCatalog::ItemKind::eImage, { _idA }, PhotoColorLabel::eBlue));
    ASSERT_EQ("", catalog.setTitle({ _idA }, "Harbour"));
    ASSERT_EQ("", catalog.setCaption({ _idA }, "Morning"));
    ASSERT_EQ("", catalog.addKeywords({ _idA }, { "Places|France|Paris" }));
    EXPECT_FALSE(std::filesystem::exists(PhotoMetadata::sidecarPath(_a)));

    std::vector<PhotoCatalog::Change> seen;
    catalog.subscribe([&seen](const PhotoCatalog::Change& c) { seen.push_back(c); });
    PhotoCatalog::SidecarResult result;
    EXPECT_EQ("", catalog.saveMetadataToFile(PhotoCatalog::ItemKind::eImage, { _idA, 9999 }, &result));
    EXPECT_EQ(std::vector<std::int64_t>({ _idA }), result.succeeded);
    ASSERT_EQ(1u, result.failures.size());
    EXPECT_EQ(9999, result.failures[0].first);
    ASSERT_EQ(1u, seen.size());
    EXPECT_EQ(unsigned(PhotoCatalog::eFieldSidecarState), seen[0].fields);
    EXPECT_FALSE(std::filesystem::exists(PhotoMetadata::sidecarPath(_b)));

    const PhotoMetadata saved = PhotoMetadata::read(_a);
    ASSERT_TRUE(saved.hasSidecar);
    EXPECT_EQ(3, saved.user.rating.value_or(-1));
    EXPECT_TRUE(saved.user.picked);
    EXPECT_TRUE(saved.user.colorLabel == PhotoColorLabel::eBlue);
    EXPECT_EQ("Harbour", saved.user.title);
    EXPECT_EQ("Morning", saved.user.caption);
    EXPECT_EQ(std::vector<std::string>({ "Places|France|Paris" }), saved.user.hierarchicalKeywords);

    PhotoUserFields edited;
    edited.rating = 1;
    edited.rejected = true;
    edited.title = "Edited";
    edited.hierarchicalKeywords = { "Trips|Rome" };
    edited.keywords = { "Trips", "Rome" };
    ASSERT_EQ("", PhotoMetadata::writeSidecar(_a, edited));
    std::filesystem::last_write_time(PhotoMetadata::sidecarPath(_a), std::filesystem::file_time_type::clock::now() + std::chrono::seconds(5));
    PhotoCatalog::RescanResult rescan;
    ASSERT_EQ("", catalog.rescan({ _src }, &rescan));
    EXPECT_EQ(1u, rescan.sidecarNewer);

    seen.clear();
    EXPECT_EQ("", catalog.readMetadataFromFile(PhotoCatalog::ItemKind::eImage, { _idA }, &result));
    EXPECT_EQ(std::vector<std::int64_t>({ _idA }), result.succeeded);
    EXPECT_EQ(0u, result.failures.size());
    EXPECT_EQ(1u, seen.size());
    EXPECT_EQ("", catalog.readMetadataFromFile(PhotoCatalog::ItemKind::eImage, { _idB }, &result));
    EXPECT_EQ(1u, result.failures.size());
    catalog.close();

    const std::string where = " WHERE id = " + std::to_string(_idA);
    // A reject is stored as xmp:Rating -1, which drops the rating.
    EXPECT_EQ(std::vector<std::string>({ "0" }), column("SELECT rating FROM images" + where));
    EXPECT_EQ(std::vector<std::string>({ "-1" }), column("SELECT pick FROM images" + where));
    EXPECT_EQ(std::vector<std::string>({ "0" }), column("SELECT label FROM images" + where));
    EXPECT_EQ(std::vector<std::string>({ "Edited" }), column("SELECT title FROM images" + where));
    EXPECT_EQ(std::vector<std::string>({ "" }), column("SELECT caption FROM images" + where));
    EXPECT_EQ(std::vector<std::string>({ "0" }), column("SELECT sidecar_newer FROM images" + where));
    EXPECT_EQ(std::vector<std::string>({ "Rome" }), column("SELECT k.name FROM image_keywords ik JOIN keywords k ON k.id = ik.keyword_id WHERE ik.image_id = " + std::to_string(_idA)));
    EXPECT_EQ(std::vector<std::string>({ std::to_string(PhotoCatalog::modificationTime(PhotoMetadata::sidecarPath(_a))) }), column("SELECT sidecar_mtime_read FROM images" + where));
}

TEST_F(PhotoMetadataEditTest, MixedImageAndTakeEditIsOneTransaction)
{
    execSql("INSERT INTO takes (id, image_id, name) VALUES (1, " + std::to_string(_idA) + ", 'alt')");
    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    std::vector<PhotoCatalog::Change> seen;
    catalog.subscribe([&seen](const PhotoCatalog::Change& c) { seen.push_back(c); });

    EXPECT_EQ("", catalog.setRating({ _idA, _idB }, { 1 }, 4));
    ASSERT_EQ(2u, seen.size());
    EXPECT_EQ(PhotoCatalog::ItemKind::eImage, seen[0].kind);
    EXPECT_EQ(PhotoCatalog::ItemKind::eTake, seen[1].kind);

    EXPECT_NE("", catalog.setRating({ _idA }, { 1, 99 }, 1));
    EXPECT_EQ(2u, seen.size());

    EXPECT_EQ("", catalog.setPick({ _idA }, { 1 }, 1));
    EXPECT_EQ("", catalog.setLabel({ _idA }, { 1 }, PhotoColorLabel::eRed));
    EXPECT_EQ(6u, seen.size());
    // The catalog holds an exclusive lock while open, so read back only after closing.
    catalog.close();

    EXPECT_EQ(std::vector<std::string>({ "4" }), column("SELECT rating FROM takes WHERE id = 1"));
    EXPECT_EQ(std::vector<std::string>({ "4", "4" }), column("SELECT rating FROM images ORDER BY filename"));
}

TEST_F(PhotoMetadataEditTest, TakesHaveTheirOwnRatingPickLabelAndSidecar)
{
    execSql("INSERT INTO takes (id, image_id, name) VALUES (1, " + std::to_string(_idA) + ", 'alt')");
    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    EXPECT_EQ("", catalog.setRating(PhotoCatalog::ItemKind::eTake, { 1 }, 2));
    EXPECT_EQ("", catalog.setPick(PhotoCatalog::ItemKind::eTake, { 1 }, 1));
    EXPECT_NE("", catalog.setRating(PhotoCatalog::ItemKind::eTake, { 2 }, 2));

    PhotoCatalog::SidecarResult result;
    EXPECT_EQ("", catalog.saveMetadataToFile(PhotoCatalog::ItemKind::eTake, { 1 }, &result));
    EXPECT_EQ(1u, result.succeeded.size());
    const std::string takeSidecar = PhotoMetadata::takeSidecarPath(_a, "alt");
    EXPECT_EQ(_a + ".alt.xmp", takeSidecar);
    ASSERT_TRUE(std::filesystem::exists(takeSidecar));
    EXPECT_FALSE(std::filesystem::exists(PhotoMetadata::sidecarPath(_a)));

    PhotoUserFields edited;
    edited.rating = 5;
    ASSERT_EQ("", PhotoMetadata::writeSidecar(_a + ".alt", edited));
    EXPECT_EQ("", catalog.readMetadataFromFile(PhotoCatalog::ItemKind::eTake, { 1 }, &result));
    EXPECT_EQ(1u, result.succeeded.size());
    catalog.close();
    EXPECT_EQ(std::vector<std::string>({ "5" }), column("SELECT rating FROM takes"));
    EXPECT_EQ(std::vector<std::string>({ "0" }), column("SELECT pick FROM takes"));
}

TEST_F(PhotoMetadataEditTest, SidecarTransferUnderALeaseCoversImagesAndTakesAndStops)
{
    execSql("INSERT INTO takes (id, image_id, name) VALUES (1, " + std::to_string(_idA) + ", 'alt')");
    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    ASSERT_EQ("", catalog.setRating(PhotoCatalog::ItemKind::eImage, { _idA, _idB }, 2));
    ASSERT_EQ("", catalog.setRating(PhotoCatalog::ItemKind::eTake, { 1 }, 4));
    std::vector<PhotoCatalog::Change> seen;
    catalog.subscribe([&seen](const PhotoCatalog::Change& c) { seen.push_back(c); });

    std::vector<std::pair<std::size_t, std::size_t>> steps;
    PhotoCatalog::SidecarProgress progress;
    progress.step = [&steps](std::size_t done, std::size_t total) { steps.emplace_back(done, total); };
    PhotoCatalog::SidecarResult images;
    PhotoCatalog::SidecarResult takes;
    {
        PhotoCatalog::ImportLease lease(catalog);
        ASSERT_TRUE(lease.ok());
        EXPECT_EQ("", catalog.transferSidecars(PhotoCatalog::SidecarTransfer::eSaveToFile, { _idA, _idB, _idA }, { 1 }, &images, &takes, lease, progress));
        EXPECT_FALSE(lease.ok());
    }
    EXPECT_EQ(std::vector<std::int64_t>({ _idA, _idB }), images.succeeded);
    EXPECT_EQ(std::vector<std::int64_t>({ 1 }), takes.succeeded);
    EXPECT_EQ((std::vector<std::pair<std::size_t, std::size_t>>({ { 0, 3 }, { 1, 3 }, { 2, 3 } })), steps);
    EXPECT_TRUE(std::filesystem::exists(PhotoMetadata::sidecarPath(_a)));
    EXPECT_TRUE(std::filesystem::exists(PhotoMetadata::sidecarPath(_b)));
    EXPECT_TRUE(std::filesystem::exists(PhotoMetadata::takeSidecarPath(_a, "alt")));
    ASSERT_EQ(1u, seen.size());
    EXPECT_EQ(PhotoCatalog::ItemKind::eImage, seen[0].kind);

    PhotoUserFields edited;
    edited.rating = 5;
    ASSERT_EQ("", PhotoMetadata::writeSidecar(_a, edited));
    ASSERT_EQ("", PhotoMetadata::writeSidecar(_b, edited));
    ASSERT_EQ("", PhotoMetadata::writeSidecar(_a + ".alt", edited));
    std::atomic<bool> cancel { false };
    steps.clear();
    seen.clear();
    progress.cancel = &cancel;
    progress.step = [&steps, &cancel](std::size_t done, std::size_t total) {
        steps.emplace_back(done, total);
        cancel.store(true);
    };
    {
        PhotoCatalog::ImportLease lease(catalog);
        ASSERT_TRUE(lease.ok());
        EXPECT_EQ("", catalog.transferSidecars(PhotoCatalog::SidecarTransfer::eReadFromFile, { _idA, _idB }, { 1 }, &images, &takes, lease, progress));
    }
    EXPECT_EQ(std::vector<std::int64_t>({ _idA }), images.succeeded);
    EXPECT_TRUE(takes.succeeded.empty());
    EXPECT_EQ((std::vector<std::pair<std::size_t, std::size_t>>({ { 0, 3 } })), steps);
    ASSERT_EQ(1u, seen.size());
    EXPECT_EQ(std::vector<std::int64_t>({ _idA }), seen[0].ids);

    PhotoCatalog::ImportLease other(catalog);
    ASSERT_TRUE(other.ok());
    PhotoCatalog::ImportLease refused(catalog);
    EXPECT_EQ(PhotoCatalog::busyError(), catalog.transferSidecars(PhotoCatalog::SidecarTransfer::eSaveToFile, { _idA }, {}, &images, &takes, refused, PhotoCatalog::SidecarProgress()));
    other.release();
    catalog.close();

    EXPECT_EQ(std::vector<std::string>({ "5", "2" }), column("SELECT rating FROM images ORDER BY filename"));
    EXPECT_EQ(std::vector<std::string>({ "4" }), column("SELECT rating FROM takes"));
}

TEST_F(PhotoImportTest, GpsIsStoredOnImport)
{
    const std::string located = makeJpeg("src/gps.jpg");
    {
        auto image = Exiv2::ImageFactory::open(located);
        image->readMetadata();
        Exiv2::ExifData& exif = image->exifData();
        exif["Exif.GPSInfo.GPSLatitudeRef"] = "S";
        exif["Exif.GPSInfo.GPSLatitude"] = "10/1 30/1 0/1";
        exif["Exif.GPSInfo.GPSLongitudeRef"] = "E";
        exif["Exif.GPSInfo.GPSLongitude"] = "20/1 0/1 0/1";
        exif["Exif.GPSInfo.GPSAltitude"] = "35/1";
        image->writeMetadata();
    }
    makeJpeg("src/plain.jpg");
    PhotoImportOptions options;
    options.sources = { (_dir / "src").string() };
    ASSERT_EQ("", runImport(options).error);
    EXPECT_EQ(std::vector<std::string>({ "-10.5" }), column("SELECT latitude FROM images WHERE filename = 'gps.jpg'"));
    EXPECT_EQ(std::vector<std::string>({ "20.0" }), column("SELECT longitude FROM images WHERE filename = 'gps.jpg'"));
    EXPECT_EQ(std::vector<std::string>({ "35.0" }), column("SELECT altitude FROM images WHERE filename = 'gps.jpg'"));
    EXPECT_EQ(std::vector<std::string>({ "plain.jpg" }), column("SELECT filename FROM images WHERE latitude IS NULL AND longitude IS NULL AND altitude IS NULL"));
}

TEST_F(PhotoImportTest, CopyRefusesADateFolderThatIsASymlinkOutOfTheDestination)
{
    makeJpeg("card/x.jpg", "2021:05:06 07:08:09");
    std::filesystem::create_directories(_dir / "lib");
    std::filesystem::create_directories(_dir / "outside");
    std::filesystem::create_directory_symlink(_dir / "outside", _dir / "lib/2021");

    PhotoImportOptions options;
    options.mode = PhotoImportOptions::Mode::eCopy;
    options.sources = { (_dir / "card").string() };
    options.destination = (_dir / "lib").string();
    const PhotoImportResult result = runImport(options);
    EXPECT_EQ("", result.error);
    EXPECT_EQ(0u, result.added);
    EXPECT_EQ(1u, result.problems.size());
    EXPECT_TRUE(std::filesystem::is_empty(_dir / "outside"));
    EXPECT_EQ(0, countRows("images"));
}

TEST_F(PhotoImportTest, RescanLeavesTheFlagWhenTheFileCannotBeChecked)
{
    if (geteuid() == 0) {
        return;
    }
    const std::string a = makeJpeg("outer/src/a.jpg");
    const std::string b = makeJpeg("outer/src/sub/b.jpg");
    PhotoImportOptions options;
    options.sources = { (_dir / "outer/src").string() };
    ASSERT_EQ("", runImport(options).error);
    const std::string src = std::filesystem::canonical(_dir / "outer/src").string();

    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    PhotoCatalog::RescanResult result;
    ASSERT_EQ(0, chmod((src + "/sub").c_str(), 0));
    EXPECT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(0u, result.markedMissing);
    EXPECT_FALSE(result.problems.empty());

    ASSERT_EQ(0, chmod((src + "/sub").c_str(), 0700));
    ASSERT_EQ(0, chmod((_dir / "outer").c_str(), 0));
    result = PhotoCatalog::RescanResult();
    EXPECT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(0, chmod((_dir / "outer").c_str(), 0700));
    EXPECT_EQ(0u, result.markedMissing);
    EXPECT_FALSE(result.problems.empty());
    catalog.close();
    EXPECT_EQ(0u, column("SELECT filename FROM images WHERE missing = 1").size());
}

TEST_F(PhotoImportTest, RescanMarksADirectoryAtAnImagePathMissing)
{
    const std::string a = makeJpeg("src/a.jpg");
    PhotoImportOptions options;
    options.sources = { (_dir / "src").string() };
    ASSERT_EQ("", runImport(options).error);
    const std::string src = std::filesystem::canonical(_dir / "src").string();
    std::filesystem::remove(a);
    std::filesystem::create_directory(a);

    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    PhotoCatalog::RescanResult result;
    EXPECT_EQ("", catalog.rescan({ src }, &result));
    EXPECT_EQ(1u, result.markedMissing);
}

TEST_F(PhotoMetadataEditTest, CatalogIsBusyWhileAnImportHoldsIt)
{
    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    {
        PhotoCatalog::ImageWriter writer(catalog);
        ASSERT_EQ("", writer.error());
        const std::string busy = "catalog busy: import in progress";
        EXPECT_EQ(busy, catalog.setRating(PhotoCatalog::ItemKind::eImage, { _idA }, 3));
        EXPECT_EQ(busy, catalog.setTitle({ _idA }, "x"));
        EXPECT_EQ(busy, catalog.addKeywords({ _idA }, { "k" }));
        EXPECT_EQ(busy, catalog.saveMetadataToFile(PhotoCatalog::ItemKind::eImage, { _idA }));
        EXPECT_EQ(busy, catalog.readMetadataFromFile(PhotoCatalog::ItemKind::eImage, { _idA }));
        EXPECT_EQ(busy, catalog.rescan({ _src }));
        EXPECT_EQ(busy, catalog.relocateFolder(_src, _src + "x"));
        EXPECT_EQ(busy, catalog.close());
        EXPECT_EQ(busy, catalog.open(_path));
        EXPECT_TRUE(catalog.isOpen());
        PhotoCatalog::ImageWriter second(catalog);
        EXPECT_EQ(busy, second.error());
    }
    EXPECT_EQ("", catalog.setRating(PhotoCatalog::ItemKind::eImage, { _idA }, 3));
}

TEST_F(PhotoMetadataEditTest, ChangeCallbackMayCallBackIntoTheCatalog)
{
    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    std::vector<std::string> nested;
    int calls = 0;
    catalog.subscribe([&](const PhotoCatalog::Change& change) {
        if (++calls > 1) {
            return;
        }
        nested.push_back(catalog.setTitle(change.ids, "from callback"));
        nested.push_back(catalog.saveMetadataToFile(PhotoCatalog::ItemKind::eImage, change.ids));
    });
    EXPECT_EQ("", catalog.setRating(PhotoCatalog::ItemKind::eImage, { _idA }, 4));
    ASSERT_EQ(2u, nested.size());
    EXPECT_EQ("", nested[0]);
    EXPECT_EQ("", nested[1]);
}

TEST_F(PhotoMetadataEditTest, CatalogIsBusyThroughoutAnImportIncludingBeforeItsWriter)
{
    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    PhotoImportOptions options;
    options.sources = { _src };
    PhotoImport importer(catalog, options);
    std::vector<std::string> seen;
    const PhotoImportResult result = importer.run([&](const PhotoImportProgress&) {
        seen.push_back(catalog.close());
        seen.push_back(catalog.open(_path));
        seen.push_back(catalog.setRating(PhotoCatalog::ItemKind::eImage, { _idA }, 2));
        seen.push_back(catalog.rescan({ _src }));
        seen.push_back(catalog.isOpen() ? "open" : "closed");
        return true;
    });
    EXPECT_EQ("", result.error);
    const std::size_t perCallback = 5;
    ASSERT_GE(seen.size(), 2 * perCallback);
    ASSERT_EQ(0u, seen.size() % perCallback);
    for (std::size_t i = 0; i < seen.size(); ++i) {
        if (i % perCallback < 4) {
            EXPECT_EQ("catalog busy: import in progress", seen[i]) << i;
        } else {
            EXPECT_EQ("open", seen[i]) << i;
        }
    }
    EXPECT_EQ("", catalog.setRating(PhotoCatalog::ItemKind::eImage, { _idA }, 2));
}

TEST_F(PhotoMetadataEditTest, UnparseableSidecarIsAFailureAndChangesNothing)
{
    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    ASSERT_EQ("", catalog.setRating(PhotoCatalog::ItemKind::eImage, { _idA }, 3));
    ASSERT_EQ("", catalog.setTitle({ _idA }, "Keep"));
    {
        std::ofstream out(PhotoMetadata::sidecarPath(_a), std::ios::binary);
        out << "this is not xmp";
    }
    PhotoCatalog::SidecarResult result;
    EXPECT_EQ("", catalog.readMetadataFromFile(PhotoCatalog::ItemKind::eImage, { _idA }, &result));
    EXPECT_TRUE(result.succeeded.empty());
    ASSERT_EQ(1u, result.failures.size());
    EXPECT_EQ(_idA, result.failures[0].first);
    catalog.close();
    const std::string where = " WHERE id = " + std::to_string(_idA);
    EXPECT_EQ(std::vector<std::string>({ "3" }), column("SELECT rating FROM images" + where));
    EXPECT_EQ(std::vector<std::string>({ "Keep" }), column("SELECT title FROM images" + where));
    EXPECT_EQ(std::vector<std::string>({ "0" }), column("SELECT sidecar_mtime_read FROM images" + where));
}

TEST_F(PhotoMetadataEditTest, ReadMetadataFromFileRefreshesTheLocation)
{
    execSql("UPDATE images SET latitude = 5, longitude = 6, altitude = 7 WHERE id = " + std::to_string(_idA));
    PhotoUserFields fields;
    fields.rating = 2;
    ASSERT_EQ("", PhotoMetadata::writeSidecar(_a, fields));
    PhotoCatalog catalog;
    ASSERT_EQ("", catalog.open(_path));
    PhotoCatalog::SidecarResult result;
    EXPECT_EQ("", catalog.readMetadataFromFile(PhotoCatalog::ItemKind::eImage, { _idA }, &result));
    ASSERT_EQ(1u, result.succeeded.size());
    catalog.close();
    EXPECT_EQ(std::vector<std::string>({ "1" }),
              column("SELECT latitude IS NULL AND longitude IS NULL AND altitude IS NULL FROM images WHERE id = " + std::to_string(_idA)));
}

TEST_F(PhotoCatalogPerf, Import10k)
{
    const std::filesystem::path src = _dir / "src";
    for (int folder = 0; folder < 10; ++folder) {
        const std::filesystem::path sub = src / ("d" + std::to_string(folder));
        std::filesystem::create_directories(sub);
        for (int i = 0; i < 1000; ++i) {
            std::ofstream out(sub / ("img" + std::to_string(i) + ".jpg"), std::ios::binary);
            out.write(tinyJpeg().constData(), tinyJpeg().size());
        }
    }
    PhotoImportOptions options;
    options.sources = { src.string() };

    const auto started = std::chrono::steady_clock::now();
    const PhotoImportResult result = runImport(options);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();

    EXPECT_EQ("", result.error);
    EXPECT_EQ(10000u, result.added);
    EXPECT_LT(seconds, 60.) << "import took " << seconds << " s";
    EXPECT_EQ(10000, countRows("images"));
}

namespace {

class PhotoCatalogReadTest : public PhotoCatalogTest {
protected:
    void SetUp() override
    {
        PhotoCatalogTest::SetUp();
        ASSERT_EQ("", _catalog.create(_path));
        PhotoCatalog::ImageWriter writer(_catalog);
        ASSERT_EQ("", writer.begin());
        add(writer, "a", "b.jpg");
        add(writer, "a", "a.jpg");
        add(writer, "a/sub", "c.jpg");
        add(writer, "a/subway", "d.jpg");
        add(writer, "z", "e.jpg");
        ASSERT_EQ("", writer.commit());
    }

    void add(PhotoCatalog::ImageWriter& writer, const std::string& folder, const std::string& filename)
    {
        PhotoCatalog::ImageRecord record;
        record.folder = (_dir / folder).string();
        record.filename = filename;
        bool inserted = false;
        ASSERT_EQ("", writer.insert(record, &inserted));
        ASSERT_TRUE(inserted);
    }

    std::int64_t folderId(const std::string& relative)
    {
        std::vector<PhotoCatalog::FolderRow> folders;
        EXPECT_EQ("", _catalog.listFolders(&folders));
        for (const PhotoCatalog::FolderRow& f : folders) {
            if (f.path == (_dir / relative).string()) {
                return f.id;
            }
        }
        ADD_FAILURE() << "no folder " << relative;
        return 0;
    }

    static std::vector<std::string> names(const std::vector<PhotoCatalog::ImageRow>& rows)
    {
        std::vector<std::string> out;
        for (const PhotoCatalog::ImageRow& r : rows) {
            out.push_back(r.filename);
        }
        return out;
    }

    PhotoCatalog _catalog;
};

} // namespace

TEST_F(PhotoCatalogReadTest, ListImagesIsSortedAndFilteredByFolder)
{
    std::vector<PhotoCatalog::ImageRow> rows;
    ASSERT_EQ("", _catalog.listImages(0, true, &rows));
    EXPECT_EQ((std::vector<std::string> { "a.jpg", "b.jpg", "c.jpg", "d.jpg", "e.jpg" }), names(rows));
    EXPECT_EQ((_dir / "a").string(), rows[0].folder);

    ASSERT_EQ("", _catalog.listImages(folderId("a"), false, &rows));
    EXPECT_EQ((std::vector<std::string> { "a.jpg", "b.jpg" }), names(rows));

    ASSERT_EQ("", _catalog.listImages(folderId("a"), true, &rows));
    EXPECT_EQ((std::vector<std::string> { "a.jpg", "b.jpg", "c.jpg", "d.jpg" }), names(rows)) << "a/subway is not under a/sub";

    ASSERT_EQ("", _catalog.listImages(folderId("a/sub"), true, &rows));
    EXPECT_EQ((std::vector<std::string> { "c.jpg" }), names(rows));
}

TEST_F(PhotoCatalogReadTest, RowsCarryEditsAndTakeCounts)
{
    std::vector<PhotoCatalog::ImageRow> rows;
    ASSERT_EQ("", _catalog.listImages(0, true, &rows));
    const std::int64_t id = rows[0].id;
    EXPECT_EQ(0, rows[0].rating);
    EXPECT_EQ(0, rows[0].takeCount);

    ASSERT_EQ("", _catalog.setRating(PhotoCatalog::ItemKind::eImage, { id }, 4));
    ASSERT_EQ("", _catalog.setPick(PhotoCatalog::ItemKind::eImage, { id }, -1));
    ASSERT_EQ("", _catalog.setLabel(PhotoCatalog::ItemKind::eImage, { id }, PhotoColorLabel::eBlue));
    std::int64_t mainTake = 0;
    std::int64_t bwTake = 0;
    ASSERT_EQ("", _catalog.setTakeLatestVersion(id, "", 1, &mainTake));
    ASSERT_EQ("", _catalog.setTakeLatestVersion(id, "bw", 3, &bwTake));
    ASSERT_EQ("", _catalog.setRating(PhotoCatalog::ItemKind::eTake, { bwTake }, 2));

    PhotoCatalog::ImageRow row;
    bool found = false;
    ASSERT_EQ("", _catalog.imageRow(id, &row, &found));
    ASSERT_TRUE(found);
    EXPECT_EQ("a.jpg", row.filename);
    EXPECT_EQ(4, row.rating);
    EXPECT_EQ(-1, row.pick);
    EXPECT_EQ(PhotoColorLabel::eBlue, row.label);
    EXPECT_EQ(2, row.takeCount);
    EXPECT_FALSE(row.missing);

    ASSERT_EQ("", _catalog.imageRow(99999, &row, &found));
    EXPECT_FALSE(found);

    std::vector<PhotoCatalog::TakeRow> takes;
    ASSERT_EQ("", _catalog.takesOfImage(id, &takes));
    ASSERT_EQ(2u, takes.size());
    EXPECT_EQ("", takes[0].name);
    EXPECT_EQ(mainTake, takes[0].id);
    EXPECT_EQ("bw", takes[1].name);
    EXPECT_EQ(3, takes[1].latestVersion);
    EXPECT_EQ(2, takes[1].rating);
}

TEST_F(PhotoCatalogReadTest, TakesNeedingThumbnailFollowTheCursorAndStoredThumbnails)
{
    std::vector<PhotoCatalog::ImageRow> rows;
    ASSERT_EQ("", _catalog.listImages(0, true, &rows));
    const std::int64_t image = rows[0].id;
    std::int64_t t1 = 0;
    std::int64_t t2 = 0;
    std::int64_t t3 = 0;
    std::int64_t noFile = 0;
    std::int64_t t4 = 0;
    ASSERT_EQ("", _catalog.setTakeLatestVersion(image, "", 1, &t1));
    ASSERT_EQ("", _catalog.setTakeLatestVersion(image, "a", 2, &t2));
    ASSERT_EQ("", _catalog.setTakeLatestVersion(image, "b", 3, &t3));
    ASSERT_EQ("", _catalog.setTakeLatestVersion(image, "none", 0, &noFile));
    ASSERT_EQ("", _catalog.setTakeLatestVersion(rows[1].id, "", 4, &t4));

    ASSERT_EQ("", _catalog.storeThumbnail(image, t2, PhotoThumbnailRenderer::kLongEdge, "k", "x"));
    ASSERT_EQ("", _catalog.storeThumbnail(image, t3, 256, "k", "x"));

    std::vector<PhotoCatalog::TakeThumbnailWork> work;
    ASSERT_EQ("", _catalog.takesNeedingThumbnail(0, 100, &work));
    ASSERT_EQ(3u, work.size());
    EXPECT_EQ(t1, work[0].takeId);
    EXPECT_EQ(image, work[0].imageId);
    EXPECT_EQ(1, work[0].latestVersion);
    EXPECT_EQ(t3, work[1].takeId) << "a thumbnail at another size does not count";
    EXPECT_EQ(3, work[1].latestVersion);
    EXPECT_EQ(t4, work[2].takeId);
    EXPECT_EQ(rows[1].id, work[2].imageId);

    ASSERT_EQ("", _catalog.takesNeedingThumbnail(0, 2, &work));
    ASSERT_EQ(2u, work.size());
    EXPECT_EQ(t3, work[1].takeId);

    ASSERT_EQ("", _catalog.takesNeedingThumbnail(t3, 100, &work));
    ASSERT_EQ(1u, work.size());
    EXPECT_EQ(t4, work[0].takeId);

    ASSERT_EQ("", _catalog.setTakeLatestVersion(image, "a", 3, &t2, true));
    ASSERT_EQ("", _catalog.takesNeedingThumbnail(t1, 100, &work));
    ASSERT_EQ(3u, work.size());
    EXPECT_EQ(t2, work[0].takeId) << "a changed take lost its thumbnail";

    std::int64_t count = -1;
    std::int64_t last = -1;
    bool done = false;
    ASSERT_EQ("", _catalog.countTakesNeedingThumbnail(0, 100, &count, &last, &done));
    EXPECT_EQ(4, count);
    EXPECT_EQ(t4, last);
    EXPECT_TRUE(done);
    ASSERT_EQ("", _catalog.countTakesNeedingThumbnail(t3, 100, &count, &last, &done));
    EXPECT_EQ(1, count);
    ASSERT_EQ("", _catalog.countTakesNeedingThumbnail(0, 2, &count, &last, &done));
    EXPECT_EQ(2, count);
    EXPECT_EQ(t2, last);
    EXPECT_FALSE(done);
    ASSERT_EQ("", _catalog.countTakesNeedingThumbnail(t2, 2, &count, &last, &done));
    EXPECT_EQ(1, count) << "the window covers the take without a file, which does not count";
    EXPECT_EQ(noFile, last);
    EXPECT_FALSE(done);
    ASSERT_EQ("", _catalog.countTakesNeedingThumbnail(noFile, 2, &count, &last, &done));
    EXPECT_EQ(1, count);
    EXPECT_EQ(t4, last);
    EXPECT_TRUE(done);
    ASSERT_EQ("", _catalog.countTakesNeedingThumbnail(t4, 2, &count, &last, &done));
    EXPECT_EQ(0, count);
    EXPECT_EQ(t4, last);
    EXPECT_TRUE(done);

    ASSERT_EQ("", _catalog.imageTakesNeedingThumbnail(image, &work));
    ASSERT_EQ(3u, work.size()) << "the take without a file never needs one";
    EXPECT_EQ(t1, work[0].takeId);
    EXPECT_EQ(t2, work[1].takeId);
    EXPECT_EQ(t3, work[2].takeId);
    ASSERT_EQ("", _catalog.imageTakesNeedingThumbnail(rows[1].id, &work));
    ASSERT_EQ(1u, work.size());
    EXPECT_EQ(t4, work[0].takeId);

    ASSERT_EQ("", _catalog.storeThumbnail(image, t1, PhotoThumbnailRenderer::kLongEdge, "k", "x"));
    ASSERT_EQ("", _catalog.storeThumbnail(image, t2, PhotoThumbnailRenderer::kLongEdge, "k", "x"));
    ASSERT_EQ("", _catalog.storeThumbnail(image, t3, PhotoThumbnailRenderer::kLongEdge, "k", "x"));
    ASSERT_EQ("", _catalog.storeThumbnail(rows[1].id, t4, PhotoThumbnailRenderer::kLongEdge, "k", "x"));
    ASSERT_EQ("", _catalog.storeThumbnail(image, 0, PhotoThumbnailRenderer::kLongEdge, "k", "x"));
    ASSERT_EQ("", _catalog.countTakesNeedingThumbnail(0, 100, &count, &last, &done));
    EXPECT_EQ(0, count);
    ASSERT_EQ("", _catalog.imageTakesNeedingThumbnail(image, &work));
    EXPECT_TRUE(work.empty());

    ASSERT_EQ("", _catalog.dropTakeThumbnails({ { image, 0 }, { rows[1].id, t4 } }));
    ASSERT_EQ("", _catalog.takesNeedingThumbnail(0, 100, &work));
    ASSERT_EQ(4u, work.size()) << "every take of the first image and the named take of the second";
    EXPECT_EQ(t4, work[3].takeId);
    PhotoCatalog::ThumbnailData stored;
    bool found = false;
    ASSERT_EQ("", _catalog.thumbnail(image, 0, PhotoThumbnailRenderer::kLongEdge, &stored, &found));
    EXPECT_TRUE(found) << "the image's own thumbnail stays";
}

TEST_F(PhotoCatalogReadTest, FoldersReportTheirNearestParent)
{
    std::vector<PhotoCatalog::FolderRow> folders;
    ASSERT_EQ("", _catalog.listFolders(&folders));
    ASSERT_EQ(4u, folders.size());
    EXPECT_EQ((_dir / "a").string(), folders[0].path);
    EXPECT_EQ(0, folders[0].parentId);
    EXPECT_EQ(folders[0].id, folders[1].parentId);
    EXPECT_EQ(folders[0].id, folders[2].parentId) << "a/subway sits directly under a";
    EXPECT_EQ(0, folders[3].parentId);
}

TEST_F(PhotoCatalogReadTest, ThumbnailsStoreReplaceAndReadBack)
{
    std::vector<PhotoCatalog::ImageRow> rows;
    ASSERT_EQ("", _catalog.listImages(0, true, &rows));
    const std::int64_t id = rows[0].id;
    PhotoCatalog::ThumbnailData data;
    bool found = true;
    ASSERT_EQ("", _catalog.thumbnail(id, 0, 512, &data, &found));
    EXPECT_FALSE(found);

    const std::string bytes("\0\1\2binary\0", 10);
    ASSERT_EQ("", _catalog.storeThumbnail(id, 0, 512, "k1", bytes));
    ASSERT_EQ("", _catalog.thumbnail(id, 0, 512, &data, &found));
    ASSERT_TRUE(found);
    EXPECT_EQ("k1", data.sourceKey);
    EXPECT_EQ(bytes, data.bytes);

    ASSERT_EQ("", _catalog.storeThumbnail(id, 0, 512, "k2", "x"));
    ASSERT_EQ("", _catalog.thumbnail(id, 0, 512, &data, &found));
    EXPECT_EQ("k2", data.sourceKey);
    EXPECT_EQ("x", data.bytes);

    ASSERT_EQ("", _catalog.thumbnail(id, 0, 256, &data, &found));
    EXPECT_FALSE(found);
}

TEST_F(PhotoCatalogReadTest, ReadsAreRefusedWhileAnImportHoldsTheCatalog)
{
    PhotoCatalog::ImageWriter writer(_catalog);
    ASSERT_EQ("", writer.error());
    std::vector<PhotoCatalog::ImageRow> rows;
    EXPECT_EQ(PhotoCatalog::busyError(), _catalog.listImages(0, true, &rows));
    std::vector<PhotoCatalog::FolderRow> folders;
    EXPECT_EQ(PhotoCatalog::busyError(), _catalog.listFolders(&folders));
    PhotoCatalog::ThumbnailData data;
    bool found = false;
    EXPECT_EQ(PhotoCatalog::busyError(), _catalog.thumbnail(1, 0, 512, &data, &found));
}

TEST_F(PhotoCatalogReadTest, ReservedLeaseLetsARescanRunWhileOtherCallsAreRefused)
{
    PhotoCatalog::ImportLease lease(_catalog);
    ASSERT_TRUE(lease.ok());
    std::vector<PhotoCatalog::FolderRow> folders;
    EXPECT_EQ(PhotoCatalog::busyError(), _catalog.listFolders(&folders));
    EXPECT_EQ(PhotoCatalog::busyError(), _catalog.rescan({ (_dir / "a").string() }));

    PhotoCatalog::RescanResult result;
    EXPECT_EQ("", _catalog.rescan({ (_dir / "a").string() }, &result, lease));
    lease.release();
    EXPECT_EQ("", _catalog.listFolders(&folders));
}

namespace {

using Kind = PhotoCatalog::CollectionKind;

class PhotoCollectionTest : public PhotoCatalogReadTest {
protected:
    void SetUp() override
    {
        PhotoCatalogReadTest::SetUp();
        std::vector<PhotoCatalog::ImageRow> rows;
        ASSERT_EQ("", _catalog.listImages(0, true, &rows));
        for (const PhotoCatalog::ImageRow& r : rows) {
            _ids[r.filename] = r.id;
        }
        ASSERT_EQ(5u, _ids.size());
    }

    std::int64_t id(const std::string& filename) const { return _ids.at(filename); }

    std::vector<std::string> inCollection(std::int64_t collectionId, PhotoCatalog::QueryInfo* info = nullptr)
    {
        PhotoCatalog::QueryScope scope;
        scope.kind = PhotoCatalog::QueryScope::Kind::eCollection;
        scope.id = collectionId;
        std::vector<PhotoCatalog::ImageRow> rows;
        EXPECT_EQ("", _catalog.queryImages(PhotoFilter(), scope, &rows, info));
        return names(rows);
    }

    PhotoCatalog::CollectionRow listed(std::int64_t collectionId)
    {
        std::vector<PhotoCatalog::CollectionRow> rows;
        EXPECT_EQ("", _catalog.listCollections(&rows));
        for (const PhotoCatalog::CollectionRow& r : rows) {
            if (r.id == collectionId) {
                return r;
            }
        }
        ADD_FAILURE() << "no collection " << collectionId;
        return PhotoCatalog::CollectionRow();
    }

    void reopen()
    {
        ASSERT_EQ("", _catalog.close());
        ASSERT_EQ("", _catalog.open(_path));
    }

    std::map<std::string, std::int64_t> _ids;
};

using Names = std::vector<std::string>;

} // namespace

TEST_F(PhotoCollectionTest, ManualMembershipPersistsAcrossReopen)
{
    std::int64_t trips = 0, paris = 0;
    ASSERT_EQ("", _catalog.createCollection(0, "Trips", Kind::eSet, &trips));
    ASSERT_EQ("", _catalog.createCollection(trips, "Paris", Kind::eManual, &paris));
    ASSERT_EQ("", _catalog.addToCollection(paris, { id("c.jpg"), id("a.jpg"), id("a.jpg") }));
    reopen();

    std::vector<PhotoCatalog::CollectionRow> rows;
    ASSERT_EQ("", _catalog.listCollections(&rows));
    ASSERT_EQ(2u, rows.size());
    EXPECT_EQ("Paris", rows[0].name);
    EXPECT_EQ(paris, rows[0].id);
    EXPECT_EQ(trips, rows[0].parentId);
    EXPECT_TRUE(rows[0].kind == Kind::eManual);
    EXPECT_EQ(2, rows[0].imageCount);
    EXPECT_FALSE(rows[0].unknownKeywords);
    EXPECT_EQ("Trips", rows[1].name);
    EXPECT_EQ(0, rows[1].parentId);
    EXPECT_TRUE(rows[1].kind == Kind::eSet);
    EXPECT_EQ(0, rows[1].imageCount);
    EXPECT_EQ((Names { "a.jpg", "c.jpg" }), inCollection(paris));
    EXPECT_EQ((Names { "a.jpg", "c.jpg" }), inCollection(trips));

    ASSERT_EQ("", _catalog.removeFromCollection(paris, { id("a.jpg"), id("e.jpg") }));
    reopen();
    EXPECT_EQ((Names { "c.jpg" }), inCollection(paris));
    EXPECT_EQ(1, listed(paris).imageCount);
}

TEST_F(PhotoCollectionTest, SmartCollectionFollowsRatingChanges)
{
    PhotoFilter best;
    best.ratingOp = PhotoFilter::RatingOp::eAtLeast;
    best.rating = 4;
    std::int64_t smart = 0;
    ASSERT_EQ("", _catalog.createSmartCollection(0, "Best", best, &smart));
    EXPECT_EQ(Names(), inCollection(smart));

    ASSERT_EQ("", _catalog.setRating(PhotoCatalog::ItemKind::eImage, { id("b.jpg"), id("d.jpg") }, 5));
    EXPECT_EQ((Names { "b.jpg", "d.jpg" }), inCollection(smart));
    ASSERT_EQ("", _catalog.setRating(PhotoCatalog::ItemKind::eImage, { id("b.jpg") }, 2));
    EXPECT_EQ((Names { "d.jpg" }), inCollection(smart));

    reopen();
    PhotoFilter stored;
    ASSERT_EQ("", _catalog.smartFilter(smart, &stored));
    EXPECT_TRUE(stored == best);
    EXPECT_EQ((Names { "d.jpg" }), inCollection(smart));

    PhotoFilter low;
    low.ratingOp = PhotoFilter::RatingOp::eAtMost;
    low.rating = 2;
    ASSERT_EQ("", _catalog.setSmartFilter(smart, low));
    EXPECT_EQ((Names { "a.jpg", "b.jpg", "c.jpg", "e.jpg" }), inCollection(smart));
    EXPECT_EQ(0, listed(smart).imageCount);
}

TEST_F(PhotoCollectionTest, DeletedKeywordMatchesNothingAndIsFlagged)
{
    ASSERT_EQ("", _catalog.addKeywords({ id("a.jpg"), id("c.jpg") }, { "Places|France" }));
    ASSERT_EQ("", _catalog.addKeywords({ id("e.jpg") }, { "Water" }));
    PhotoFilter f;
    f.keywords = { "Places|France", "Water" };
    std::int64_t set = 0, smart = 0;
    ASSERT_EQ("", _catalog.createCollection(0, "Set", Kind::eSet, &set));
    ASSERT_EQ("", _catalog.createSmartCollection(set, "Keyworded", f, &smart));
    PhotoCatalog::QueryInfo info;
    EXPECT_EQ((Names { "a.jpg", "c.jpg", "e.jpg" }), inCollection(smart, &info));
    EXPECT_TRUE(info.unknownKeywords.empty());
    EXPECT_FALSE(listed(smart).unknownKeywords);

    std::vector<PhotoCatalog::Change> seen;
    _catalog.subscribe([&seen](const PhotoCatalog::Change& c) { seen.push_back(c); });
    ASSERT_EQ("", _catalog.deleteKeyword("Places"));
    ASSERT_EQ(1u, seen.size());
    EXPECT_TRUE(seen[0].kind == PhotoCatalog::ItemKind::eImage);
    EXPECT_EQ(unsigned(PhotoCatalog::eFieldKeywords), seen[0].fields);
    std::vector<std::int64_t> lost = seen[0].ids;
    std::sort(lost.begin(), lost.end());
    std::vector<std::int64_t> expected = { id("a.jpg"), id("c.jpg") };
    std::sort(expected.begin(), expected.end());
    EXPECT_EQ(expected, lost);
    EXPECT_NE("", _catalog.deleteKeyword("Places"));
    ASSERT_EQ("", _catalog.close());
    EXPECT_EQ(1, countRows("keywords")) << "only Water is left";
    ASSERT_EQ("", _catalog.open(_path));

    EXPECT_EQ((Names { "e.jpg" }), inCollection(smart, &info));
    EXPECT_EQ(std::vector<std::string> { "Places|France" }, info.unknownKeywords);
    EXPECT_EQ((Names { "e.jpg" }), inCollection(set, &info));
    EXPECT_EQ(std::vector<std::string> { "Places|France" }, info.unknownKeywords);
    EXPECT_TRUE(listed(smart).unknownKeywords);

    // The filter stores paths, so a keyword created again under the same path is matched again.
    ASSERT_EQ("", _catalog.addKeywords({ id("b.jpg") }, { "Places|France" }));
    EXPECT_EQ((Names { "b.jpg", "e.jpg" }), inCollection(smart, &info));
    EXPECT_TRUE(info.unknownKeywords.empty());
    EXPECT_FALSE(listed(smart).unknownKeywords);
}

TEST_F(PhotoCollectionTest, StructureRules)
{
    EXPECT_NE("", _catalog.createCollection(0, "", Kind::eManual));
    EXPECT_NE("", _catalog.createCollection(0, "  ", Kind::eManual));

    std::int64_t set = 0, manual = 0, top = 0, inner = 0, smart = 0;
    ASSERT_EQ("", _catalog.createCollection(0, "S", Kind::eSet, &set));
    ASSERT_EQ("", _catalog.createCollection(set, "M", Kind::eManual, &manual));
    EXPECT_NE("", _catalog.createCollection(set, "M", Kind::eSet)) << "sibling names are unique";
    ASSERT_EQ("", _catalog.createCollection(0, "M", Kind::eManual, &top)) << "the same name under another parent is fine";
    EXPECT_NE("", _catalog.createCollection(manual, "Child", Kind::eManual)) << "only sets hold collections";
    EXPECT_NE("", _catalog.createCollection(999, "Child", Kind::eManual));
    ASSERT_EQ("", _catalog.createCollection(set, "Inner", Kind::eSet, &inner));
    ASSERT_EQ("", _catalog.createSmartCollection(inner, "Smart", PhotoFilter(), &smart));

    EXPECT_EQ("", _catalog.renameCollection(manual, "M"));
    EXPECT_NE("", _catalog.renameCollection(manual, "Inner"));
    EXPECT_NE("", _catalog.renameCollection(manual, ""));
    EXPECT_NE("", _catalog.renameCollection(999, "X"));
    ASSERT_EQ("", _catalog.renameCollection(manual, "Renamed"));
    EXPECT_EQ("Renamed", listed(manual).name);

    EXPECT_NE("", _catalog.moveCollection(set, set));
    EXPECT_NE("", _catalog.moveCollection(set, inner)) << "a set cannot move below itself";
    EXPECT_NE("", _catalog.moveCollection(top, manual)) << "only sets hold collections";
    EXPECT_NE("", _catalog.moveCollection(top, inner + 1000));
    ASSERT_EQ("", _catalog.moveCollection(top, inner));
    EXPECT_EQ(inner, listed(top).parentId);
    ASSERT_EQ("", _catalog.moveCollection(top, 0));
    EXPECT_EQ(0, listed(top).parentId);
    ASSERT_EQ("", _catalog.renameCollection(top, "Renamed"));
    EXPECT_NE("", _catalog.moveCollection(top, set)) << "\"Renamed\" is already taken there";

    EXPECT_NE("", _catalog.addToCollection(set, { id("a.jpg") })) << "sets hold no images";
    EXPECT_NE("", _catalog.addToCollection(smart, { id("a.jpg") })) << "smart collections hold no images";
    EXPECT_NE("", _catalog.addToCollection(manual, { id("a.jpg"), 999999 }));
    EXPECT_EQ(Names(), inCollection(manual)) << "a failed add adds nothing";
    EXPECT_NE("", _catalog.setSmartFilter(manual, PhotoFilter()));
    PhotoFilter filter;
    EXPECT_NE("", _catalog.smartFilter(manual, &filter));
    EXPECT_NE("", _catalog.setRating(PhotoCatalog::ItemKind::eCollection, { manual }, 3));

    ASSERT_EQ("", _catalog.addToCollection(manual, { id("a.jpg") }));
    ASSERT_EQ("", _catalog.deleteCollection(set));
    std::vector<PhotoCatalog::CollectionRow> rows;
    ASSERT_EQ("", _catalog.listCollections(&rows));
    ASSERT_EQ(1u, rows.size()) << "the set's whole subtree goes";
    EXPECT_EQ(top, rows[0].id);
    EXPECT_NE("", _catalog.deleteCollection(set));
    ASSERT_EQ("", _catalog.close());
    EXPECT_EQ(0, countRows("collection_images"));
    EXPECT_EQ(5, countRows("images"));
}

TEST_F(PhotoCollectionTest, EditsNotifyOnceAfterCommit)
{
    std::vector<PhotoCatalog::Change> seen;
    _catalog.subscribe([&seen](const PhotoCatalog::Change& c) { seen.push_back(c); });

    std::int64_t manual = 0;
    ASSERT_EQ("", _catalog.createCollection(0, "M", Kind::eManual, &manual));
    ASSERT_EQ(1u, seen.size());
    EXPECT_TRUE(seen[0].kind == PhotoCatalog::ItemKind::eCollection);
    EXPECT_EQ(std::vector<std::int64_t> { manual }, seen[0].ids);
    EXPECT_EQ(unsigned(PhotoCatalog::eFieldCollections), seen[0].fields);

    ASSERT_EQ("", _catalog.addToCollection(manual, { id("a.jpg"), id("b.jpg") }));
    ASSERT_EQ(2u, seen.size());
    EXPECT_EQ(std::vector<std::int64_t> { manual }, seen[1].ids);
    EXPECT_EQ(unsigned(PhotoCatalog::eFieldMembership), seen[1].fields);

    ASSERT_EQ("", _catalog.addToCollection(manual, {}));
    ASSERT_EQ("", _catalog.removeFromCollection(manual, {}));
    EXPECT_NE("", _catalog.createCollection(0, "M", Kind::eManual));
    EXPECT_NE("", _catalog.addToCollection(manual, { 999999 }));
    EXPECT_EQ(2u, seen.size()) << "empty and failed edits notify nobody";

    ASSERT_EQ("", _catalog.removeFromCollection(manual, { id("a.jpg") }));
    ASSERT_EQ("", _catalog.renameCollection(manual, "N"));
    ASSERT_EQ("", _catalog.deleteCollection(manual));
    ASSERT_EQ(5u, seen.size());
    EXPECT_EQ(unsigned(PhotoCatalog::eFieldMembership), seen[2].fields);
    EXPECT_EQ(unsigned(PhotoCatalog::eFieldCollections), seen[3].fields);
    EXPECT_EQ(unsigned(PhotoCatalog::eFieldCollections), seen[4].fields);
    EXPECT_EQ(std::vector<std::int64_t> { manual }, seen[4].ids);
}

TEST_F(PhotoCollectionTest, DeletingAKeywordNoImageHoldsStillNotifies)
{
    ASSERT_EQ("", _catalog.addKeywords({ id("a.jpg") }, { "Unused" }));
    ASSERT_EQ("", _catalog.removeKeywords({ id("a.jpg") }, { "Unused" }));
    std::vector<PhotoCatalog::Change> seen;
    _catalog.subscribe([&seen](const PhotoCatalog::Change& c) { seen.push_back(c); });
    ASSERT_EQ("", _catalog.deleteKeyword("Unused"));
    // The keyword lists shown to the user lose an entry even though no image changed.
    ASSERT_EQ(1u, seen.size());
    EXPECT_TRUE(seen[0].kind == PhotoCatalog::ItemKind::eImage);
    EXPECT_EQ(unsigned(PhotoCatalog::eFieldKeywords), seen[0].fields);
    EXPECT_TRUE(seen[0].ids.empty());
}

TEST_F(PhotoCollectionTest, QueryInfoNamesTheCollectionsInScope)
{
    std::int64_t outer = 0, inner = 0, manual = 0, elsewhere = 0;
    ASSERT_EQ("", _catalog.createCollection(0, "Outer", Kind::eSet, &outer));
    ASSERT_EQ("", _catalog.createCollection(outer, "Inner", Kind::eSet, &inner));
    ASSERT_EQ("", _catalog.createCollection(inner, "M", Kind::eManual, &manual));
    ASSERT_EQ("", _catalog.createCollection(0, "Elsewhere", Kind::eManual, &elsewhere));

    PhotoCatalog::QueryInfo info;
    inCollection(outer, &info);
    std::vector<std::int64_t> expected = { outer, inner, manual };
    std::sort(expected.begin(), expected.end());
    EXPECT_EQ(expected, info.collections);

    std::vector<std::int64_t> ancestors;
    bool found = false;
    ASSERT_EQ("", _catalog.collectionAncestors(manual, &ancestors, &found));
    EXPECT_TRUE(found);
    EXPECT_EQ((std::vector<std::int64_t> { inner, outer }), ancestors);
    ASSERT_EQ("", _catalog.collectionAncestors(elsewhere, &ancestors, &found));
    EXPECT_TRUE(found);
    EXPECT_TRUE(ancestors.empty());
    ASSERT_EQ("", _catalog.collectionAncestors(999999, &ancestors, &found));
    EXPECT_FALSE(found);
}

TEST_F(PhotoCollectionTest, ACallWaitsForAWorkerReadInsteadOfBeingRefused)
{
    std::atomic<bool> holding { false };
    std::thread worker([this, &holding] {
        PhotoCatalog::PreemptibleReads reads(_catalog);
        PhotoCatalog::ImportLease lease(_catalog);
        holding = lease.ok();
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    });
    for (int i = 0; i < 2000 && !holding; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(holding.load());
    EXPECT_EQ("", _catalog.setRating(PhotoCatalog::ItemKind::eImage, { id("a.jpg") }, 3));
    worker.join();
}

TEST_F(PhotoCollectionTest, ACancelledWorkerReadGivesUpOnABusyCatalog)
{
    PhotoCatalog::ImportLease lease(_catalog);
    ASSERT_TRUE(lease.ok());
    std::atomic<bool> cancel { true };
    std::string error;
    bool interrupted = false;
    std::thread worker([this, &cancel, &error, &interrupted] {
        PhotoCatalog::PreemptibleReads reads(_catalog, &cancel);
        std::vector<PhotoCatalog::KeywordRow> keywords;
        error = _catalog.listKeywords(&keywords);
        interrupted = reads.interrupted();
    });
    worker.join();
    EXPECT_EQ(PhotoCatalog::busyError(), error);
    EXPECT_TRUE(interrupted);
}

TEST_F(PhotoCollectionTest, AWorkerReadWaitsOutAnotherWorkerReadInsteadOfReportingBusy)
{
    std::promise<void> holding;
    std::thread other([this, &holding] {
        PhotoCatalog::PreemptibleReads reads(_catalog);
        PhotoCatalog::ImportLease lease(_catalog);
        holding.set_value();
        // Held well past the wait a read allows any holder that is not another worker read.
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    });
    holding.get_future().wait();
    std::string error = "not run";
    bool interrupted = true;
    std::thread worker([this, &error, &interrupted] {
        PhotoCatalog::PreemptibleReads reads(_catalog);
        std::vector<PhotoCatalog::KeywordRow> keywords;
        error = _catalog.listKeywords(&keywords);
        interrupted = reads.interrupted();
    });
    worker.join();
    other.join();
    EXPECT_EQ("", error);
    EXPECT_FALSE(interrupted);
}

TEST_F(PhotoCollectionTest, CancelEndsAWorkerReadWaitingForAnotherWorkerRead)
{
    std::promise<void> holding;
    std::promise<void> workerDone;
    std::shared_future<void> workerDoneFuture = workerDone.get_future().share();
    std::atomic<bool> otherGaveUp { false };
    std::thread other([this, &holding, workerDoneFuture, &otherGaveUp] {
        PhotoCatalog::PreemptibleReads reads(_catalog);
        PhotoCatalog::ImportLease lease(_catalog);
        holding.set_value();
        otherGaveUp = workerDoneFuture.wait_for(std::chrono::seconds(10)) != std::future_status::ready;
    });
    holding.get_future().wait();
    std::atomic<bool> cancel { false };
    std::string error;
    bool interrupted = false;
    std::thread worker([this, &cancel, &error, &interrupted, &workerDone] {
        PhotoCatalog::PreemptibleReads reads(_catalog, &cancel);
        std::vector<PhotoCatalog::KeywordRow> keywords;
        error = _catalog.listKeywords(&keywords);
        interrupted = reads.interrupted();
        workerDone.set_value();
    });
    // Gives the worker time to start waiting; it gives up the same way if it has not.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    cancel = true;
    _catalog.wakePreemptibleReads();
    worker.join();
    other.join();
    EXPECT_FALSE(otherGaveUp.load());
    EXPECT_EQ(PhotoCatalog::busyError(), error);
    EXPECT_TRUE(interrupted);
}

TEST_F(PhotoCollectionTest, AQueuedWriteWaitsOutAnImportInsteadOfBeingRefused)
{
    std::promise<void> holding;
    std::thread import([this, &holding] {
        PhotoCatalog::ImportLease lease(_catalog);
        holding.set_value();
        // Held well past the wait a worker read allows an import.
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    });
    holding.get_future().wait();
    std::string error = "not run";
    std::thread worker([this, &error] {
        error = _catalog.runQueuedWrite([this]() { return _catalog.setTitle({ id("a.jpg") }, "Queued"); });
    });
    worker.join();
    import.join();
    EXPECT_EQ("", error);
    PhotoCatalog::MetadataFields fields;
    bool found = false;
    ASSERT_EQ("", _catalog.metadataOf(PhotoCatalog::ItemKind::eImage, id("a.jpg"), &fields, &found));
    EXPECT_TRUE(found);
    EXPECT_EQ("Queued", fields.title);
}

TEST_F(PhotoCollectionTest, ACallElsewhereInterruptsAQueuedWriteWhichThenRunsAgain)
{
    std::vector<std::string> paths;
    for (int i = 0; i < 400; ++i) {
        paths.push_back("Many|K" + std::to_string(i));
    }
    ASSERT_EQ("", _catalog.addKeywords({ id("b.jpg") }, paths));

    std::atomic<int> attempts { 0 };
    std::atomic<bool> done { false };
    std::atomic<bool> giveUp { false };
    std::string error = "not run";
    std::thread worker([this, &attempts, &done, &giveUp, &error] {
        error = _catalog.runQueuedWrite([this, &attempts, &giveUp]() -> std::string {
            if (++attempts == 1) {
                // Reads until a call on another thread cuts one short; each read is long enough
                // for that to land inside it.
                while (!giveUp.load()) {
                    std::vector<PhotoCatalog::KeywordRow> keywords;
                    const std::string readError = _catalog.listKeywords(&keywords);
                    if (!readError.empty()) {
                        return readError;
                    }
                }
                return "never interrupted";
            }
            return _catalog.setTitle({ id("a.jpg") }, "Again");
        });
        done = true;
    });
    for (int i = 0; i < 2000 && attempts.load() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::vector<std::string> refusals;
    for (int i = 0; i < 10000 && !done.load(); ++i) {
        const std::string rated = _catalog.setRating(PhotoCatalog::ItemKind::eImage, { id("c.jpg") }, i % 5);
        if (!rated.empty()) {
            refusals.push_back(rated);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    giveUp = true;
    worker.join();
    EXPECT_TRUE(refusals.empty()) << refusals.front();
    EXPECT_EQ("", error);
    EXPECT_EQ(2, attempts.load());
    PhotoCatalog::MetadataFields fields;
    bool found = false;
    ASSERT_EQ("", _catalog.metadataOf(PhotoCatalog::ItemKind::eImage, id("a.jpg"), &fields, &found));
    EXPECT_EQ("Again", fields.title);
}

TEST_F(PhotoCollectionTest, CollectionsAreRefusedWhileAnImportHoldsTheCatalog)
{
    std::int64_t manual = 0;
    ASSERT_EQ("", _catalog.createCollection(0, "M", Kind::eManual, &manual));
    PhotoCatalog::ImageWriter writer(_catalog);
    ASSERT_EQ("", writer.error());
    EXPECT_EQ(PhotoCatalog::busyError(), _catalog.createCollection(0, "N", Kind::eManual));
    EXPECT_EQ(PhotoCatalog::busyError(), _catalog.addToCollection(manual, { id("a.jpg") }));
    std::vector<PhotoCatalog::CollectionRow> rows;
    EXPECT_EQ(PhotoCatalog::busyError(), _catalog.listCollections(&rows));
    PhotoCatalog::QueryScope scope;
    scope.kind = PhotoCatalog::QueryScope::Kind::eCollection;
    scope.id = manual;
    std::vector<PhotoCatalog::ImageRow> images;
    EXPECT_EQ(PhotoCatalog::busyError(), _catalog.queryImages(PhotoFilter(), scope, &images));
}

namespace {

class PhotoKeywordTreeTest : public PhotoCollectionTest {
protected:
    Names keywordsOf(const std::string& filename)
    {
        Names paths;
        EXPECT_EQ("", _catalog.keywordsOfImage(id(filename), &paths));
        return paths;
    }

    Names allPaths()
    {
        std::vector<PhotoCatalog::KeywordRow> rows;
        EXPECT_EQ("", _catalog.listKeywords(&rows));
        Names paths;
        for (const PhotoCatalog::KeywordRow& r : rows) {
            paths.push_back(r.path);
        }
        return paths;
    }

    std::int64_t keywordId(const std::string& path)
    {
        std::vector<PhotoCatalog::KeywordRow> rows;
        EXPECT_EQ("", _catalog.listKeywords(&rows));
        for (const PhotoCatalog::KeywordRow& r : rows) {
            if (r.path == path) {
                return r.id;
            }
        }
        return 0;
    }

    Names holders(const std::string& path)
    {
        PhotoFilter f;
        f.keywords = { path };
        f.includeChildKeywords = false;
        std::vector<PhotoCatalog::ImageRow> rows;
        EXPECT_EQ("", _catalog.queryImages(f, PhotoCatalog::QueryScope(), &rows));
        return names(rows);
    }
};

} // namespace

TEST_F(PhotoKeywordTreeTest, ReparentMovesTheSubtree)
{
    ASSERT_EQ("", _catalog.addKeywords({ id("a.jpg") }, { "Places|France|Paris" }));
    ASSERT_EQ("", _catalog.addKeywords({ id("b.jpg") }, { "Places|France" }));
    ASSERT_EQ("", _catalog.createKeyword("Europe"));
    ASSERT_EQ("", _catalog.createKeyword("Europe"));

    std::vector<PhotoCatalog::Change> seen;
    _catalog.subscribe([&seen](const PhotoCatalog::Change& c) { seen.push_back(c); });
    ASSERT_EQ("", _catalog.moveKeyword("Places|France", "Europe"));
    EXPECT_EQ((Names { "Europe", "Europe|France", "Europe|France|Paris", "Places" }), allPaths());
    EXPECT_EQ((Names { "Europe|France|Paris" }), keywordsOf("a.jpg"));
    EXPECT_EQ((Names { "Europe|France" }), keywordsOf("b.jpg"));
    ASSERT_EQ(1u, seen.size());
    EXPECT_TRUE(seen[0].kind == PhotoCatalog::ItemKind::eImage);
    EXPECT_EQ(unsigned(PhotoCatalog::eFieldKeywords), seen[0].fields);
    std::vector<std::int64_t> expected = { id("a.jpg"), id("b.jpg") };
    std::sort(expected.begin(), expected.end());
    EXPECT_EQ(expected, seen[0].ids);

    EXPECT_NE("", _catalog.moveKeyword("Europe", "Europe|France|Paris")) << "a keyword cannot go below itself";
    EXPECT_NE("", _catalog.moveKeyword("Europe", "Europe"));
    EXPECT_NE("", _catalog.moveKeyword("Nowhere", ""));
    EXPECT_NE("", _catalog.moveKeyword("Europe|France", "Nowhere"));
    ASSERT_EQ("", _catalog.createKeyword("France"));
    EXPECT_NE("", _catalog.moveKeyword("Europe|France", "")) << "a top-level France already exists";

    ASSERT_EQ("", _catalog.moveKeyword("Europe|France|Paris", ""));
    EXPECT_EQ((Names { "Paris" }), keywordsOf("a.jpg"));
    EXPECT_EQ((Names { "Europe", "Europe|France", "France", "Paris", "Places" }), allPaths());
}

TEST_F(PhotoKeywordTreeTest, RenameShowsOnAllImagesAndSmartCollectionsFollow)
{
    ASSERT_EQ("", _catalog.addKeywords({ id("a.jpg"), id("b.jpg"), id("c.jpg") }, { "Pets|Dog" }));
    ASSERT_EQ("", _catalog.addKeywords({ id("d.jpg") }, { "Pets|Dog|Puppy", "Pets|Cat" }));
    PhotoFilter f;
    f.keywords = { "Pets|Dog" };
    std::int64_t smart = 0;
    ASSERT_EQ("", _catalog.createSmartCollection(0, "Dogs", f, &smart));
    const std::int64_t dog = keywordId("Pets|Dog");

    std::vector<PhotoCatalog::Change> seen;
    _catalog.subscribe([&seen](const PhotoCatalog::Change& c) { seen.push_back(c); });
    ASSERT_EQ("", _catalog.renameKeyword("Pets|Dog", "  Hound "));
    EXPECT_EQ(dog, keywordId("Pets|Hound")) << "a rename keeps the row";
    for (const char* name : { "a.jpg", "b.jpg", "c.jpg" }) {
        EXPECT_EQ((Names { "Pets|Hound" }), keywordsOf(name)) << name;
    }
    EXPECT_EQ((Names { "Pets|Cat", "Pets|Hound|Puppy" }), keywordsOf("d.jpg"));
    ASSERT_EQ(2u, seen.size());
    EXPECT_EQ(4u, seen[0].ids.size());
    EXPECT_TRUE(seen[1].kind == PhotoCatalog::ItemKind::eCollection);
    EXPECT_EQ(std::vector<std::int64_t> { smart }, seen[1].ids);

    PhotoFilter stored;
    ASSERT_EQ("", _catalog.smartFilter(smart, &stored));
    EXPECT_EQ(Names { "Pets|Hound" }, stored.keywords);
    EXPECT_EQ((Names { "a.jpg", "b.jpg", "c.jpg", "d.jpg" }), inCollection(smart));
    EXPECT_FALSE(listed(smart).unknownKeywords);

    EXPECT_NE("", _catalog.renameKeyword("Pets|Hound", "Cat")) << "a sibling has the name";
    EXPECT_NE("", _catalog.renameKeyword("Pets|Hound", ""));
    EXPECT_NE("", _catalog.renameKeyword("Pets|Hound", "A|B"));
    EXPECT_NE("", _catalog.renameKeyword("Pets|Dog", "Wolf"));
    EXPECT_EQ("", _catalog.renameKeyword("Pets|Hound", "Hound"));
}

TEST_F(PhotoKeywordTreeTest, EditsThatChangeNothingDoNotNotify)
{
    ASSERT_EQ("", _catalog.addKeywords({ id("a.jpg") }, { "Pets|Dog" }));
    ASSERT_EQ("", _catalog.createKeyword("Europe"));
    std::vector<PhotoCatalog::Change> seen;
    _catalog.subscribe([&seen](const PhotoCatalog::Change& c) { seen.push_back(c); });
    ASSERT_EQ("", _catalog.createKeyword("Europe"));
    ASSERT_EQ("", _catalog.renameKeyword("Pets|Dog", "Dog"));
    ASSERT_EQ("", _catalog.moveKeyword("Pets|Dog", "Pets"));
    EXPECT_EQ(0u, seen.size());

    ASSERT_EQ("", _catalog.createKeyword("Europe|France"));
    ASSERT_EQ(1u, seen.size());
    EXPECT_TRUE(seen[0].ids.empty());
}

TEST_F(PhotoKeywordTreeTest, CountsTheImagesUnderAKeyword)
{
    ASSERT_EQ("", _catalog.addKeywords({ id("a.jpg"), id("b.jpg") }, { "Places|Paris" }));
    ASSERT_EQ("", _catalog.addKeywords({ id("b.jpg"), id("c.jpg") }, { "Places" }));
    ASSERT_EQ("", _catalog.createKeyword("Empty"));
    int count = -1;
    ASSERT_EQ("", _catalog.imageCountUnderKeyword("Places", &count));
    EXPECT_EQ(3, count) << "each image once, whether it holds the keyword or one below it";
    ASSERT_EQ("", _catalog.imageCountUnderKeyword("Places|Paris", &count));
    EXPECT_EQ(2, count);
    ASSERT_EQ("", _catalog.imageCountUnderKeyword("Empty", &count));
    EXPECT_EQ(0, count);
    ASSERT_EQ("", _catalog.imageCountUnderKeyword("Nowhere", &count));
    EXPECT_EQ(0, count);
}

TEST_F(PhotoKeywordTreeTest, ApplyMetadataRunsUnderAReservedLease)
{
    PhotoCatalog::MetadataFields fields;
    fields.rating = 4;
    std::vector<PhotoCatalog::Change> seen;
    _catalog.subscribe([&seen](const PhotoCatalog::Change& c) { seen.push_back(c); });
    PhotoCatalog::ImportLease lease(_catalog);
    ASSERT_TRUE(lease.ok());
    EXPECT_EQ(PhotoCatalog::busyError(), _catalog.applyMetadata({ id("a.jpg") }, {}, fields, PhotoCatalog::eFieldRating));
    ASSERT_EQ("", _catalog.applyMetadata({ id("a.jpg") }, {}, fields, PhotoCatalog::eFieldRating, lease));
    EXPECT_FALSE(lease.ok()) << "released before the notification";
    EXPECT_EQ(1u, seen.size());
    std::vector<PhotoCatalog::ImageDetails> details;
    ASSERT_EQ("", _catalog.imageDetails({ id("a.jpg") }, &details));
    ASSERT_EQ(1u, details.size());
    EXPECT_EQ(4, details[0].rating);
}

TEST_F(PhotoKeywordTreeTest, MergeUnitesTwoKeywordsImages)
{
    ASSERT_EQ("", _catalog.addKeywords({ id("a.jpg"), id("b.jpg") }, { "Dog" }));
    ASSERT_EQ("", _catalog.addKeywords({ id("b.jpg"), id("c.jpg") }, { "Animals|Canine" }));
    ASSERT_EQ("", _catalog.addKeywords({ id("d.jpg") }, { "Dog|Puppy", "Dog|Old|Grey" }));
    ASSERT_EQ("", _catalog.addKeywords({ id("e.jpg") }, { "Animals|Canine|Old" }));
    PhotoFilter f;
    f.keywords = { "Dog|Puppy", "Animals|Canine|Puppy" };
    std::int64_t smart = 0;
    ASSERT_EQ("", _catalog.createSmartCollection(0, "Puppies", f, &smart));

    ASSERT_EQ("", _catalog.mergeKeyword("Dog", "Animals|Canine"));
    EXPECT_EQ((Names { "a.jpg", "b.jpg", "c.jpg" }), holders("Animals|Canine"));
    EXPECT_EQ((Names { "Animals", "Animals|Canine", "Animals|Canine|Old", "Animals|Canine|Old|Grey", "Animals|Canine|Puppy" }), allPaths());
    EXPECT_EQ((Names { "Animals|Canine|Old|Grey", "Animals|Canine|Puppy" }), keywordsOf("d.jpg"));
    EXPECT_EQ((Names { "Animals|Canine|Old" }), keywordsOf("e.jpg"));
    PhotoFilter stored;
    ASSERT_EQ("", _catalog.smartFilter(smart, &stored));
    EXPECT_EQ(Names { "Animals|Canine|Puppy" }, stored.keywords);

    EXPECT_NE("", _catalog.mergeKeyword("Animals", "Animals|Canine"));
    EXPECT_NE("", _catalog.mergeKeyword("Animals", "Animals"));
    EXPECT_NE("", _catalog.mergeKeyword("Animals", "Nowhere"));

    // Into an ancestor: the source's child of the same name as itself must not collide with it.
    ASSERT_EQ("", _catalog.addKeywords({ id("a.jpg") }, { "Animals|Canine|Canine" }));
    ASSERT_EQ("", _catalog.mergeKeyword("Animals|Canine", "Animals"));
    EXPECT_EQ((Names { "Animals", "Animals|Canine", "Animals|Old", "Animals|Old|Grey", "Animals|Puppy" }), allPaths());
    EXPECT_EQ((Names { "Animals", "Animals|Canine" }), keywordsOf("a.jpg"));
}

TEST_F(PhotoKeywordTreeTest, CountsUsageAndTakesStandForTheirImage)
{
    std::int64_t take = 0;
    ASSERT_EQ("", _catalog.setTakeLatestVersion(id("e.jpg"), "grade", 1, &take));
    ASSERT_EQ("", _catalog.addKeywords({ id("a.jpg"), id("b.jpg") }, { take }, { "Places|Paris" }));
    EXPECT_EQ((Names { "Places|Paris" }), keywordsOf("e.jpg"));
    ASSERT_EQ("", _catalog.addKeywords({ id("a.jpg") }, { "Places" }));
    EXPECT_NE("", _catalog.addKeywords({}, { 99999 }, { "X" }));
    const Names paths = allPaths();
    EXPECT_TRUE(std::find(paths.begin(), paths.end(), "X") == paths.end()) << "a failed call creates nothing";

    std::map<std::int64_t, int> counts;
    ASSERT_EQ("", _catalog.keywordImageCounts(&counts));
    EXPECT_EQ(3, counts[keywordId("Places|Paris")]);
    EXPECT_EQ(1, counts[keywordId("Places")]);

    ASSERT_EQ("", _catalog.keywordUsage({ id("a.jpg"), id("c.jpg"), id("a.jpg"), 99999 }, &counts));
    EXPECT_EQ(2u, counts.size());
    EXPECT_EQ(1, counts[keywordId("Places|Paris")]);
    std::vector<std::int64_t> many;
    for (int i = 0; i < 1200; ++i) {
        many.push_back(100000 + i);
    }
    many.push_back(id("b.jpg"));
    ASSERT_EQ("", _catalog.keywordUsage(many, &counts));
    EXPECT_EQ(1, counts[keywordId("Places|Paris")]);

    ASSERT_EQ("", _catalog.removeKeywords({}, { take }, { "Places|Paris" }));
    EXPECT_EQ(Names(), keywordsOf("e.jpg"));
}

TEST_F(PhotoKeywordTreeTest, ApplyMetadataWritesOnlyTheChosenFieldsInOneTransaction)
{
    ASSERT_EQ("", _catalog.setRating(PhotoCatalog::ItemKind::eImage, { id("a.jpg") }, 5));
    ASSERT_EQ("", _catalog.setRating(PhotoCatalog::ItemKind::eImage, { id("b.jpg") }, 2));
    ASSERT_EQ("", _catalog.setTitle({ id("a.jpg") }, "Source"));
    ASSERT_EQ("", _catalog.addKeywords({ id("a.jpg") }, { "Places|Paris", "Night" }));
    ASSERT_EQ("", _catalog.addKeywords({ id("b.jpg") }, { "Old" }));
    std::int64_t take = 0;
    ASSERT_EQ("", _catalog.setTakeLatestVersion(id("d.jpg"), "grade", 1, &take));

    PhotoCatalog::MetadataFields copied;
    bool found = false;
    ASSERT_EQ("", _catalog.metadataOf(PhotoCatalog::ItemKind::eImage, id("a.jpg"), &copied, &found));
    ASSERT_TRUE(found);
    EXPECT_EQ(5, copied.rating);
    EXPECT_EQ("Source", copied.title);
    EXPECT_EQ((Names { "Night", "Places|Paris" }), copied.keywords);

    std::vector<PhotoCatalog::Change> seen;
    _catalog.subscribe([&seen](const PhotoCatalog::Change& c) { seen.push_back(c); });
    ASSERT_EQ("", _catalog.applyMetadata({ id("b.jpg"), id("c.jpg") }, { take }, copied, PhotoCatalog::eFieldKeywords));
    for (const char* name : { "b.jpg", "c.jpg", "d.jpg" }) {
        EXPECT_EQ((Names { "Night", "Places|Paris" }), keywordsOf(name)) << name;
    }
    std::vector<PhotoCatalog::ImageDetails> details;
    ASSERT_EQ("", _catalog.imageDetails({ id("b.jpg"), id("c.jpg") }, &details));
    ASSERT_EQ(2u, details.size());
    EXPECT_EQ(2, details[0].rating);
    EXPECT_EQ("", details[0].title);
    ASSERT_EQ(1u, seen.size());
    EXPECT_EQ(unsigned(PhotoCatalog::eFieldKeywords), seen[0].fields);
    EXPECT_EQ(3u, seen[0].ids.size());

    seen.clear();
    ASSERT_EQ("", _catalog.applyMetadata({ id("b.jpg") }, { take }, copied, PhotoCatalog::eFieldRating | PhotoCatalog::eFieldTitle));
    std::vector<PhotoCatalog::TakeRow> takes;
    ASSERT_EQ("", _catalog.takeRows({ take, 99999 }, &takes));
    ASSERT_EQ(1u, takes.size());
    EXPECT_EQ(5, takes[0].rating) << "a take's rating goes to the take row";
    ASSERT_EQ("", _catalog.imageDetails({ id("d.jpg"), id("b.jpg") }, &details));
    ASSERT_EQ(2u, details.size());
    EXPECT_EQ(0, details[0].rating) << "not to its image";
    EXPECT_EQ("Source", details[0].title) << "its title goes to the image";
    EXPECT_EQ(5, details[1].rating);
    EXPECT_EQ("Source", details[1].title);
    EXPECT_EQ(3u, seen.size());

    PhotoCatalog::MetadataFields bad = copied;
    bad.rating = 9;
    EXPECT_NE("", _catalog.applyMetadata({ id("c.jpg") }, {}, bad, PhotoCatalog::eFieldRating));
    EXPECT_NE("", _catalog.applyMetadata({ id("c.jpg"), 99999 }, {}, copied, PhotoCatalog::eFieldTitle));
    ASSERT_EQ("", _catalog.imageDetails({ id("c.jpg") }, &details));
    EXPECT_EQ("", details[0].title) << "a failed call changes nothing";
}
