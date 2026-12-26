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

#ifndef Gui_PhotoLibraryTileDelegate_h
#define Gui_PhotoLibraryTileDelegate_h

#include "Global/Macros.h"

#include <QtCore/QRect>
#include <QtCore/QSize>
#include <QtGui/QColor>
#include <QtWidgets/QStyledItemDelegate>

NATRON_NAMESPACE_ENTER

/**
 * @brief Draws one tile of the Library grid from PhotoLibraryModel's roles: the thumbnail, the
 * file name (the take name on a take row), the rating as stars, the pick or reject flag, the
 * colour label, a greyed tile with a "Missing" mark for a missing file, an orange badge when the
 * sidecar is newer and a take count badge on an image that has takes. Every tile has the same
 * size, a square of tileSize() plus a footer.
 **/
class PhotoLibraryTileDelegate : public QStyledItemDelegate {
public:
    explicit PhotoLibraryTileDelegate(QObject* parent = nullptr);

    /// The side of the thumbnail square in pixels.
    void setTileSize(int size) { _tileSize = size; }
    int tileSize() const { return _tileSize; }

    /// The colour drawn for a PhotoColorLabel value; invalid for no label.
    static QColor labelColor(int label);

    /// Where the take count badge of an image tile sits inside the tile's item rectangle.
    QRectF takeBadgeRect(const QRect& itemRect) const;

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;

private:
    int _tileSize = 160;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_PhotoLibraryTileDelegate_h
