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

#include "AssetGalleryScan.h"

#include <algorithm>
#include <initializer_list>
#include <utility>

// clang-format off
CLANG_DIAG_OFF(deprecated-declarations)
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
CLANG_DIAG_ON(deprecated-declarations)
// clang-format on

#include "Engine/Nodes/Scene/ComponentLayout.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace AssetGalleryScan {

namespace {

    const QChar kSeparator = QLatin1Char('/');

    bool
    isUsdSuffix(const QString& suffix)
    {
        const QString lower = suffix.toLower();

        return lower == QLatin1String("usd") || lower == QLatin1String("usda") || lower == QLatin1String("usdc") || lower == QLatin1String("usdz");
    }

    QString
    joinRel(const QString& relDir,
            const QString& name)
    {
        return relDir.isEmpty() ? name : relDir + kSeparator + name;
    }

    qint64
    modifiedMs(const QFileInfo& info)
    {
        return info.lastModified().toMSecsSinceEpoch();
    }

    bool
    canList(const QFileInfo& dir)
    {
        return dir.isReadable() && dir.isExecutable();
    }

    QString
    translated(const char* text)
    {
        return QCoreApplication::translate("AssetGalleryScan", text);
    }

    class Walker {
    public:
        Walker(const QString& root,
               const std::atomic<bool>& cancelled,
               const BatchCallback& onBatch,
               std::size_t batchSize,
               int batchIntervalMs,
               ScanReport& report)
            : _root(root)
            , _cancelled(cancelled)
            , _onBatch(onBatch)
            , _batchSize(std::max<std::size_t>(1, batchSize))
            , _batchIntervalMs(batchIntervalMs)
            , _report(report)
        {
            _sinceFlush.start();
        }

        // False once the scan is cancelled; the caller must then stop.
        bool add(AssetEntry&& entry)
        {
            entry.root = _root;
            _pending.push_back(std::move(entry));
            if ((_pending.size() >= _batchSize) || (_sinceFlush.elapsed() >= _batchIntervalMs)) {
                flush();
            }

            return !_cancelled.load();
        }

        void flush()
        {
            _sinceFlush.restart();
            if (_pending.empty()) {
                return;
            }
            std::vector<AssetEntry> batch;
            batch.swap(_pending);
            if (_onBatch) {
                _onBatch(std::move(batch));
            }
        }

        void reportUnreadable(const QString& absPath)
        {
            _report.unreadableDirs.push_back(absPath);
        }

