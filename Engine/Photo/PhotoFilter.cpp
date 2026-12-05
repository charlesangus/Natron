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

#include "PhotoFilter.h"

#include <cmath>
#include <utility>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QString>

NATRON_NAMESPACE_ENTER

void
PhotoSqlFragment::append(const PhotoSqlFragment& other)
{
    sql += other.sql;
    params.insert(params.end(), other.params.begin(), other.params.end());
}

namespace {

const char* const kLabelNames[] = { "none", "red", "yellow", "green", "blue", "purple" };
constexpr int kLabelCount = static_cast<int>(sizeof(kLabelNames) / sizeof(kLabelNames[0]));

const char*
ratingOpName(PhotoFilter::RatingOp op)
{
    switch (op) {
    case PhotoFilter::RatingOp::eAtLeast:
        return "atLeast";
    case PhotoFilter::RatingOp::eExactly:
        return "exactly";
    case PhotoFilter::RatingOp::eAtMost:
        return "atMost";
    case PhotoFilter::RatingOp::eAny:
        break;
    }
    return "any";
}

const char*
ratingOpSql(PhotoFilter::RatingOp op)
{
    switch (op) {
    case PhotoFilter::RatingOp::eAtLeast:
        return " >= ?";
    case PhotoFilter::RatingOp::eAtMost:
        return " <= ?";
    case PhotoFilter::RatingOp::eExactly:
    case PhotoFilter::RatingOp::eAny:
        break;
    }
    return " = ?";
}

std::vector<std::string>
splitWords(const std::string& text)
{
    std::vector<std::string> words;
    std::string word;
    for (char c : text) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') {
            if (!word.empty()) {
                words.push_back(word);
                word.clear();
            }
        } else {
            word += c;
        }
    }
    if (!word.empty()) {
        words.push_back(word);
    }
    return words;
}

std::vector<std::string>
keywordLevels(const std::string& path)
{
    std::vector<std::string> levels;
    std::size_t pos = 0;
    while (pos <= path.size()) {
        std::size_t end = path.find('|', pos);
        if (end == std::string::npos) {
            end = path.size();
        }
        if (end > pos) {
            levels.push_back(path.substr(pos, end - pos));
        }
        pos = end + 1;
    }
    return levels;
}

std::string
likePattern(const std::string& word)
{
    std::string pattern = "%";
    for (char c : word) {
        if (c == '\\' || c == '%' || c == '_') {
            pattern += '\\';
        }
        pattern += c;
    }
    pattern += '%';
    return pattern;
}

/// "(?, ?, ?)" for count values.
std::string
placeholders(std::size_t count)
{
    std::string out = "(";
    for (std::size_t n = 0; n < count; ++n) {
        out += n == 0 ? "?" : ", ?";
    }
    out += ')';
    return out;
}

/// The id of the keyword at path, or NULL when the catalog has no such keyword or the path has
/// no level. Written against COALESCE(parent_id, 0) so each level is a lookup in the
/// keywords_parent_name index.
PhotoSqlFragment
keywordIdExpression(const std::string& path)
{
    PhotoSqlFragment expr;
    const std::vector<std::string> levels = keywordLevels(path);
    if (levels.empty()) {
        expr.sql = "NULL";
        return expr;
    }
    expr.sql = "0";
    for (const std::string& level : levels) {
        PhotoSqlFragment next;
        next.sql = "(SELECT id FROM keywords WHERE COALESCE(parent_id, 0) = ";
        next.append(expr);
        next.sql += " AND name = ?)";
        next.params.emplace_back(level);
        expr = std::move(next);
    }
    return expr;
}

/// Images holding one of the keywords in idSet (a SELECT of keyword ids), or one below them
/// when withChildren.
PhotoSqlFragment
holdsKeyword(const PhotoSqlFragment& idSet, bool withChildren)
{
    PhotoSqlFragment term;
    term.sql = "EXISTS (SELECT 1 FROM image_keywords ik WHERE ik.image_id = i.id AND ik.keyword_id IN (";
    if (withChildren) {
        term.sql += "WITH RECURSIVE d(id) AS (";
        term.append(idSet);
        term.sql += " UNION SELECT k.id FROM keywords k JOIN d ON k.parent_id = d.id) SELECT id FROM d";
    } else {
        term.append(idSet);
    }
    term.sql += "))";
    return term;
}

