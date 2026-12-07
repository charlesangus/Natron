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

#include "Gui/AssetGalleryModel.h"

#include "Gui/AssetGalleryThumbnails.h"

#include <algorithm>
#include <set>
#include <utility>

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QLocale>
#include <QtCore/QMimeData>
#include <QtCore/QSet>
#include <QtCore/QUrl>

NATRON_NAMESPACE_ENTER

using AssetGalleryScan::AssetEntry;
using AssetGalleryScan::AssetKind;

namespace {

bool
sameListing(const AssetEntry& a,
            const AssetEntry& b)
{
    return (a.mtime == b.mtime) && (a.thumbnailMtime == b.thumbnailMtime) && (a.size == b.size) && (a.thumbnailPath == b.thumbnailPath) && (a.name == b.name)
        && (a.kind == b.kind) && (a.componentRelPath == b.componentRelPath) && (a.variant == b.variant);
}

QString
joinPath(const QString& root,
         const QString& relPath)
{
    return QDir(root).filePath(relPath);
}

} // anon namespace

AssetGalleryModel::AssetGalleryModel(QObject* parent)
    : QAbstractListModel(parent)
{
    _thumbnails = new AssetGalleryThumbnails(this);
    connect(_thumbnails, &AssetGalleryThumbnails::loaded, this, &AssetGalleryModel::onThumbnailsLoaded);
    _rerequestTimer.setSingleShot(true);
    _rerequestTimer.setInterval(kRerequestDelayMs);
    connect(&_rerequestTimer, &QTimer::timeout, this, &AssetGalleryModel::announceDroppedThumbnails);
}

AssetGalleryModel::~AssetGalleryModel()
{
}

QString
AssetGalleryModel::assetsMimeType()
{
    return QString::fromUtf8("application/x-natron-asset-paths");
}

QStringList
AssetGalleryModel::pathsFromMimeData(const QMimeData* mime)
{
    QStringList paths;
    if (!mime || !mime->hasFormat(assetsMimeType())) {
        return paths;
    }
    const QStringList lines = QString::fromUtf8(mime->data(assetsMimeType())).split(QLatin1Char('\n'));
    for (const QString& line : lines) {
        if (!line.isEmpty()) {
            paths.push_back(line);
        }
    }

    return paths;
}

QString
AssetGalleryModel::kindLabel(AssetKind kind)
{
    switch (kind) {
    case AssetKind::Component:
        return tr("Component");
    case AssetKind::File:
        return tr("File");
    case AssetKind::VariantLayer:
        return tr("Variant Layer");
    }

    return QString();
}

void
AssetGalleryModel::setRoots(const QStringList& roots)
{
    if (roots == _roots) {
        return;
    }
    removeRowsWhere([&roots](const Row& row) { return !roots.contains(row.entry.root); });
    for (auto it = _sidecars.begin(); it != _sidecars.end();) {
        if (roots.contains(it->first)) {
            ++it;
        } else {
            it = _sidecars.erase(it);
        }
    }
    _roots = roots;
    if (!_rows.empty()) {
        Q_EMIT dataChanged(index(0, 0), index(int(_rows.size()) - 1, 0), { eRoleRootIndex });
    }
    Q_EMIT tagsChanged();
}

const QStringList&
AssetGalleryModel::roots() const
{
    return _roots;
}

void
AssetGalleryModel::addBatch(std::vector<AssetEntry>&& batch)
{
    std::vector<Row> added;
    QSet<QString> addedPaths;
    for (AssetEntry& entry : batch) {
        if (!_roots.contains(entry.root)) {
            continue;
        }
        Row row;
        row.absPath = joinPath(entry.root, entry.relPath);
        const auto found = _rowOfPath.constFind(row.absPath);
        if (found != _rowOfPath.constEnd()) {
            Row& existing = _rows[found.value()];
            existing.seen = true;
            if (!sameListing(existing.entry, entry)) {
                existing.entry = std::move(entry);
                const QModelIndex changed = index(found.value(), 0);
                Q_EMIT dataChanged(changed, changed);
            }
            continue;
        }
        if (addedPaths.contains(row.absPath)) {
            continue;
        }
        addedPaths.insert(row.absPath);
        row.entry = std::move(entry);
        added.push_back(std::move(row));
    }
    if (added.empty()) {
        return;
    }
    const int first = int(_rows.size());
    beginInsertRows(QModelIndex(), first, first + int(added.size()) - 1);
    for (Row& row : added) {
        _rowOfPath.insert(row.absPath, int(_rows.size()));
        _rows.push_back(std::move(row));
    }
    endInsertRows();
}