        // False once the scan is cancelled.
        bool scanComponent(const QString& absDir,
                           const QString& relDir,
                           const QString& name,
                           const QFileInfo& topFile,
                           const QSet<QString>& names)
        {
            AssetEntry component;
            component.kind = AssetKind::Component;
            component.relPath = joinRel(relDir, topFile.fileName());
            component.name = name;
            component.mtime = modifiedMs(topFile);
            component.size = topFile.size();
            const QDir dir(absDir);
            const QString pngName = QString::fromLatin1(ComponentLayout::kThumbnailFileName);
            for (const QString& fileName : { pngName, QFileInfo(pngName).completeBaseName() + QString::fromLatin1(".jpg") }) {
                if (!names.contains(fileName)) {
                    continue;
                }
                const QFileInfo thumbnailInfo(dir.filePath(fileName));
                if (thumbnailInfo.isFile()) {
                    component.thumbnailPath = thumbnailInfo.absoluteFilePath();
                    component.thumbnailMtime = modifiedMs(thumbnailInfo);
                    component.mtime = std::max(component.mtime, component.thumbnailMtime);
                    break;
                }
            }
            const QString thumbnailPath = component.thumbnailPath;
            const qint64 thumbnailMtime = component.thumbnailMtime;
            const QString componentRelPath = component.relPath;
            if (!add(std::move(component))) {
                return false;
            }

            const QString variantsName = QString::fromLatin1(ComponentLayout::kVariantLayersDirectory);
            if (!names.contains(variantsName)) {
                return true;
            }
            const QFileInfo variantsInfo(dir.filePath(variantsName));
            if (!variantsInfo.isDir()) {
                return true;
            }
            if (!canList(variantsInfo)) {
                reportUnreadable(variantsInfo.absoluteFilePath());

                return true;
            }
            const QString prefix = name + QLatin1Char('_');
            const QString suffix = QString::fromLatin1(".usd");
            const QFileInfoList variants = QDir(variantsInfo.absoluteFilePath()).entryInfoList(QDir::Files, QDir::Name);
            for (const QFileInfo& variantFile : variants) {
                const QString fileName = variantFile.fileName();
                if (!fileName.startsWith(prefix) || !fileName.endsWith(suffix) || (fileName.size() <= prefix.size() + suffix.size())) {
                    continue;
                }
                AssetEntry layer;
                layer.kind = AssetKind::VariantLayer;
                layer.variant = fileName.mid(prefix.size(), fileName.size() - prefix.size() - suffix.size());
                layer.name = name + QString::fromUtf8(" · ") + layer.variant;
                layer.relPath = joinRel(joinRel(relDir, variantsName), fileName);
                layer.componentRelPath = componentRelPath;
                layer.thumbnailPath = thumbnailPath;
                layer.thumbnailMtime = thumbnailMtime;
                layer.mtime = modifiedMs(variantFile);
                layer.size = variantFile.size();
                if (!add(std::move(layer))) {
                    return false;
                }
            }

            return true;
        }

        // False once the scan is cancelled.
        bool scanPlainFiles(const QString& absDir,
                            const QString& relDir,
                            const QFileInfoList& files,
                            const QSet<QString>& names)
        {
            static const QRegularExpression sidecarLayer(QString::fromLatin1("^(.*)_layer[0-9]+$"));
            const QDir dir(absDir);
            for (const QFileInfo& file : files) {
                const QString suffix = file.suffix();
                if (!isUsdSuffix(suffix)) {
                    continue;
                }
                const QString stem = file.completeBaseName();
                const QRegularExpressionMatch match = sidecarLayer.match(stem);
                if (match.hasMatch() && names.contains(match.captured(1) + QLatin1Char('.') + suffix)) {
                    continue;
                }
                AssetEntry entry;
                entry.kind = AssetKind::File;
                entry.relPath = joinRel(relDir, file.fileName());
                entry.name = stem;
                entry.mtime = modifiedMs(file);
                entry.size = file.size();
                for (const char* thumbnailSuffix : { "_thumbnail.png", "_thumbnail.jpg" }) {
                    const QString thumbnailName = stem + QString::fromLatin1(thumbnailSuffix);
                    const QFileInfo thumbnailInfo(dir.filePath(thumbnailName));
                    if (names.contains(thumbnailName) && thumbnailInfo.isFile()) {
                        entry.thumbnailPath = dir.absoluteFilePath(thumbnailName);
                        entry.thumbnailMtime = modifiedMs(thumbnailInfo);
                        break;
                    }
                }
                if (!add(std::move(entry))) {
                    return false;
                }
            }

            return true;
        }

    private:
        QString _root;
        const std::atomic<bool>& _cancelled;
        const BatchCallback& _onBatch;
        std::size_t _batchSize;
        int _batchIntervalMs;
        ScanReport& _report;
        std::vector<AssetEntry> _pending;
        QElapsedTimer _sinceFlush;
    };

    // The preferred top file of a component folder named `name`, or a null QFileInfo.
    QFileInfo
    componentTopFile(const QString& absDir,
                     const QString& name,
                     const QSet<QString>& names)
    {
        if (name.isEmpty()) {
            return QFileInfo();
        }
        const QDir dir(absDir);
        for (const char* extension : { ".usd", ".usda", ".usdc" }) {
            const QString fileName = name + QString::fromLatin1(extension);
            if (!names.contains(fileName)) {
                continue;
            }
            const QFileInfo top(dir.filePath(fileName));
            if (top.isFile()) {
                return top;
            }
        }

        return QFileInfo();
    }

