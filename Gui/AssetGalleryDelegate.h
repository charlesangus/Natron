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

#ifndef Gui_AssetGalleryDelegate_h
#define Gui_AssetGalleryDelegate_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <QtCore/QRect>
#include <QtWidgets/QStyledItemDelegate>

NATRON_NAMESPACE_ENTER

/**
 * @brief Draws the Asset Gallery's items: in the grid, a thumbnail with the star in its top right
 * corner, a badge on variant layers, the name and a line of tags; in the list, a row of icon, name,
 * kind, tags, relative path and modified date.
 */
class AssetGalleryDelegate
    : public QStyledItemDelegate {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    enum ModeEnum {
        eModeGrid,
        eModeList
    };

    static constexpr int kMinIconSize = 48;
    static constexpr int kMaxIconSize = 512;
    static constexpr int kDefaultIconSize = 128;
    static constexpr int kListIconSize = 32;

    explicit AssetGalleryDelegate(QObject* parent = nullptr);

    ~AssetGalleryDelegate() override;

    void setMode(ModeEnum mode);

    ModeEnum mode() const;

    // Clamped to [kMinIconSize, kMaxIconSize].
    void setIconSize(int size);

    int iconSize() const;

    // The size of a grid cell at the current icon size.
    QSize gridCellSize(const QFontMetrics& metrics) const;

    // Where the star is drawn in an item drawn in rect.
    QRect starRect(const QRect& rect) const;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;

    // Takes a left press on the star, so the item is neither selected nor dragged by it.
    bool editorEvent(QEvent* event, QAbstractItemModel* model, const QStyleOptionViewItem& option, const QModelIndex& index) override;

Q_SIGNALS:

    // The star of `index` was pressed.
    void starClicked(const QModelIndex& index);

private:
    void paintGrid(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const;
    void paintList(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const;

    ModeEnum _mode = eModeGrid;
    int _iconSize = kDefaultIconSize;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_AssetGalleryDelegate_h
