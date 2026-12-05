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

#include "PhotoKeywordTree.h"

#include <QtGui/QDragEnterEvent>
#include <QtGui/QDragMoveEvent>
#include <QtGui/QDropEvent>
#include <QtGui/QStandardItemModel>

NATRON_NAMESPACE_ENTER

namespace {
constexpr int kPathRole = Qt::UserRole + 1;
constexpr int kTotalRole = Qt::UserRole + 2;
constexpr int kShownStateRole = Qt::UserRole + 3;

QString
parentPathOf(const QString& path)
{
    const int cut = path.lastIndexOf(QLatin1Char('|'));
    return cut < 0 ? QString() : path.left(cut);
}

void
appendDescription(const QStandardItem* parent, QStringList* out, bool withState)
{
    for (int r = 0; r < parent->rowCount(); ++r) {
        const QStandardItem* item = parent->child(r);
        const QString path = item->data(kPathRole).toString();
        if (withState) {
            const Qt::CheckState state = static_cast<Qt::CheckState>(item->data(Qt::CheckStateRole).toInt());
            const char* word = state == Qt::Checked ? "checked" : (state == Qt::PartiallyChecked ? "partial" : "unchecked");
            out->push_back(QStringLiteral("%1 %2 %3").arg(QString::fromUtf8(word)).arg(item->data(kTotalRole).toInt()).arg(path));
        } else {
            out->push_back(path);
        }
        appendDescription(item, out, withState);
    }
}

int
totalUnder(const QStandardItem* item)
{
    int n = item->data(kTotalRole).toInt();
    for (int r = 0; r < item->rowCount(); ++r) {
        n += totalUnder(item->child(r));
    }
    return n;
}

const QStandardItem*
findPath(const QStandardItem* parent, const QString& path)
{
    for (int r = 0; r < parent->rowCount(); ++r) {
        const QStandardItem* item = parent->child(r);
        const QString here = item->data(kPathRole).toString();
        if (here == path) {
            return item;
        }
        if (path.startsWith(here + QLatin1Char('|'))) {
            return findPath(item, path);
        }
    }
    return nullptr;
}
} // namespace

PhotoKeywordTree::PhotoKeywordTree(QWidget* parent)
    : QTreeView(parent)
    , _items(new QStandardItemModel(this))
{
    setObjectName(QStringLiteral("photoKeywordTree"));
    setModel(_items);
    setHeaderHidden(true);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setSelectionMode(QAbstractItemView::SingleSelection);
    setDragEnabled(true);
    setAcceptDrops(true);
    setDropIndicatorShown(true);
    setDragDropMode(QAbstractItemView::InternalMove);
    setDefaultDropAction(Qt::MoveAction);
    setContextMenuPolicy(Qt::CustomContextMenu);
    setToolTip(tr("Tick a keyword to add it to the selected images, untick it to remove it. A partly "
                  "ticked keyword is held by some of them. Drag a keyword onto another to move it there."));
    QObject::connect(_items, &QStandardItemModel::itemChanged, this, &PhotoKeywordTree::onItemChanged);
}

PhotoKeywordTree::~PhotoKeywordTree() = default;

void
PhotoKeywordTree::collectExpanded(QStandardItem* parent)
{
    for (int r = 0; r < parent->rowCount(); ++r) {
        QStandardItem* item = parent->child(r);
        if (isExpanded(item->index())) {
            _expanded.insert(item->data(kPathRole).toString());
        } else {
            _expanded.remove(item->data(kPathRole).toString());
        }
        collectExpanded(item);
    }
}