    struct PendingDir {
        QString absPath;
        QString relPath;
    };

} // anon namespace

QStringList
canonicalRoots(const QStringList& roots)
{
    QStringList result;
    for (const QString& raw : roots) {
        QString path = raw.trimmed();
        if (path.isEmpty()) {
            continue;
        }
        if ((path == QLatin1String("~")) || path.startsWith(QLatin1String("~/"))) {
            path = QDir::homePath() + path.mid(1);
        }
        const QFileInfo info(path);
        QString canonical = info.canonicalFilePath();
        if (canonical.isEmpty()) {
            canonical = QDir::cleanPath(info.absoluteFilePath());
        }
        if (!result.contains(canonical)) {
            result.push_back(canonical);
        }
    }

    return result;
}

QStringList
nestedRoots(const QString& root,
            const QStringList& roots)
{
    const QString prefix = root.endsWith(kSeparator) ? root : root + kSeparator;
    QStringList nested;
    for (const QString& other : roots) {
        if ((other != root) && other.startsWith(prefix)) {
            nested.push_back(other);
        }
    }

    return nested;
}

ScanReport
scanRoot(const QString& root,
         const QStringList& skipRoots,
         const std::atomic<bool>& cancelled,
         const BatchCallback& onBatch,
         std::size_t batchSize,
         int batchIntervalMs)
{
    ScanReport report;
    const QFileInfo rootInfo(root);
    if (!rootInfo.exists() || !rootInfo.isDir()) {
        report.rootMissing = true;
        report.errors.push_back(translated("The folder %1 does not exist.").arg(root));

        return report;
    }
    if (!canList(rootInfo)) {
        report.rootUnreadable = true;
        report.errors.push_back(translated("The folder %1 cannot be read.").arg(root));

        return report;
    }

    QSet<QString> skip;
    for (const QString& other : skipRoots) {
        const QString canonical = QFileInfo(other).canonicalFilePath();
        skip.insert(canonical.isEmpty() ? QDir::cleanPath(other) : canonical);
    }

    Walker walker(root, cancelled, onBatch, batchSize, batchIntervalMs, report);
    QSet<QString> visited;
    std::vector<PendingDir> stack;
    stack.push_back(PendingDir { rootInfo.absoluteFilePath(), QString() });
    bool isRoot = true;
    while (!stack.empty()) {
        if (cancelled.load()) {
            report.cancelled = true;

            return report;
        }
        const PendingDir current = stack.back();
        stack.pop_back();

        const QFileInfo dirInfo(current.absPath);
        const QString canonical = dirInfo.canonicalFilePath();
        if (canonical.isEmpty() || visited.contains(canonical)) {
            continue;
        }
        visited.insert(canonical);
        if (!isRoot && skip.contains(canonical)) {
            continue;
        }
        isRoot = false;
        if (!canList(dirInfo)) {
            walker.reportUnreadable(current.absPath);
            continue;
        }
        ++report.dirsVisited;

        const QFileInfoList listing = QDir(current.absPath).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name);
        QSet<QString> names;
        for (const QFileInfo& entry : listing) {
            names.insert(entry.fileName());
        }

        const QString name = current.relPath.isEmpty() ? QFileInfo(root).fileName() : dirInfo.fileName();
        const QFileInfo topFile = componentTopFile(current.absPath, name, names);
        if (!topFile.filePath().isEmpty()) {
            if (!walker.scanComponent(current.absPath, current.relPath, name, topFile, names)) {
                report.cancelled = true;

                return report;
            }
            continue;
        }

        QFileInfoList files;
        std::vector<PendingDir> subdirs;
        for (const QFileInfo& entry : listing) {
            if (entry.isDir()) {
                subdirs.push_back(PendingDir { entry.absoluteFilePath(), joinRel(current.relPath, entry.fileName()) });
            } else if (entry.isFile()) {
                files.push_back(entry);
            }
        }
        if (!walker.scanPlainFiles(current.absPath, current.relPath, files, names)) {
            report.cancelled = true;

            return report;
        }
        // Pushed in reverse so the stack pops them in name order.
        for (auto it = subdirs.rbegin(); it != subdirs.rend(); ++it) {
            stack.push_back(std::move(*it));
        }
    }

    if (cancelled.load()) {
        report.cancelled = true;

        return report;
    }
    walker.flush();
    if (cancelled.load()) {
        report.cancelled = true;
    }
    if (!report.unreadableDirs.isEmpty()) {
        report.errors.push_back(QCoreApplication::translate("AssetGalleryScan", "%n folder(s) could not be read.", nullptr, static_cast<int>(report.unreadableDirs.size())));
    }

    return report;
} // scanRoot

