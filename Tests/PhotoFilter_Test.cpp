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
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <sqlite3.h>

#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoFilter.h"

NATRON_NAMESPACE_USING

namespace {

using Ids = std::vector<std::int64_t>;
using Filter = PhotoFilter;

// Images, by id:
//   1 /a       beach.jpg     2024-01-05  X100V 23mm  rating 5 picked   red    title "Sunset"      France
//   2 /a       city.jpg      2024-02-10  X100V 23mm  rating 3 -        none   caption "Paris..."  Paris, sidecar newer, take "bw"
//   3 /a/sub   forest.jpg    2024-03-15  A7IV  50mm  rating 1 rejected green  missing             Trees
//   4 /a/sub   lake.jpg      (no time)   A7IV  85mm  rating 0 -        blue                       Water, main take rated 5 picked purple
//   5 /b       mountain.jpg  2023-12-31  -     -     rating 4 picked   red    title "Peak_1"      Nature
//   6 /ab      other.png     2022-06-01  -     -     rating 0 -        none
// Keywords: Places > France > Paris, Nature > Trees, Water.
// Collections: 1 set "Set" holding 2 manual "Manual" {3, 5} and 3 smart "Red" (labels red).
const char* const kFixtureSql = R"sql(
PRAGMA foreign_keys=ON;
INSERT INTO folders (id, path) VALUES (1, '/a'), (2, '/a/sub'), (3, '/b'), (4, '/ab');
INSERT INTO images (id, folder_id, filename, capture_time, model, lens, rating, pick, label, title, caption, missing, sidecar_newer) VALUES
    (1, 1, 'beach.jpg', '2024-01-05T10:00:00', 'X100V', '23mm', 5, 1, 1, 'Sunset', '', 0, 0),
    (2, 1, 'city.jpg', '2024-02-10T12:00:00', 'X100V', '23mm', 3, 0, 0, '', 'Paris at night', 0, 1),
    (3, 2, 'forest.jpg', '2024-03-15T08:30:00', 'A7IV', '50mm', 1, -1, 3, '', '', 1, 0),
    (4, 2, 'lake.jpg', '', 'A7IV', '85mm', 0, 0, 4, '', '', 0, 0),
    (5, 3, 'mountain.jpg', '2023-12-31T23:59:59', '', '', 4, 1, 1, 'Peak_1', '', 0, 0),
    (6, 4, 'other.png', '2022-06-01T00:00:00', '', '', 0, 0, 0, '', '', 0, 0);
INSERT INTO keywords (id, parent_id, name) VALUES
    (1, NULL, 'Places'), (2, 1, 'France'), (3, 2, 'Paris'), (4, NULL, 'Nature'), (5, 4, 'Trees'), (6, NULL, 'Water');
INSERT INTO image_keywords (image_id, keyword_id) VALUES (2, 3), (1, 2), (3, 5), (4, 6), (5, 4);
INSERT INTO takes (image_id, name, rating, pick, label) VALUES (4, '', 5, 1, 5), (2, 'bw', 0, 0, 0);
INSERT INTO collections (id, parent_id, name, kind, smart_query) VALUES
    (1, NULL, 'Set', 0, NULL), (2, 1, 'Manual', 1, NULL), (3, 1, 'Red', 2, '{"labels":["red"]}');
INSERT INTO collection_images (collection_id, image_id) VALUES (2, 3), (2, 5);
)sql";

class PhotoFilterTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        std::string tmpl = (std::filesystem::temp_directory_path() / "natron_photofilter_XXXXXX").string();
        ASSERT_TRUE(mkdtemp(&tmpl[0]) != nullptr);
        _dir = tmpl;
        _path = (_dir / (std::string("lib") + PhotoCatalog::extension())).string();
        ASSERT_EQ("", _catalog.create(_path));
        ASSERT_EQ("", _catalog.close());
    }

    void TearDown() override
    {
        _catalog.close();
        std::error_code ec;
        std::filesystem::remove_all(_dir, ec);
    }

    /// Runs sql on the closed catalog file, then opens the catalog.
    void populate(const char* sql)
    {
        sqlite3* db = nullptr;
        ASSERT_EQ(SQLITE_OK, sqlite3_open(_path.c_str(), &db));
        char* message = nullptr;
        const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &message);
        const std::string error = message ? message : "";
        sqlite3_free(message);
        sqlite3_close(db);
        ASSERT_EQ(SQLITE_OK, rc) << error;
        ASSERT_EQ("", _catalog.open(_path));
    }

    Ids query(const Filter& filter, const PhotoCatalog::QueryScope& scope = PhotoCatalog::QueryScope(), PhotoCatalog::QueryInfo* info = nullptr)
    {
        std::vector<PhotoCatalog::ImageRow> rows;
        const std::string error = _catalog.queryImages(filter, scope, &rows, info);
        EXPECT_EQ("", error);
        Ids ids;
        for (const PhotoCatalog::ImageRow& row : rows) {
            ids.push_back(row.id);
        }
        std::sort(ids.begin(), ids.end());
        return ids;
    }

    static PhotoCatalog::QueryScope folder(std::int64_t id, bool includeSubfolders)
    {
        PhotoCatalog::QueryScope scope;
        scope.kind = PhotoCatalog::QueryScope::Kind::eFolder;
        scope.id = id;
        scope.includeSubfolders = includeSubfolders;
        return scope;
    }

    static PhotoCatalog::QueryScope collection(std::int64_t id)
    {
        PhotoCatalog::QueryScope scope;
        scope.kind = PhotoCatalog::QueryScope::Kind::eCollection;
        scope.id = id;
        return scope;
    }

    static Filter rating(Filter::RatingOp op, int value)
    {
        Filter f;
        f.ratingOp = op;
        f.rating = value;
        return f;
    }

    std::filesystem::path _dir;
    std::string _path;
    PhotoCatalog _catalog;
};

class PhotoFilterFixtureTest : public PhotoFilterTest {
protected:
    void SetUp() override
    {
        PhotoFilterTest::SetUp();
        populate(kFixtureSql);
    }
};

class PhotoFilterPerf : public PhotoFilterTest {
};

} // namespace

TEST_F(PhotoFilterFixtureTest, EmptyFilterMatchesEverything)
{
    EXPECT_TRUE(Filter().isEmpty());
    EXPECT_EQ((Ids { 1, 2, 3, 4, 5, 6 }), query(Filter()));
}

TEST_F(PhotoFilterFixtureTest, Rating)
{
    EXPECT_EQ((Ids { 1, 5 }), query(rating(Filter::RatingOp::eAtLeast, 4)));
    EXPECT_EQ((Ids { 2 }), query(rating(Filter::RatingOp::eExactly, 3)));
    EXPECT_EQ((Ids { 3, 4, 6 }), query(rating(Filter::RatingOp::eAtMost, 1)));
}

TEST_F(PhotoFilterFixtureTest, Pick)
{
    Filter f;
    f.picked = true;
    EXPECT_EQ((Ids { 1, 5 }), query(f));
    f.rejected = true;
    EXPECT_EQ((Ids { 1, 3, 5 }), query(f));
    f = Filter();
    f.rejected = true;
    EXPECT_EQ((Ids { 3 }), query(f));
    f = Filter();
    f.unflagged = true;
    EXPECT_EQ((Ids { 2, 4, 6 }), query(f));
}

TEST_F(PhotoFilterFixtureTest, Labels)
{
    Filter f;
    f.labels = { PhotoColorLabel::eRed };
    EXPECT_EQ((Ids { 1, 5 }), query(f));
    f.labels = { PhotoColorLabel::eNone };
    EXPECT_EQ((Ids { 2, 6 }), query(f));
    f.labels = { PhotoColorLabel::eRed, PhotoColorLabel::eBlue };
    EXPECT_EQ((Ids { 1, 4, 5 }), query(f));
}

TEST_F(PhotoFilterFixtureTest, TakesMatchWhenAsked)
{
    Filter f = rating(Filter::RatingOp::eAtLeast, 5);
    EXPECT_EQ((Ids { 1 }), query(f));
    f.matchTakes = true;
    EXPECT_EQ((Ids { 1, 4 }), query(f)) << "the main take of lake.jpg is rated 5";
    f.labels = { PhotoColorLabel::eRed };
    EXPECT_EQ((Ids { 1 }), query(f)) << "one take must satisfy rating and label together";
    f.labels = { PhotoColorLabel::ePurple };
    f.picked = true;
    EXPECT_EQ((Ids { 4 }), query(f));
}