void
AssetGalleryModel::beginRescan(const QString& root)
{
    for (Row& row : _rows) {
        if (row.entry.root == root) {
            row.seen = false;
        }
    }
}

void
AssetGalleryModel::endRescan(const QString& root)
{
    removeRowsWhere([&root](const Row& row) { return !row.seen && (row.entry.root == root); });
}

void
AssetGalleryModel::applyRescan(const QString& root,
                               std::vector<AssetEntry>&& entries)
{
    beginRescan(root);
    addBatch(std::move(entries));
    endRescan(root);
}

void
AssetGalleryModel::setSidecar(const QString& root,
                              const AssetGallerySidecar::LoadResult& sidecar)
{
    if (!_roots.contains(root)) {
        return;
    }
    Sidecar& stored = _sidecars[root];
    stored.assets = sidecar.assets;
    stored.error = sidecar.error;
    stored.editable = sidecar.editable;
    int first = -1;
    int last = -1;
    for (int i = 0; i < int(_rows.size()); ++i) {
        if (_rows[i].entry.root == root) {
            if (first < 0) {
                first = i;
            }
            last = i;
        }
    }
    if (first >= 0) {
        Q_EMIT dataChanged(index(first, 0), index(last, 0), { eRoleStar, eRoleTags, Qt::ToolTipRole });
    }
    Q_EMIT tagsChanged();
}

bool
AssetGalleryModel::isSidecarEditable(const QString& root) const
{
    const auto found = _sidecars.find(root);

    return (found == _sidecars.end()) || found->second.editable;
}

QStringList
AssetGalleryModel::allTags() const
{
    std::set<QString> tags;
    for (const auto& sidecar : _sidecars) {
        for (const auto& asset : sidecar.second.assets) {
            for (const QString& tag : asset.second.tags) {
                tags.insert(tag);
            }
        }
    }
    QStringList sorted;
    for (const QString& tag : tags) {
        sorted.push_back(tag);
    }
    std::sort(sorted.begin(), sorted.end(), [](const QString& a, const QString& b) {
        const int folded = QString::compare(a, b, Qt::CaseInsensitive);

        return (folded != 0) ? (folded < 0) : (a < b);
    });

    return sorted;
}

const AssetEntry&
AssetGalleryModel::entryAt(int row) const
{
    return _rows[row].entry;
}

QString
AssetGalleryModel::absPathAt(int row) const
{
    return _rows[row].absPath;
}

QString
AssetGalleryModel::sidecarKeyAt(int row) const
{
    const AssetEntry& entry = _rows[row].entry;

    return entry.componentRelPath.isEmpty() ? entry.relPath : entry.componentRelPath;
}

const AssetGallerySidecar::AssetTags*
AssetGalleryModel::tagsOf(int row) const
{
    const auto sidecar = _sidecars.find(_rows[row].entry.root);
    if (sidecar == _sidecars.end()) {
        return nullptr;
    }
    const auto found = sidecar->second.assets.find(sidecarKeyAt(row));

    return (found == sidecar->second.assets.end()) ? nullptr : &found->second;
}

bool
AssetGalleryModel::starAt(int row) const
{
    const AssetGallerySidecar::AssetTags* tags = tagsOf(row);

    return tags && tags->star;
}

QStringList
AssetGalleryModel::tagsAt(int row) const
{
    const AssetGallerySidecar::AssetTags* tags = tagsOf(row);

    return tags ? tags->tags : QStringList();
}

int
AssetGalleryModel::rootIndexAt(int row) const
{
    return int(_roots.indexOf(_rows[row].entry.root));
}

int
AssetGalleryModel::rowOfPath(const QString& absPath) const
{
    return _rowOfPath.value(absPath, -1);
}

AssetGalleryThumbnails*
AssetGalleryModel::thumbnails() const
{
    return _thumbnails;
}

void
AssetGalleryModel::setThumbnailSize(int iconSize)
{
    const int bucket = AssetGalleryThumbnails::bucketFor(iconSize);
    if (bucket == _thumbnailBucket) {
        return;
    }
    _thumbnailBucket = bucket;
    dropThumbnailRequests();
}

int
AssetGalleryModel::thumbnailBucket() const
{
    return _thumbnailBucket;
}

void
AssetGalleryModel::invalidateThumbnailRequests()
{
    dropThumbnailRequests();
}

