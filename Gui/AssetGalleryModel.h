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

#ifndef Gui_AssetGalleryModel_h
#define Gui_AssetGalleryModel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <map>
#include <vector>

#include <QtCore/QAbstractListModel>
#include <QtCore/QHash>
#include <QtCore/QSet>
#include <QtCore/QSortFilterProxyModel>
#include <QtCore/QStringList>
#include <QtCore/QTimer>
#include <QtGui/QPixmap>

#include "Engine/AssetGalleryScan.h"
#include "Engine/AssetGallerySidecar.h"

class QMimeData;

NATRON_NAMESPACE_ENTER
class AssetGalleryThumbnails;
NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_ENTER

/**
 * @brief The assets found under the Asset Gallery roots, one row each, with the tags and stars of
 * their root's sidecar.
 *
 * Rows are keyed on their absolute path. A rescan of a root goes between beginRescan() and
 * endRescan(): the batches in between insert new rows and update changed ones in place, and
 * endRescan() removes the rows of that root no batch named, so unchanged rows (and the selection
 * and scroll position on them) survive a refresh.
 */
class AssetGalleryModel
    : public QAbstractListModel {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    enum RoleEnum {
        eRoleName = Qt::UserRole + 1,
        // An AssetGalleryScan::AssetKind as an int.
        eRoleKind,
        eRoleRelPath,
        eRoleAbsPath,
        eRoleTags,
        eRoleStar,
        eRoleThumbnailPath,
        eRoleMtime,
        // The index of the row's root in roots().
        eRoleRootIndex,
        eRoleRoot,
        eRoleVariant,
        eRoleSize,
        eRoleComponentRelPath,
        // An AssetGalleryThumbnails::StateEnum as an int: whether Qt::DecorationRole is the
        // thumbnail (eStateReady), a broken placeholder (eStateBroken) or a placeholder still
        // waiting for it (eStateLoading). Reading it never requests a decode, so it shows what the
        // view's own requests achieved.
        eRoleThumbnailState
    };

    explicit AssetGalleryModel(QObject* parent = nullptr);

    ~AssetGalleryModel() override;

    static QString assetsMimeType();

    // The absolute paths a drag from this model carries, in order.
    static QStringList pathsFromMimeData(const QMimeData* mime);

    static QString kindLabel(AssetGalleryScan::AssetKind kind);

    // Drops the rows and sidecars of roots no longer listed; the order sets eRoleRootIndex.
    void setRoots(const QStringList& roots);

    const QStringList& roots() const;

    // Inserts the entries not listed yet and updates those whose mtime, size or thumbnail changed.
    // Entries of a root not in roots() are ignored.
    void addBatch(std::vector<AssetGalleryScan::AssetEntry>&& batch);

    void beginRescan(const QString& root);

    void endRescan(const QString& root);

    // beginRescan(root), addBatch(entries), endRescan(root).
    void applyRescan(const QString& root,
                     std::vector<AssetGalleryScan::AssetEntry>&& entries);

    void setSidecar(const QString& root,
                    const AssetGallerySidecar::LoadResult& sidecar);

    // False when the root's sidecar is malformed or of an unknown format, so it is never written.
    bool isSidecarEditable(const QString& root) const;

    // Every tag the sidecars of the listed roots name, sorted.
    QStringList allTags() const;

    const AssetGalleryScan::AssetEntry& entryAt(int row) const;

    QString absPathAt(int row) const;

    // The key the row's tags and star are stored under: a variant layer shares its component's.
    QString sidecarKeyAt(int row) const;

    bool starAt(int row) const;

    QStringList tagsAt(int row) const;

    int rootIndexAt(int row) const;

    // The decoration buckets follow the icon size, and a changed size drops the queued decodes.
    void setThumbnailSize(int iconSize);

    int thumbnailBucket() const;

    // Drops the queued decodes: the rows to show changed (scrolled, resized, refiltered). Shortly
    // after the last call, the rows whose decode was dropped get a dataChanged for their
    // decoration, so a view asks again for those it still shows and ignores the others.
    void invalidateThumbnailRequests();

    // How long after the last invalidation the dropped rows are announced.
    static constexpr int kRerequestDelayMs = 40;

    AssetGalleryThumbnails* thumbnails() const;

    // -1 when no row has that absolute path.
    int rowOfPath(const QString& absPath) const;

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;
    QStringList mimeTypes() const override;
    QMimeData* mimeData(const QModelIndexList& indexes) const override;
    Qt::DropActions supportedDragActions() const override;
    QHash<int, QByteArray> roleNames() const override;

Q_SIGNALS:

    void tagsChanged();

private:
    struct Row {
        AssetGalleryScan::AssetEntry entry;
        QString absPath;
        bool seen = true;
    };

    struct Sidecar {
        AssetGallerySidecar::AssetTagsMap assets;
        QString error;
        bool editable = true;
    };

    const AssetGallerySidecar::AssetTags* tagsOf(int row) const;
    void onThumbnailsLoaded(const QStringList& requesters);

    struct Thumbnail {
        int state = 0;
        QPixmap pixmap;
    };

    Thumbnail thumbnailOf(int row) const;
    int thumbnailStateOf(int row) const;
    void dropThumbnailRequests();
    void announceDroppedThumbnails();
    void removeRowsWhere(const std::function<bool(const Row&)>& remove);
    void rebuildIndex();

    std::vector<Row> _rows;
    QHash<QString, int> _rowOfPath;
    QStringList _roots;
    std::map<QString, Sidecar> _sidecars;
    AssetGalleryThumbnails* _thumbnails = nullptr;
    int _thumbnailBucket = 128;
    QSet<QString> _droppedRequesters;
    QTimer _rerequestTimer;
};

/**
 * @brief What the Asset Gallery shows of its model: search words (all must match the name, relative
 * path or tags, case-insensitively), starred only, required tags, kinds and one root; sorted by name.
 */
class AssetGalleryFilter
    : public QSortFilterProxyModel {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    enum KindFlagEnum {
        eKindComponents = 0x1,
        eKindFiles = 0x2,
        eKindVariantLayers = 0x4,
        eKindDefault = eKindComponents | eKindFiles
    };

    explicit AssetGalleryFilter(QObject* parent = nullptr);

    ~AssetGalleryFilter() override;

    void setGalleryModel(AssetGalleryModel* model);

    AssetGalleryModel* galleryModel() const;

    void setSearchText(const QString& text);

    QString searchText() const;

    void setStarredOnly(bool starredOnly);

    bool isStarredOnly() const;

    void setRequiredTags(const QStringList& tags);

    QStringList requiredTags() const;

    void setKinds(int kinds);

    int kinds() const;

    // -1 shows every root.
    void setRootIndex(int rootIndex);

    int rootIndex() const;

    // How many times filterAcceptsRow ran since the last reset.
    quint64 filterCalls() const;

    void resetFilterCalls();

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex& sourceParent) const override;
    bool lessThan(const QModelIndex& left, const QModelIndex& right) const override;

private:
    void refilter();

    AssetGalleryModel* _model = nullptr;
    QString _searchText;
    QStringList _words;
    bool _starredOnly = false;
    QStringList _requiredTags;
    int _kinds = eKindDefault;
    int _rootIndex = -1;
    mutable quint64 _filterCalls = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_AssetGalleryModel_h