/// The rating, pick and label criteria over the table aliased alias; empty sql when none is set.
PhotoSqlFragment
takeLevelCondition(const PhotoFilter& f, const char* alias)
{
    std::vector<PhotoSqlFragment> terms;
    const std::string a(alias);
    if (f.ratingOp != PhotoFilter::RatingOp::eAny) {
        PhotoSqlFragment t;
        t.sql = a + ".rating" + ratingOpSql(f.ratingOp);
        t.params.emplace_back(static_cast<std::int64_t>(f.rating));
        terms.push_back(std::move(t));
    }
    if (f.picked || f.rejected || f.unflagged) {
        PhotoSqlFragment t;
        if (f.picked) {
            t.params.emplace_back(static_cast<std::int64_t>(1));
        }
        if (f.rejected) {
            t.params.emplace_back(static_cast<std::int64_t>(-1));
        }
        if (f.unflagged) {
            t.params.emplace_back(static_cast<std::int64_t>(0));
        }
        t.sql = a + ".pick IN " + placeholders(t.params.size());
        terms.push_back(std::move(t));
    }
    if (!f.labels.empty()) {
        PhotoSqlFragment t;
        for (PhotoColorLabel label : f.labels) {
            t.params.emplace_back(static_cast<std::int64_t>(label));
        }
        t.sql = a + ".label IN " + placeholders(t.params.size());
        terms.push_back(std::move(t));
    }
    PhotoSqlFragment out;
    for (std::size_t n = 0; n < terms.size(); ++n) {
        if (n > 0) {
            out.sql += " AND ";
        }
        out.append(terms[n]);
    }
    return out;
}

PhotoSqlFragment
textList(const char* column, const std::vector<std::string>& values)
{
    PhotoSqlFragment t;
    t.sql = std::string(column) + " IN " + placeholders(values.size());
    for (const std::string& v : values) {
        t.params.emplace_back(v);
    }
    return t;
}

const char*
flagSql(PhotoFilter::Flag flag, const char* yes, const char* no)
{
    return flag == PhotoFilter::Flag::eYes ? yes : no;
}

QJsonArray
toJsonArray(const std::vector<std::string>& values)
{
    QJsonArray array;
    for (const std::string& v : values) {
        array.append(QString::fromStdString(v));
    }
    return array;
}

std::string
readStrings(const QJsonValue& value, const char* key, std::vector<std::string>* out)
{
    if (!value.isArray()) {
        return std::string("\"") + key + "\" must be an array of strings";
    }
    out->clear();
    for (const QJsonValue& item : value.toArray()) {
        if (!item.isString()) {
            return std::string("\"") + key + "\" must be an array of strings";
        }
        out->push_back(item.toString().toStdString());
    }
    return std::string();
}

std::string
readFlag(const QJsonValue& value, const char* key, PhotoFilter::Flag* out)
{
    if (!value.isBool()) {
        return std::string("\"") + key + "\" must be true or false";
    }
    *out = value.toBool() ? PhotoFilter::Flag::eYes : PhotoFilter::Flag::eNo;
    return std::string();
}

std::string
readString(const QJsonValue& value, const char* key, std::string* out)
{
    if (!value.isString()) {
        return std::string("\"") + key + "\" must be a string";
    }
    *out = value.toString().toStdString();
    return std::string();
}

std::string
readBool(const QJsonValue& value, const char* key, bool* out)
{
    if (!value.isBool()) {
        return std::string("\"") + key + "\" must be true or false";
    }
    *out = value.toBool();
    return std::string();
}

} // namespace

bool
PhotoFilter::operator==(const PhotoFilter& o) const
{
    return ratingOp == o.ratingOp && rating == o.rating && picked == o.picked && rejected == o.rejected && unflagged == o.unflagged
        && labels == o.labels && matchTakes == o.matchTakes && keywords == o.keywords && keywordMatch == o.keywordMatch
        && includeChildKeywords == o.includeChildKeywords && cameras == o.cameras && lenses == o.lenses && captureFrom == o.captureFrom
        && captureTo == o.captureTo && missing == o.missing && sidecarNewer == o.sidecarNewer && hasTakes == o.hasTakes && text == o.text;
}