void
AssetGalleryModel::dropThumbnailRequests()
{
    const QStringList dropped = _thumbnails->bumpGeneration();
    for (const QString& requester : dropped) {
        _droppedRequesters.insert(requester);
    }
    if (!_droppedRequesters.isEmpty()) {
        _rerequestTimer.start();
    }
}

// A view repaints only what scrolled into view, so rows that stayed visible while their decode was
// dropped would keep the loading placeholder; announcing them makes the view repaint, and so
// request again, just the ones it still shows.
void
AssetGalleryModel::announceDroppedThumbnails()
{
    const QSet<QString> dropped = std::move(_droppedRequesters);
    _droppedRequesters.clear();
    for (const QString& path : dropped) {
        const int row = rowOfPath(path);
        if (row >= 0) {
            const QModelIndex changed = index(row, 0);
            Q_EMIT dataChanged(changed, changed, { Qt::DecorationRole, eRoleThumbnailState });
        }
    }
}

AssetGalleryModel::Thumbnail
AssetGalleryModel::thumbnailOf(int row) const
{
    const Row& r = _rows[row];
    const AssetEntry& entry = r.entry;
    AssetGalleryThumbnails::PlaceholderEnum kind = AssetGalleryThumbnails::ePlaceholderComponent;
    if (entry.kind == AssetKind::File) {
        kind = r.absPath.endsWith(QStringLiteral(".usdz"), Qt::CaseInsensitive) ? AssetGalleryThumbnails::ePlaceholderUsdz : AssetGalleryThumbnails::ePlaceholderUsd;
    }
    Thumbnail result;
    result.state = AssetGalleryThumbnails::eStateLoading;
    if (!entry.thumbnailPath.isEmpty()) {
        const AssetGalleryThumbnails::Lookup lookup = _thumbnails->request(entry.thumbnailPath, entry.thumbnailMtime, _thumbnailBucket, r.absPath);
        result.state = lookup.state;
        if (lookup.state == AssetGalleryThumbnails::eStateReady) {
            result.pixmap = lookup.pixmap;

            return result;
        }
        if (lookup.state == AssetGalleryThumbnails::eStateBroken) {
            kind = AssetGalleryThumbnails::ePlaceholderBroken;
        }
    }
    result.pixmap = _thumbnails->placeholder(kind, _thumbnailBucket);

    return result;
}

int
AssetGalleryModel::thumbnailStateOf(int row) const
{
    const AssetEntry& entry = _rows[row].entry;
    if (entry.thumbnailPath.isEmpty()) {
        return AssetGalleryThumbnails::eStateLoading;
    }

    return _thumbnails->peek(entry.thumbnailPath, entry.thumbnailMtime, _thumbnailBucket).state;
}

void
AssetGalleryModel::onThumbnailsLoaded(const QStringList& requesters)
{
    for (const QString& path : requesters) {
        const int row = rowOfPath(path);
        if (row >= 0) {
            const QModelIndex changed = index(row, 0);
            Q_EMIT dataChanged(changed, changed, { Qt::DecorationRole, Qt::ToolTipRole, eRoleThumbnailState });
        }
    }
}

int
AssetGalleryModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : int(_rows.size());
}

QVariant
AssetGalleryModel::data(const QModelIndex& index,
                        int role) const
{
    if (!index.isValid() || (index.row() < 0) || (index.row() >= int(_rows.size()))) {
        return QVariant();
    }
    const int row = index.row();
    const AssetEntry& entry = _rows[row].entry;
    switch (role) {
    case Qt::DisplayRole:
    case eRoleName:
        return entry.name;
    case Qt::ToolTipRole: {
        const QLocale locale;
        QStringList lines;
        lines.push_back(_rows[row].absPath);
        lines.push_back(tr("Kind: %1").arg(kindLabel(entry.kind)));
        lines.push_back(tr("Size: %1").arg(locale.formattedDataSize(entry.size)));
        lines.push_back(tr("Modified: %1").arg(locale.toString(QDateTime::fromMSecsSinceEpoch(entry.mtime), QLocale::ShortFormat)));
        const QStringList tags = tagsAt(row);
        if (!tags.isEmpty()) {
            lines.push_back(tr("Tags: %1").arg(tags.join(QString::fromUtf8(", "))));
        }
        if (!entry.thumbnailPath.isEmpty()) {
            const AssetGalleryThumbnails::Lookup thumbnail = _thumbnails->peek(entry.thumbnailPath, entry.thumbnailMtime, _thumbnailBucket);
            if (thumbnail.state == AssetGalleryThumbnails::eStateBroken) {
                lines.push_back(tr("Thumbnail unreadable: %1").arg(thumbnail.error));
            }
        }

        return lines.join(QLatin1Char('\n'));
    }
    case eRoleKind:
        return int(entry.kind);
    case eRoleRelPath:
        return entry.relPath;
    case eRoleAbsPath:
        return _rows[row].absPath;
    case eRoleTags:
        return tagsAt(row);
    case eRoleStar:
        return starAt(row);
    case eRoleThumbnailPath:
        return entry.thumbnailPath;
    case eRoleMtime:
        return entry.mtime;
    case eRoleRootIndex:
        return rootIndexAt(row);
    case eRoleRoot:
        return entry.root;
    case eRoleVariant:
        return entry.variant;
    case eRoleSize:
        return entry.size;
    case eRoleComponentRelPath:
        return entry.componentRelPath;
    case Qt::DecorationRole:
        return thumbnailOf(row).pixmap;
    case eRoleThumbnailState:
        return thumbnailStateOf(row);
    default:
        return QVariant();
    }
}