TEST_F(PhotoFilterFixtureTest, Keywords)
{
    Filter f;
    f.keywords = { "Places" };
    EXPECT_EQ((Ids { 1, 2 }), query(f)) << "child keywords count";
    f.includeChildKeywords = false;
    EXPECT_EQ(Ids(), query(f));
    f.includeChildKeywords = true;

    f.keywords = { "Places|France" };
    EXPECT_EQ((Ids { 1, 2 }), query(f));
    f.keywords = { "|Places||France|Paris" };
    EXPECT_EQ((Ids { 2 }), query(f)) << "empty levels are skipped";
    f.keywords = { "Paris" };
    EXPECT_EQ(Ids(), query(f)) << "a path starts at the top level";

    f.keywords = { "Places|France|Paris", "Water" };
    EXPECT_EQ((Ids { 2, 4 }), query(f));
    f.keywords = { "Places", "Places|France|Paris" };
    f.keywordMatch = Filter::KeywordMatch::eAll;
    EXPECT_EQ((Ids { 2 }), query(f));
}

TEST_F(PhotoFilterFixtureTest, UnknownKeywordsMatchNothingAndAreReported)
{
    Filter f;
    f.keywords = { "Places|Spain", "Water" };
    PhotoCatalog::QueryInfo info;
    EXPECT_EQ((Ids { 4 }), query(f, PhotoCatalog::QueryScope(), &info));
    EXPECT_EQ(std::vector<std::string> { "Places|Spain" }, info.unknownKeywords);

    f.keywordMatch = Filter::KeywordMatch::eAll;
    EXPECT_EQ(Ids(), query(f, PhotoCatalog::QueryScope(), &info));

    f.keywords = { "Water" };
    EXPECT_EQ((Ids { 4 }), query(f, PhotoCatalog::QueryScope(), &info));
    EXPECT_TRUE(info.unknownKeywords.empty());
}

TEST_F(PhotoFilterFixtureTest, CameraAndLens)
{
    Filter f;
    f.cameras = { "X100V" };
    EXPECT_EQ((Ids { 1, 2 }), query(f));
    f = Filter();
    f.lenses = { "85mm", "50mm" };
    EXPECT_EQ((Ids { 3, 4 }), query(f));
}

TEST_F(PhotoFilterFixtureTest, CaptureDateRange)
{
    Filter f;
    f.captureFrom = "2024";
    EXPECT_EQ((Ids { 1, 2, 3 }), query(f));
    f = Filter();
    f.captureTo = "2024-01";
    EXPECT_EQ((Ids { 1, 5, 6 }), query(f)) << "the upper bound includes the whole month; no capture time never matches";
    f.captureFrom = "2024-02";
    f.captureTo = "2024-02-10";
    EXPECT_EQ((Ids { 2 }), query(f));
    f = Filter();
    f.captureTo = "2023";
    EXPECT_EQ((Ids { 5, 6 }), query(f));
}

TEST_F(PhotoFilterFixtureTest, Flags)
{
    Filter f;
    f.missing = Filter::Flag::eYes;
    EXPECT_EQ((Ids { 3 }), query(f));
    f.missing = Filter::Flag::eNo;
    EXPECT_EQ((Ids { 1, 2, 4, 5, 6 }), query(f));
    f = Filter();
    f.sidecarNewer = Filter::Flag::eYes;
    EXPECT_EQ((Ids { 2 }), query(f));
    f.sidecarNewer = Filter::Flag::eNo;
    EXPECT_EQ((Ids { 1, 3, 4, 5, 6 }), query(f));
    f = Filter();
    f.hasTakes = Filter::Flag::eYes;
    EXPECT_EQ((Ids { 2, 4 }), query(f));
    f.hasTakes = Filter::Flag::eNo;
    EXPECT_EQ((Ids { 1, 3, 5, 6 }), query(f));
}

TEST_F(PhotoFilterFixtureTest, FreeText)
{
    Filter f;
    f.text = "paris";
    EXPECT_EQ((Ids { 2 }), query(f)) << "caption and keyword, case-insensitively";
    f.text = "france";
    EXPECT_EQ((Ids { 1, 2 }), query(f)) << "a parent of a held keyword counts";
    f.text = "tree";
    EXPECT_EQ((Ids { 3 }), query(f));
    f.text = "k_1";
    EXPECT_EQ((Ids { 5 }), query(f)) << "'_' is literal";
    f.text = "%";
    EXPECT_EQ(Ids(), query(f)) << "'%' is literal";
    f.text = "  jpg   sun ";
    EXPECT_EQ((Ids { 1 }), query(f)) << "every word must match";
    f.text = "   ";
    EXPECT_TRUE(f.isEmpty());
    EXPECT_EQ((Ids { 1, 2, 3, 4, 5, 6 }), query(f));
}