bool
PhotoFilter::isEmpty() const
{
    return ratingOp == RatingOp::eAny && !picked && !rejected && !unflagged && labels.empty() && keywords.empty() && cameras.empty()
        && lenses.empty() && captureFrom.empty() && captureTo.empty() && missing == Flag::eAny && sidecarNewer == Flag::eAny
        && hasTakes == Flag::eAny && splitWords(text).empty();
}

std::string
PhotoFilter::toJson() const
{
    QJsonObject root;
    if (ratingOp != RatingOp::eAny) {
        QJsonObject r;
        r.insert(QStringLiteral("op"), QString::fromLatin1(ratingOpName(ratingOp)));
        r.insert(QStringLiteral("value"), rating);
        root.insert(QStringLiteral("rating"), r);
    }
    if (picked || rejected || unflagged) {
        QJsonArray pick;
        if (picked) {
            pick.append(QStringLiteral("picked"));
        }
        if (rejected) {
            pick.append(QStringLiteral("rejected"));
        }
        if (unflagged) {
            pick.append(QStringLiteral("unflagged"));
        }
        root.insert(QStringLiteral("pick"), pick);
    }
    if (!labels.empty()) {
        QJsonArray array;
        for (PhotoColorLabel label : labels) {
            const int index = static_cast<int>(label);
            array.append(QString::fromLatin1(index >= 0 && index < kLabelCount ? kLabelNames[index] : "none"));
        }
        root.insert(QStringLiteral("labels"), array);
    }
    if (matchTakes) {
        root.insert(QStringLiteral("matchTakes"), true);
    }
    if (!keywords.empty()) {
        root.insert(QStringLiteral("keywords"), toJsonArray(keywords));
    }
    if (keywordMatch == KeywordMatch::eAll) {
        root.insert(QStringLiteral("keywordMatch"), QStringLiteral("all"));
    }
    if (!includeChildKeywords) {
        root.insert(QStringLiteral("includeChildKeywords"), false);
    }
    if (!cameras.empty()) {
        root.insert(QStringLiteral("cameras"), toJsonArray(cameras));
    }
    if (!lenses.empty()) {
        root.insert(QStringLiteral("lenses"), toJsonArray(lenses));
    }
    if (!captureFrom.empty()) {
        root.insert(QStringLiteral("captureFrom"), QString::fromStdString(captureFrom));
    }
    if (!captureTo.empty()) {
        root.insert(QStringLiteral("captureTo"), QString::fromStdString(captureTo));
    }
    const std::pair<const char*, Flag> flags[] = { { "missing", missing }, { "sidecarNewer", sidecarNewer }, { "hasTakes", hasTakes } };
    for (const auto& flag : flags) {
        if (flag.second != Flag::eAny) {
            root.insert(QString::fromLatin1(flag.first), flag.second == Flag::eYes);
        }
    }
    if (!text.empty()) {
        root.insert(QStringLiteral("text"), QString::fromStdString(text));
    }
    return QJsonDocument(root).toJson(QJsonDocument::Compact).toStdString();
}