Qt::ItemFlags
AssetGalleryModel::flags(const QModelIndex& index) const
{
    if (!index.isValid()) {
        return Qt::NoItemFlags;
    }

    return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled | Qt::ItemNeverHasChildren;
}

QStringList
AssetGalleryModel::mimeTypes() const
{
    return QStringList() << assetsMimeType() << QString::fromUtf8("text/uri-list");
}

QMimeData*
AssetGalleryModel::mimeData(const QModelIndexList& indexes) const
{
    std::vector<int> rows;
    for (const QModelIndex& index : indexes) {
        if (index.isValid() && (index.model() == this) && (index.row() < int(_rows.size()))) {
            rows.push_back(index.row());
        }
    }
    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    if (rows.empty()) {
        return nullptr;
    }
    QStringList paths;
    QList<QUrl> urls;
    for (int row : rows) {
        paths.push_back(_rows[row].absPath);
        urls.push_back(QUrl::fromLocalFile(_rows[row].absPath));
    }
    QMimeData* mime = new QMimeData;
    mime->setData(assetsMimeType(), paths.join(QLatin1Char('\n')).toUtf8());
    mime->setUrls(urls);

    return mime;
}

Qt::DropActions
AssetGalleryModel::supportedDragActions() const
{
    return Qt::CopyAction;
}

QHash<int, QByteArray>
AssetGalleryModel::roleNames() const
{
    QHash<int, QByteArray> names = QAbstractListModel::roleNames();
    names.insert(eRoleName, "name");
    names.insert(eRoleKind, "kind");
    names.insert(eRoleRelPath, "relPath");
    names.insert(eRoleAbsPath, "absPath");
    names.insert(eRoleTags, "tags");
    names.insert(eRoleStar, "star");
    names.insert(eRoleThumbnailPath, "thumbnailPath");
    names.insert(eRoleMtime, "mtime");
    names.insert(eRoleRootIndex, "rootIndex");
    names.insert(eRoleRoot, "root");
    names.insert(eRoleVariant, "variant");
    names.insert(eRoleSize, "size");
    names.insert(eRoleComponentRelPath, "componentRelPath");
    names.insert(eRoleThumbnailState, "thumbnailState");

    return names;
}

void
AssetGalleryModel::removeRowsWhere(const std::function<bool(const Row&)>& remove)
{
    bool removed = false;
    int last = int(_rows.size()) - 1;
    while (last >= 0) {
        if (!remove(_rows[last])) {
            --last;
            continue;
        }
        int first = last;
        while ((first > 0) && remove(_rows[first - 1])) {
            --first;
        }
        beginRemoveRows(QModelIndex(), first, last);
        _rows.erase(_rows.begin() + first, _rows.begin() + last + 1);
        endRemoveRows();
        removed = true;
        last = first - 1;
    }
    if (removed) {
        rebuildIndex();
    }
}

void
AssetGalleryModel::rebuildIndex()
{
    _rowOfPath.clear();
    _rowOfPath.reserve(int(_rows.size()));
    for (int i = 0; i < int(_rows.size()); ++i) {
        _rowOfPath.insert(_rows[i].absPath, i);
    }
}

AssetGalleryFilter::AssetGalleryFilter(QObject* parent)
    : QSortFilterProxyModel(parent)
{
    setDynamicSortFilter(true);
    setSortCaseSensitivity(Qt::CaseInsensitive);
}

AssetGalleryFilter::~AssetGalleryFilter()
{
}