TEST_F(PhotoFilterFixtureTest, CombinedCriteria)
{
    Filter f = rating(Filter::RatingOp::eAtLeast, 3);
    f.labels = { PhotoColorLabel::eRed };
    f.cameras = { "X100V" };
    EXPECT_EQ((Ids { 1 }), query(f));

    f = rating(Filter::RatingOp::eAtLeast, 2);
    f.keywords = { "Places" };
    f.text = "city";
    f.hasTakes = Filter::Flag::eYes;
    f.captureFrom = "2024-02";
    EXPECT_EQ((Ids { 2 }), query(f, folder(1, true)));
}

TEST_F(PhotoFilterFixtureTest, Scopes)
{
    EXPECT_EQ((Ids { 1, 2, 3, 4 }), query(Filter(), folder(1, true))) << "/ab is not under /a";
    EXPECT_EQ((Ids { 1, 2 }), query(Filter(), folder(1, false)));
    EXPECT_EQ((Ids { 5 }), query(Filter(), folder(3, true)));

    EXPECT_EQ((Ids { 3, 5 }), query(Filter(), collection(2)));
    EXPECT_EQ((Ids { 1, 5 }), query(Filter(), collection(3)));
    EXPECT_EQ((Ids { 1, 3, 5 }), query(Filter(), collection(1))) << "a set holds what its collections hold";

    EXPECT_EQ((Ids { 5 }), query(rating(Filter::RatingOp::eAtLeast, 4), collection(2)));

    std::vector<PhotoCatalog::ImageRow> rows;
    EXPECT_NE("", _catalog.queryImages(Filter(), collection(99), &rows));
}

TEST_F(PhotoFilterFixtureTest, RowsAreOrderedAsListImagesOrdersThem)
{
    std::vector<PhotoCatalog::ImageRow> queried;
    ASSERT_EQ("", _catalog.queryImages(Filter(), PhotoCatalog::QueryScope(), &queried));
    std::vector<PhotoCatalog::ImageRow> listed;
    ASSERT_EQ("", _catalog.listImages(0, true, &listed));
    ASSERT_EQ(listed.size(), queried.size());
    for (std::size_t n = 0; n < listed.size(); ++n) {
        EXPECT_EQ(listed[n].id, queried[n].id);
        EXPECT_EQ(listed[n].folder, queried[n].folder);
        EXPECT_EQ(listed[n].takeCount, queried[n].takeCount);
    }
}

TEST_F(PhotoFilterFixtureTest, QueryIsRefusedWhileAnImportHoldsTheCatalog)
{
    PhotoCatalog::ImageWriter writer(_catalog);
    ASSERT_EQ("", writer.error());
    std::vector<PhotoCatalog::ImageRow> rows;
    EXPECT_EQ(PhotoCatalog::busyError(), _catalog.queryImages(Filter(), PhotoCatalog::QueryScope(), &rows));
}

TEST(PhotoFilterJson, EveryFieldRoundTrips)
{
    Filter f;
    f.ratingOp = Filter::RatingOp::eAtMost;
    f.rating = 2;
    f.picked = true;
    f.unflagged = true;
    f.labels = { PhotoColorLabel::eNone, PhotoColorLabel::ePurple };
    f.matchTakes = true;
    f.keywords = { "Places|France", "Water" };
    f.keywordMatch = Filter::KeywordMatch::eAll;
    f.includeChildKeywords = false;
    f.cameras = { "X100V", "A7 IV" };
    f.lenses = { "23mm" };
    f.captureFrom = "2024-01";
    f.captureTo = "2024-12-31";
    f.missing = Filter::Flag::eNo;
    f.sidecarNewer = Filter::Flag::eYes;
    f.hasTakes = Filter::Flag::eNo;
    f.text = "sun \"quoted\" caf\xc3\xa9";

    Filter back;
    ASSERT_EQ("", Filter::fromJson(f.toJson(), &back)) << f.toJson();
    EXPECT_TRUE(back == f) << f.toJson();

    for (Filter::RatingOp op : { Filter::RatingOp::eAtLeast, Filter::RatingOp::eExactly }) {
        Filter r;
        r.ratingOp = op;
        r.rating = 5;
        ASSERT_EQ("", Filter::fromJson(r.toJson(), &back));
        EXPECT_TRUE(back == r) << r.toJson();
    }
    Filter rejected;
    rejected.rejected = true;
    ASSERT_EQ("", Filter::fromJson(rejected.toJson(), &back));
    EXPECT_TRUE(back == rejected);
}