std::string
PhotoFilter::fromJson(const std::string& json, PhotoFilter* out)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray::fromStdString(json), &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        return "Filter is not valid JSON: " + parseError.errorString().toStdString();
    }
    if (!document.isObject()) {
        return "Filter must be a JSON object";
    }
    const QJsonObject root = document.object();
    PhotoFilter f;
    std::string error;
    for (auto it = root.constBegin(); it != root.constEnd() && error.empty(); ++it) {
        const std::string key = it.key().toStdString();
        const QJsonValue value = it.value();
        if (key == "rating") {
            const QJsonObject r = value.toObject();
            const std::string op = r.value(QStringLiteral("op")).toString().toStdString();
            const QJsonValue v = r.value(QStringLiteral("value"));
            const double number = v.toDouble(-1.);
            if (op == "atLeast") {
                f.ratingOp = RatingOp::eAtLeast;
            } else if (op == "exactly") {
                f.ratingOp = RatingOp::eExactly;
            } else if (op == "atMost") {
                f.ratingOp = RatingOp::eAtMost;
            } else {
                error = "\"rating\" needs an \"op\" of atLeast, exactly or atMost";
            }
            if (error.empty() && (!v.isDouble() || number < 0. || number > 5. || std::floor(number) != number)) {
                error = "\"rating\" needs a \"value\" from 0 to 5";
            }
            if (error.empty()) {
                f.rating = static_cast<int>(number);
            }
        } else if (key == "pick") {
            std::vector<std::string> states;
            error = readStrings(value, "pick", &states);
            for (const std::string& s : states) {
                if (s == "picked") {
                    f.picked = true;
                } else if (s == "rejected") {
                    f.rejected = true;
                } else if (s == "unflagged") {
                    f.unflagged = true;
                } else {
                    error = "Unknown pick state \"" + s + "\"";
                }
            }
        } else if (key == "labels") {
            std::vector<std::string> names;
            error = readStrings(value, "labels", &names);
            for (const std::string& name : names) {
                int index = 0;
                while (index < kLabelCount && name != kLabelNames[index]) {
                    ++index;
                }
                if (index == kLabelCount) {
                    error = "Unknown colour label \"" + name + "\"";
                    break;
                }
                f.labels.push_back(static_cast<PhotoColorLabel>(index));
            }
        } else if (key == "matchTakes") {
            error = readBool(value, "matchTakes", &f.matchTakes);
        } else if (key == "keywords") {
            error = readStrings(value, "keywords", &f.keywords);
        } else if (key == "keywordMatch") {
            const std::string match = value.toString().toStdString();
            if (match == "all") {
                f.keywordMatch = KeywordMatch::eAll;
            } else if (match == "any") {
                f.keywordMatch = KeywordMatch::eAny;
            } else {
                error = "\"keywordMatch\" must be \"any\" or \"all\"";
            }
        } else if (key == "includeChildKeywords") {
            error = readBool(value, "includeChildKeywords", &f.includeChildKeywords);
        } else if (key == "cameras") {
            error = readStrings(value, "cameras", &f.cameras);
        } else if (key == "lenses") {
            error = readStrings(value, "lenses", &f.lenses);
        } else if (key == "captureFrom") {
            error = readString(value, "captureFrom", &f.captureFrom);
        } else if (key == "captureTo") {
            error = readString(value, "captureTo", &f.captureTo);
        } else if (key == "missing") {
            error = readFlag(value, "missing", &f.missing);
        } else if (key == "sidecarNewer") {
            error = readFlag(value, "sidecarNewer", &f.sidecarNewer);
        } else if (key == "hasTakes") {
            error = readFlag(value, "hasTakes", &f.hasTakes);
        } else if (key == "text") {
            error = readString(value, "text", &f.text);
        } else {
            error = "Unknown filter member \"" + key + "\"";
        }
    }
    if (!error.empty()) {
        return error;
    }
    *out = std::move(f);
    return std::string();
}