void
AssetGalleryFilter::setGalleryModel(AssetGalleryModel* model)
{
    _model = model;
    setSourceModel(model);
    sort(0);
}

AssetGalleryModel*
AssetGalleryFilter::galleryModel() const
{
    return _model;
}

void
AssetGalleryFilter::setSearchText(const QString& text)
{
    if (text == _searchText) {
        return;
    }
    _searchText = text;
    QStringList words;
    for (const QString& word : text.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        const QString trimmed = word.trimmed();
        if (!trimmed.isEmpty()) {
            words.push_back(trimmed.toCaseFolded());
        }
    }
    if (words == _words) {
        return;
    }
    _words = words;
    refilter();
}

QString
AssetGalleryFilter::searchText() const
{
    return _searchText;
}

void
AssetGalleryFilter::setStarredOnly(bool starredOnly)
{
    if (starredOnly == _starredOnly) {
        return;
    }
    _starredOnly = starredOnly;
    refilter();
}

bool
AssetGalleryFilter::isStarredOnly() const
{
    return _starredOnly;
}

void
AssetGalleryFilter::setRequiredTags(const QStringList& tags)
{
    QStringList normalized = AssetGallerySidecar::normalizedTags(tags);
    if (normalized == _requiredTags) {
        return;
    }
    _requiredTags = normalized;
    refilter();
}

QStringList
AssetGalleryFilter::requiredTags() const
{
    return _requiredTags;
}

void
AssetGalleryFilter::setKinds(int kinds)
{
    if (kinds == _kinds) {
        return;
    }
    _kinds = kinds;
    refilter();
}

int
AssetGalleryFilter::kinds() const
{
    return _kinds;
}

void
AssetGalleryFilter::setRootIndex(int rootIndex)
{
    if (rootIndex == _rootIndex) {
        return;
    }
    _rootIndex = rootIndex;
    refilter();
}

int
AssetGalleryFilter::rootIndex() const
{
    return _rootIndex;
}

quint64
AssetGalleryFilter::filterCalls() const
{
    return _filterCalls;
}

void
AssetGalleryFilter::resetFilterCalls()
{
    _filterCalls = 0;
}

void
AssetGalleryFilter::refilter()
{
    invalidateFilter();
}

bool
AssetGalleryFilter::filterAcceptsRow(int sourceRow,
                                     const QModelIndex& sourceParent) const
{
    ++_filterCalls;
    if (!_model || sourceParent.isValid() || (sourceRow < 0) || (sourceRow >= _model->rowCount())) {
        return false;
    }
    const AssetEntry& entry = _model->entryAt(sourceRow);
    int kindFlag = eKindFiles;
    if (entry.kind == AssetKind::Component) {
        kindFlag = eKindComponents;
    } else if (entry.kind == AssetKind::VariantLayer) {
        kindFlag = eKindVariantLayers;
    }
    if (!(_kinds & kindFlag)) {
        return false;
    }
    if ((_rootIndex >= 0) && (_model->rootIndexAt(sourceRow) != _rootIndex)) {
        return false;
    }
    if (_starredOnly && !_model->starAt(sourceRow)) {
        return false;
    }
    if (_words.isEmpty() && _requiredTags.isEmpty()) {
        return true;
    }
    const QStringList tags = _model->tagsAt(sourceRow);
    for (const QString& tag : _requiredTags) {
        if (!tags.contains(tag)) {
            return false;
        }
    }
    if (_words.isEmpty()) {
        return true;
    }
    const QString haystack = (entry.name + QLatin1Char('\n') + entry.relPath + QLatin1Char('\n') + tags.join(QLatin1Char('\n'))).toCaseFolded();
    for (const QString& word : _words) {
        if (!haystack.contains(word)) {
            return false;
        }
    }

    return true;
}

bool
AssetGalleryFilter::lessThan(const QModelIndex& left,
                             const QModelIndex& right) const
{
    if (!_model) {
        return QSortFilterProxyModel::lessThan(left, right);
    }
    const AssetEntry& a = _model->entryAt(left.row());
    const AssetEntry& b = _model->entryAt(right.row());
    const int byName = QString::compare(a.name, b.name, Qt::CaseInsensitive);
    if (byName != 0) {
        return byName < 0;
    }
    const int byPath = QString::compare(a.relPath, b.relPath, Qt::CaseInsensitive);
    if (byPath != 0) {
        return byPath < 0;
    }

    return _model->absPathAt(left.row()) < _model->absPathAt(right.row());
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_AssetGalleryModel.cpp"
