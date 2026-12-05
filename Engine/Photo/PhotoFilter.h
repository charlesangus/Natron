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

#ifndef Engine_Photo_PhotoFilter_h
#define Engine_Photo_PhotoFilter_h

#include "Global/Macros.h"

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

#include "Engine/Photo/PhotoMetadata.h"

NATRON_NAMESPACE_ENTER

/// A piece of SQL whose values are all "?" placeholders, bound from params in order.
struct PhotoSqlFragment {
    using Param = std::variant<std::int64_t, std::string>;

    std::string sql;
    std::vector<Param> params;

    void append(const std::string& text) { sql += text; }
    void append(const PhotoSqlFragment& other);
};

/// What a library search asks for. Every criterion left at its default matches everything; the
/// criteria that are set must all hold. The JSON form is what a smart collection stores.
struct PhotoFilter {
    enum class RatingOp {
        eAny,
        eAtLeast,
        eExactly,
        eAtMost,
    };

    enum class KeywordMatch {
        eAny,
        eAll,
    };

    /// A yes/no property that may also be left unconstrained.
    enum class Flag {
        eAny,
        eYes,
        eNo,
    };

    RatingOp ratingOp = RatingOp::eAny;
    int rating = 0; ///< 0..5, compared per ratingOp

    /// Pick states to accept; all false accepts every state.
    bool picked = false;
    bool rejected = false;
    bool unflagged = false;

    /// Labels to accept, PhotoColorLabel::eNone meaning "no label"; empty accepts every label.
    std::vector<PhotoColorLabel> labels;

    /// When set, rating, pick and labels also accept an image one of whose takes satisfies all
    /// three of them.
    bool matchTakes = false;

    /// Keyword paths such as "Places|France". A path the catalog does not know matches no image.
    std::vector<std::string> keywords;
    KeywordMatch keywordMatch = KeywordMatch::eAny;
    bool includeChildKeywords = true; ///< a path also matches images holding a keyword below it

    std::vector<std::string> cameras; ///< camera names as cameraNameSql forms them, any of them; empty accepts every camera
    std::vector<std::string> lenses; ///< lens names, any of them; empty accepts every lens

    /// Inclusive bounds on the capture time, each a prefix of "YYYY-MM-DDTHH:MM:SS" ("2024",
    /// "2024-03", "2024-03-05", ...); empty is unbounded. Images with no capture time fail
    /// any bound.
    std::string captureFrom;
    std::string captureTo;

    Flag missing = Flag::eAny;
    Flag sidecarNewer = Flag::eAny;
    Flag hasTakes = Flag::eAny;

    /// Whitespace-separated words, each of which must appear (case-insensitively for ASCII) in
    /// the file name, title, caption, or the name of a keyword the image holds or of one of
    /// that keyword's parents.
    std::string text;

    bool operator==(const PhotoFilter& other) const;
    bool operator!=(const PhotoFilter& other) const { return !(*this == other); }

    /// True when no criterion is set.
    bool isEmpty() const;

    /// Compact JSON holding only the criteria that are set.
    std::string toJson() const;

    /// Replaces *out with the filter in json; on failure returns the reason and leaves *out
    /// unchanged. Members it does not know are errors, absent members keep their defaults.
    static std::string fromJson(const std::string& json, PhotoFilter* out);

    /// The criteria as one boolean SQL expression over "images i" joined to "folders f"; "1"
    /// when the filter is empty.
    PhotoSqlFragment condition() const;

    /// The camera name shown for an image: make and model joined by a space, or the model alone
    /// when it already starts with the make (ignoring ASCII case), or whichever of the two is set.
    /// alias is the images table alias ("i") or empty for bare column names; both forms are the
    /// same expression to SQLite, so the catalog's index on it serves the filter.
    static std::string cameraNameSql(const std::string& alias);

    /// Images whose folder is folderId, or lies below it when includeSubfolders.
    static PhotoSqlFragment folderCondition(std::int64_t folderId, bool includeSubfolders);

    /// Images that are members of any of the given manual collections.
    static PhotoSqlFragment membershipCondition(const std::vector<std::int64_t>& collectionIds);

    /// select (a SELECT over "images i JOIN folders f ON f.id = i.folder_id" with no WHERE),
    /// restricted to the scope and to this filter, followed by orderBy.
    PhotoSqlFragment buildQuery(const std::string& select, const PhotoSqlFragment& scope, const std::string& orderBy) const;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Photo_PhotoFilter_h