void
PhotoKeywordTree::setKeywords(const std::vector<PhotoCatalog::KeywordRow>& keywords, const std::map<std::int64_t, int>& totals,
                              const std::map<std::int64_t, int>& usage, int selectedCount)
{
    collectExpanded(_items->invisibleRootItem());
    const QString current = currentIndex().data(kPathRole).toString();
    _rebuilding = true;
    _items->clear();
    std::map<std::int64_t, QStandardItem*> byId;
    QSet<QString> held;
    const Qt::ItemFlags baseFlags = Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled;
    // Rows come sorted by path, so a parent always precedes its children.
    for (const PhotoCatalog::KeywordRow& row : keywords) {
        const auto total = totals.find(row.id);
        const auto used = usage.find(row.id);
        const int count = total == totals.end() ? 0 : total->second;
        const int holding = used == usage.end() ? 0 : used->second;
        Qt::CheckState state = Qt::Unchecked;
        if (selectedCount > 0 && holding >= selectedCount) {
            state = Qt::Checked;
        } else if (holding > 0) {
            state = Qt::PartiallyChecked;
        }
        const QString path = QString::fromStdString(row.path);
        QStandardItem* item = new QStandardItem(count > 0 ? tr("%1 (%2)").arg(QString::fromStdString(row.name)).arg(count) : QString::fromStdString(row.name));
        item->setData(path, kPathRole);
        item->setData(count, kTotalRole);
        item->setData(static_cast<int>(state), kShownStateRole);
        item->setFlags(selectedCount > 0 ? (baseFlags | Qt::ItemIsUserCheckable) : baseFlags);
        item->setCheckState(state);
        if (state != Qt::Unchecked) {
            held.insert(path);
        }
        const auto parent = byId.find(row.parentId);
        (parent == byId.end() ? _items->invisibleRootItem() : parent->second)->appendRow(item);
        byId[row.id] = item;
    }
    for (const QString& path : held) {
        if (_shownHeld.contains(path)) {
            continue;
        }
        for (QString up = parentPathOf(path); !up.isEmpty(); up = parentPathOf(up)) {
            _expanded.insert(up);
        }
    }
    _shownHeld = held;
    for (const QString& path : _expanded) {
        const QStandardItem* item = findPath(_items->invisibleRootItem(), path);
        if (item) {
            setExpanded(item->index(), true);
        }
    }
    const QStandardItem* keep = current.isEmpty() ? nullptr : findPath(_items->invisibleRootItem(), current);
    if (keep) {
        setCurrentIndex(keep->index());
    }
    _rebuilding = false;
}

void
PhotoKeywordTree::onItemChanged(QStandardItem* item)
{
    if (_rebuilding) {
        return;
    }
    const Qt::CheckState state = item->checkState();
    if (state == static_cast<Qt::CheckState>(item->data(kShownStateRole).toInt()) || state == Qt::PartiallyChecked) {
        return;
    }
    _rebuilding = true;
    item->setData(static_cast<int>(state), kShownStateRole);
    _rebuilding = false;
    Q_EMIT keywordToggled(item->data(kPathRole).toString(), state == Qt::Checked);
}

QString
PhotoKeywordTree::pathAt(const QPoint& pos) const
{
    return indexAt(pos).data(kPathRole).toString();
}

int
PhotoKeywordTree::imageCountUnder(const QString& path) const
{
    const QStandardItem* item = findPath(_items->invisibleRootItem(), path);
    return item ? totalUnder(item) : 0;
}

QStringList
PhotoKeywordTree::paths() const
{
    QStringList out;
    appendDescription(_items->invisibleRootItem(), &out, false);
    return out;
}

QStringList
PhotoKeywordTree::describe() const
{
    QStringList out;
    appendDescription(_items->invisibleRootItem(), &out, true);
    return out;
}

QString
PhotoKeywordTree::draggedPath() const
{
    const QModelIndexList selected = selectionModel()->selectedIndexes();
    return selected.isEmpty() ? QString() : selected.front().data(kPathRole).toString();
}

void
PhotoKeywordTree::dragEnterEvent(QDragEnterEvent* e)
{
    if (e->source() != this) {
        e->ignore();
        return;
    }
    QTreeView::dragEnterEvent(e);
}

void
PhotoKeywordTree::dragMoveEvent(QDragMoveEvent* e)
{
    if (e->source() != this) {
        e->ignore();
        return;
    }
    QTreeView::dragMoveEvent(e);
    if (!indexAt(e->position().toPoint()).isValid()) {
        e->setDropAction(Qt::MoveAction);
        e->accept();
    }
}

void
PhotoKeywordTree::dropEvent(QDropEvent* e)
{
    if (e->source() != this) {
        e->ignore();
        return;
    }
    const QString from = draggedPath();
    const QModelIndex target = indexAt(e->position().toPoint());
    QString parentPath;
    if (target.isValid()) {
        switch (dropIndicatorPosition()) {
        case QAbstractItemView::OnItem:
            parentPath = target.data(kPathRole).toString();
            break;
        case QAbstractItemView::AboveItem:
        case QAbstractItemView::BelowItem:
            parentPath = parentPathOf(target.data(kPathRole).toString());
            break;
        case QAbstractItemView::OnViewport:
            break;
        }
    }
    // The catalog makes the move and the tree is rebuilt from it, so the view must not move
    // or remove any row itself.
    e->setDropAction(Qt::IgnoreAction);
    e->accept();
    stopAutoScroll();
    setState(QAbstractItemView::NoState);
    viewport()->update();
    if (from.isEmpty() || parentPath == from || parentPath.startsWith(from + QLatin1Char('|')) || parentPath == parentPathOf(from)) {
        return;
    }
    Q_EMIT moveRequested(from, parentPath);
}

NATRON_NAMESPACE_EXIT