PhotoSqlFragment
PhotoFilter::condition() const
{
    std::vector<PhotoSqlFragment> terms;

    PhotoSqlFragment imageLevel = takeLevelCondition(*this, "i");
    if (!imageLevel.sql.empty()) {
        if (matchTakes) {
            PhotoSqlFragment t;
            t.sql = "(";
            t.append(imageLevel);
            t.sql += ") OR EXISTS (SELECT 1 FROM takes t WHERE t.image_id = i.id AND ";
            t.append(takeLevelCondition(*this, "t"));
            t.sql += ")";
            terms.push_back(std::move(t));
        } else {
            terms.push_back(std::move(imageLevel));
        }
    }

    if (!keywords.empty()) {
        PhotoSqlFragment t;
        const char* join = keywordMatch == KeywordMatch::eAll ? " AND " : " OR ";
        for (std::size_t n = 0; n < keywords.size(); ++n) {
            if (n > 0) {
                t.sql += join;
            }
            PhotoSqlFragment idSet;
            idSet.sql = "SELECT ";
            idSet.append(keywordIdExpression(keywords[n]));
            t.append(holdsKeyword(idSet, includeChildKeywords));
        }
        terms.push_back(std::move(t));
    }

    if (!cameras.empty()) {
        terms.push_back(textList(cameraNameSql("i").c_str(), cameras));
    }
    if (!lenses.empty()) {
        terms.push_back(textList("i.lens", lenses));
    }
    if (!captureFrom.empty()) {
        PhotoSqlFragment t;
        t.sql = "i.capture_time <> '' AND i.capture_time >= ?";
        t.params.emplace_back(captureFrom);
        terms.push_back(std::move(t));
    }
    if (!captureTo.empty()) {
        // Every completion of the inclusive prefix sorts below prefix + "~": the timestamp
        // characters (digits, '-', ':', 'T') are all below '~'.
        PhotoSqlFragment t;
        t.sql = "i.capture_time <> '' AND i.capture_time < ?";
        t.params.emplace_back(captureTo + "~");
        terms.push_back(std::move(t));
    }

    // Literal 0/1 rather than parameters so the partial indexes on missing and sidecar_newer apply.
    if (missing != Flag::eAny) {
        terms.push_back(PhotoSqlFragment { flagSql(missing, "i.missing = 1", "i.missing = 0"), {} });
    }
    if (sidecarNewer != Flag::eAny) {
        terms.push_back(PhotoSqlFragment { flagSql(sidecarNewer, "i.sidecar_newer = 1", "i.sidecar_newer = 0"), {} });
    }
    if (hasTakes != Flag::eAny) {
        terms.push_back(PhotoSqlFragment { flagSql(hasTakes, "EXISTS (SELECT 1 FROM takes t WHERE t.image_id = i.id)",
                                                   "NOT EXISTS (SELECT 1 FROM takes t WHERE t.image_id = i.id)"),
                                           {} });
    }

    for (const std::string& word : splitWords(text)) {
        const std::string pattern = likePattern(word);
        PhotoSqlFragment t;
        t.sql = "i.filename LIKE ? ESCAPE '\\' OR i.title LIKE ? ESCAPE '\\' OR i.caption LIKE ? ESCAPE '\\' OR ";
        t.params.emplace_back(pattern);
        t.params.emplace_back(pattern);
        t.params.emplace_back(pattern);
        PhotoSqlFragment idSet;
        idSet.sql = "SELECT id FROM keywords WHERE name LIKE ? ESCAPE '\\'";
        idSet.params.emplace_back(pattern);
        t.append(holdsKeyword(idSet, true));
        terms.push_back(std::move(t));
    }

    PhotoSqlFragment out;
    if (terms.empty()) {
        out.sql = "1";
        return out;
    }
    for (std::size_t n = 0; n < terms.size(); ++n) {
        out.sql += n == 0 ? "(" : " AND (";
        out.append(terms[n]);
        out.sql += ")";
    }
    return out;
}

std::string
PhotoFilter::cameraNameSql(const std::string& alias)
{
    const std::string prefix = alias.empty() ? std::string() : alias + ".";
    const std::string make = prefix + "make";
    const std::string model = prefix + "model";
    return "(CASE WHEN " + make + " = '' THEN " + model + " WHEN " + model + " = '' THEN " + make + " WHEN lower(substr(" + model + ", 1, length("
        + make + "))) = lower(" + make + ") THEN " + model + " ELSE " + make + " || ' ' || " + model + " END)";
}

PhotoSqlFragment
PhotoFilter::folderCondition(std::int64_t folderId, bool includeSubfolders)
{
    PhotoSqlFragment out;
    if (includeSubfolders) {
        out.sql = "f.id = ? OR substr(f.path, 1, length((SELECT path FROM folders WHERE id = ?)) + 1) = (SELECT path FROM folders WHERE id = ?) || '/'";
        out.params.assign(3, PhotoSqlFragment::Param(folderId));
    } else {
        out.sql = "f.id = ?";
        out.params.emplace_back(folderId);
    }
    return out;
}

PhotoSqlFragment
PhotoFilter::membershipCondition(const std::vector<std::int64_t>& collectionIds)
{
    PhotoSqlFragment out;
    if (collectionIds.empty()) {
        out.sql = "0";
        return out;
    }
    out.sql = "i.id IN (SELECT image_id FROM collection_images WHERE collection_id IN " + placeholders(collectionIds.size()) + ")";
    for (std::int64_t id : collectionIds) {
        out.params.emplace_back(id);
    }
    return out;
}

PhotoSqlFragment
PhotoFilter::buildQuery(const std::string& select, const PhotoSqlFragment& scope, const std::string& orderBy) const
{
    PhotoSqlFragment query;
    query.sql = select + " WHERE (";
    if (scope.sql.empty()) {
        query.sql += "1";
    } else {
        query.append(scope);
    }
    query.sql += ") AND (";
    query.append(condition());
    query.sql += ")";
    if (!orderBy.empty()) {
        query.sql += " " + orderBy;
    }
    return query;
}

NATRON_NAMESPACE_EXIT
