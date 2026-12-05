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

#ifndef Gui_PhotoKeywordTree_h
#define Gui_PhotoKeywordTree_h

#include "Global/Macros.h"

#include <cstdint>
#include <map>
#include <vector>

#include <QtCore/QSet>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtWidgets/QTreeView>

#include "Engine/Photo/PhotoCatalog.h"

class QStandardItem;
class QStandardItemModel;

NATRON_NAMESPACE_ENTER

/**
 * @brief The catalog's keyword hierarchy with a check box per keyword showing whether the
 * selection holds it: checked when every selected image does, partly checked when some do,
 * unchecked when none does. Each keyword also shows how many images in the catalog hold it.
 *
 * The tree only shows what setKeywords() was given and reports what the user does; the owner
 * makes the catalog edits and calls setKeywords() again once they land. Ticking or unticking a
 * keyword asks for it to be added to or removed from the selection; dragging a keyword onto
 * another asks for it to move there (between rows, beside it; on empty space, to the top level).
 * Expanded keywords stay expanded across setKeywords(), and the parents of a keyword the
 * selection holds are expanded the first time it is shown held.
 **/
class PhotoKeywordTree : public QTreeView {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit PhotoKeywordTree(QWidget* parent = nullptr);
    ~PhotoKeywordTree() override;

    /// totals: images holding each keyword id directly; usage: how many of the selectedCount
    /// selected images hold it. With selectedCount 0 the check boxes are disabled.
    void setKeywords(const std::vector<PhotoCatalog::KeywordRow>& keywords, const std::map<std::int64_t, int>& totals,
                     const std::map<std::int64_t, int>& usage, int selectedCount);

    /// The keyword path at a viewport position, empty when there is none.
    QString pathAt(const QPoint& pos) const;

    /// Images holding the keyword at path or one below it, as far as the totals tell: an image
    /// holding two of them counts twice.
    int imageCountUnder(const QString& path) const;

    /// Every keyword path shown, in tree order.
    QStringList paths() const;

    /// One "<checked|partial|unchecked> <catalog count> <path>" per keyword, in tree order.
    QStringList describe() const;

Q_SIGNALS:
    void keywordToggled(const QString& path, bool checked);
    void moveRequested(const QString& path, const QString& newParentPath);

protected:
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dragMoveEvent(QDragMoveEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private:
    void onItemChanged(QStandardItem* item);
    QString draggedPath() const;
    void collectExpanded(QStandardItem* parent);

    QStandardItemModel* _items;
    QSet<QString> _expanded;
    QSet<QString> _shownHeld;
    bool _rebuilding = false;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_PhotoKeywordTree_h
