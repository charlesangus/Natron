/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include "AssetGallerySidecar.h"

#include <algorithm>

// clang-format off
CLANG_DIAG_OFF(deprecated-declarations)
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QSaveFile>
CLANG_DIAG_ON(deprecated-declarations)
// clang-format on

NATRON_NAMESPACE_ENTER

namespace AssetGallerySidecar {

namespace {

    const int kFormatVersion = 1;
    const char* const kFormatKey = "format";
    const char* const kAssetsKey = "assets";
    const char* const kStarKey = "star";
    const char* const kTagsKey = "tags";

    QString
    key(const char* name)
    {
        return QString::fromLatin1(name);
    }

    QString
    translated(const char* text)
    {
        return QCoreApplication::translate("AssetGallerySidecar", text);
    }

    enum class ReadStatus {
        Missing,
        Ok,
        Failed
    };

    ReadStatus
    readDocument(const QString& path,
                 QJsonObject* document,
                 QString* error)
    {
        QFile file(path);
        if (!file.exists()) {
            *document = QJsonObject();

            return ReadStatus::Missing;
        }
        if (!file.open(QIODevice::ReadOnly)) {
            *error = translated("%1 cannot be read: %2").arg(path, file.errorString());

            return ReadStatus::Failed;
        }
        QJsonParseError parseError;
        const QJsonDocument parsed = QJsonDocument::fromJson(file.readAll(), &parseError);
        if (parseError.error != QJsonParseError::NoError) {
            *error = translated("%1 is malformed: %2").arg(path, parseError.errorString());

            return ReadStatus::Failed;
        }
        if (!parsed.isObject()) {
            *error = translated("%1 is malformed: it does not hold a JSON object.").arg(path);

            return ReadStatus::Failed;
        }
        *document = parsed.object();
        const QJsonValue format = document->value(key(kFormatKey));
        if (!format.isDouble() || (format.toDouble() != static_cast<double>(kFormatVersion))) {
            *error = translated("%1 has an unknown format; only format %2 can be read.").arg(path).arg(kFormatVersion);

            return ReadStatus::Failed;
        }
        const QJsonValue assets = document->value(key(kAssetsKey));
        if (!assets.isUndefined() && !assets.isObject()) {
            *error = translated("%1 is malformed: \"assets\" is not an object.").arg(path);

            return ReadStatus::Failed;
        }

        return ReadStatus::Ok;
    }

    QStringList
    tagsOf(const QJsonObject& entry)
    {
        QStringList tags;
        const QJsonArray array = entry.value(key(kTagsKey)).toArray();
        for (const QJsonValue& tag : array) {
            if (tag.isString()) {
                tags.push_back(tag.toString());
            }
        }

        return tags;
    }

} // anon namespace

QString
sidecarPath(const QString& root)
{
    return QDir(root).filePath(QString::fromLatin1(kAssetGallerySidecarFileName));
}

QStringList
normalizedTags(const QStringList& tags)
{
    QStringList result;
    for (const QString& tag : tags) {
        const QString trimmed = tag.trimmed();
        if (!trimmed.isEmpty()) {
            result.push_back(trimmed);
        }
    }
    std::sort(result.begin(), result.end(), [](const QString& a, const QString& b) {
        const int folded = a.compare(b, Qt::CaseInsensitive);

        return (folded != 0) ? (folded < 0) : (a < b);
    });
    result.erase(std::unique(result.begin(), result.end()), result.end());

    return result;
}

LoadResult
load(const QString& root)
{
    LoadResult result;
    QJsonObject document;
    if (readDocument(sidecarPath(root), &document, &result.error) == ReadStatus::Failed) {
        result.editable = false;

        return result;
    }
    const QJsonObject assets = document.value(key(kAssetsKey)).toObject();
    for (auto it = assets.constBegin(); it != assets.constEnd(); ++it) {
        if (!it.value().isObject()) {
            continue;
        }
        const QJsonObject entry = it.value().toObject();
        AssetTags tags;
        tags.star = entry.value(key(kStarKey)).toBool(false);
        tags.tags = normalizedTags(tagsOf(entry));
        result.assets[it.key()] = tags;
    }

    return result;
}

bool
apply(const QString& root,
      const Edit& edit,
      QString* error)
{
    QString reason;
    const QFileInfo rootInfo(root);
    if (!rootInfo.isDir()) {
        reason = translated("The folder %1 does not exist.").arg(root);
    }
    const QString path = sidecarPath(root);
    QJsonObject document;
    if (reason.isEmpty() && (readDocument(path, &document, &reason) == ReadStatus::Failed)) {
        reason = translated("Tags and stars are not saved, so as not to overwrite it. %1").arg(reason);
    }
    const QFileInfo fileInfo(path);
    if (reason.isEmpty() && (!rootInfo.isWritable() || (fileInfo.exists() && !fileInfo.isWritable()))) {
        reason = translated("The library %1 is read-only, so its tags and stars cannot be changed.").arg(root);
    }

    QJsonObject assets = document.value(key(kAssetsKey)).toObject();
    if (reason.isEmpty()) {
        for (const QString& relPath : edit.relPaths) {
            const QJsonValue existing = assets.value(relPath);
            if (!existing.isUndefined() && !existing.isObject()) {
                reason = translated("%1 is malformed: the entry for %2 is not an object.").arg(path, relPath);
                break;
            }
        }
    }
    if (!reason.isEmpty()) {
        if (error) {
            *error = reason;
        }

        return false;
    }

    const QStringList added = normalizedTags(edit.addTags);
    const QStringList removed = normalizedTags(edit.removeTags);
    for (const QString& relPath : edit.relPaths) {
        QJsonObject entry = assets.value(relPath).toObject();
        if (edit.setStar.has_value()) {
            if (edit.setStar.value()) {
                entry.insert(key(kStarKey), true);
            } else {
                entry.remove(key(kStarKey));
            }
        }
        if (!added.isEmpty() || !removed.isEmpty()) {
            QStringList tags = tagsOf(entry) + added;
            for (const QString& tag : removed) {
                tags.removeAll(tag);
            }
            tags = normalizedTags(tags);
            if (tags.isEmpty()) {
                entry.remove(key(kTagsKey));
            } else {
                entry.insert(key(kTagsKey), QJsonArray::fromStringList(tags));
            }
        }
        if (entry.isEmpty()) {
            assets.remove(relPath);
        } else {
            assets.insert(relPath, entry);
        }
    }
    document.insert(key(kFormatKey), kFormatVersion);
    document.insert(key(kAssetsKey), assets);

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) {
            *error = translated("%1 cannot be written: %2").arg(path, file.errorString());
        }

        return false;
    }
    const QByteArray bytes = QJsonDocument(document).toJson(QJsonDocument::Indented);
    if ((file.write(bytes) != bytes.size()) || !file.commit()) {
        if (error) {
            *error = translated("%1 cannot be written: %2").arg(path, file.errorString());
        }

        return false;
    }

    return true;
} // apply

} // namespace AssetGallerySidecar

NATRON_NAMESPACE_EXIT