QString
fileKnobValue(const std::map<std::string, std::string>& pathVariables,
              const QString& absPath)
{
    const QString cleaned = QDir::cleanPath(absPath);
    const QString canonical = QFileInfo(cleaned).canonicalFilePath();
    const QString path = canonical.isEmpty() ? cleaned : canonical;
    QString bestName;
    QString bestFolder;
    for (const auto& variable : pathVariables) {
        if (variable.second.empty()) {
            continue;
        }
        const QString spelled = QDir::cleanPath(QString::fromStdString(variable.second));
        const QString canonicalFolder = QFileInfo(spelled).canonicalFilePath();
        const QString folder = canonicalFolder.isEmpty() ? spelled : canonicalFolder;
        const bool holds = (path == folder) || path.startsWith(folder.endsWith(kSeparator) ? folder : folder + kSeparator);
        if (holds && (folder.size() > bestFolder.size())) {
            bestName = QString::fromStdString(variable.first);
            bestFolder = folder;
        }
    }
    if (bestName.isEmpty()) {
        return cleaned;
    }
    QString rest = path.mid(bestFolder.size());
    if (!rest.isEmpty() && !rest.startsWith(kSeparator)) {
        rest.prepend(kSeparator);
    }

    return QLatin1Char('[') + bestName + QLatin1Char(']') + rest;
}

QString
fileKnobValue(const ProjectPtr& project,
              const QString& absPath)
{
    std::map<std::string, std::string> pathVariables;
    if (project) {
        project->getPathVariableTargets(pathVariables);
    }

    return fileKnobValue(pathVariables, absPath);
}

QString
nodeNameForAsset(const QString& name)
{
    static const char* const keywords[] = {
        "False", "None", "True", "and", "as", "assert", "async", "await", "break", "class", "continue",
        "def", "del", "elif", "else", "except", "finally", "for", "from", "global", "if", "import", "in",
        "is", "lambda", "nonlocal", "not", "or", "pass", "raise", "return", "try", "while", "with", "yield"
    };

    QString out;
    bool separate = false;
    for (const QChar c : name.normalized(QString::NormalizationForm_KD)) {
        if (c.category() == QChar::Mark_NonSpacing) {
            continue;
        }
        const char16_t u = c.unicode();
        const bool letter = ((u >= u'a') && (u <= u'z')) || ((u >= u'A') && (u <= u'Z'));
        const bool digit = (u >= u'0') && (u <= u'9');
        if (!letter && !digit) {
            separate = true;
            continue;
        }
        if (out.isEmpty() && digit) {
            out += QLatin1Char('p');
        } else if (separate && !out.isEmpty()) {
            out += QLatin1Char('_');
        }
        separate = false;
        out += c;
    }
    if (out.isEmpty()) {
        return QStringLiteral("Asset");
    }
    for (const char* keyword : keywords) {
        if (out == QLatin1String(keyword)) {
            return out + QLatin1Char('_');
        }
    }

    return out;
}

} // namespace AssetGalleryScan

NATRON_NAMESPACE_EXIT