TEST(PhotoFilterJson, EmptyFilterIsAnEmptyObject)
{
    EXPECT_EQ("{}", Filter().toJson());
    Filter back;
    back.picked = true;
    ASSERT_EQ("", Filter::fromJson("{}", &back));
    EXPECT_TRUE(back == Filter());
}

TEST(PhotoFilterJson, BadInputIsRefusedAndLeavesTheFilter)
{
    Filter f;
    f.text = "keep";
    const Filter before = f;
    for (const char* json : { "", "[]", "{\"colour\":1}", "{\"rating\":{\"op\":\"atLeast\",\"value\":6}}", "{\"rating\":{\"op\":\"over\",\"value\":2}}",
                              "{\"rating\":{\"op\":\"exactly\",\"value\":2.5}}", "{\"labels\":[\"orange\"]}", "{\"pick\":[\"maybe\"]}",
                              "{\"keywords\":\"Water\"}", "{\"missing\":1}", "{\"keywordMatch\":\"some\"}", "{\"text\":3}" }) {
        EXPECT_NE("", Filter::fromJson(json, &f)) << json;
        EXPECT_TRUE(f == before) << json;
    }
}

TEST_F(PhotoFilterPerf, Query100kUnder200ms)
{
    std::string sql = "BEGIN;"
                      "INSERT INTO folders (id, path) VALUES (1, '/shoot'), (2, '/shoot/day1'), (3, '/shoot/day2'), (4, '/other');"
                      "INSERT INTO keywords (id, parent_id, name) VALUES (1, NULL, 'Places'), (2, 1, 'France'), (3, 2, 'Paris'),"
                      " (4, NULL, 'Nature'), (5, 4, 'Trees'), (6, NULL, 'Water');"
                      "WITH RECURSIVE n(x) AS (SELECT 0 UNION ALL SELECT x + 1 FROM n WHERE x < 99999) "
                      "INSERT INTO images (folder_id, filename, capture_time, model, lens, rating, pick, label, title) "
                      "SELECT 1 + x % 4, 'IMG_' || x || '.CR3', printf('20%02d-%02d-%02dT10:%02d:00', 10 + x % 15, 1 + x % 12, 1 + x % 28, x % 60),"
                      " CASE x % 3 WHEN 0 THEN 'X100V' WHEN 1 THEN 'A7IV' ELSE 'R5' END, CASE x % 2 WHEN 0 THEN '23mm' ELSE '50mm' END,"
                      " x % 6, x % 3 - 1, (x / 7) % 6, CASE WHEN x % 10 = 0 THEN 'Sunset ' || x ELSE '' END FROM n;"
                      "INSERT INTO image_keywords (image_id, keyword_id) SELECT id, 1 + id % 6 FROM images;"
                      "INSERT INTO image_keywords (image_id, keyword_id) SELECT id, 1 + (id / 5) % 6 FROM images WHERE (id / 5) % 6 <> id % 6;"
                      "INSERT INTO takes (image_id, name, rating) SELECT id, '', 5 FROM images WHERE id % 50 = 0;"
                      "COMMIT;";
    populate(sql.c_str());

    Filter f = rating(Filter::RatingOp::eAtLeast, 3);
    f.matchTakes = true;
    f.labels = { PhotoColorLabel::eRed, PhotoColorLabel::eGreen, PhotoColorLabel::eBlue };
    f.keywords = { "Places", "Nature" };
    f.cameras = { "X100V", "A7IV" };
    f.captureFrom = "2012";

    // Best of three, so a scheduling hiccup on a shared runner does not decide the result.
    double best = 1e9;
    std::size_t count = 0;
    for (int run = 0; run < 3; ++run) {
        std::vector<PhotoCatalog::ImageRow> rows;
        const auto started = std::chrono::steady_clock::now();
        ASSERT_EQ("", _catalog.queryImages(f, folder(1, true), &rows));
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        best = std::min(best, ms);
        count = rows.size();
    }
    EXPECT_GT(count, 1000u);
    std::printf("PhotoFilterPerf: %zu of 100000 images in %.1f ms\n", count, best);
    EXPECT_LT(best, 200.) << "filtered query took " << best << " ms";

    std::vector<PhotoCatalog::ImageRow> all;
    const auto started = std::chrono::steady_clock::now();
    ASSERT_EQ("", _catalog.queryImages(Filter(), PhotoCatalog::QueryScope(), &all));
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    EXPECT_EQ(100000u, all.size());
    std::printf("PhotoFilterPerf: unfiltered 100000 images in %.1f ms\n", ms);
}
