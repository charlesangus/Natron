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

#ifndef Gui_FlowLayout_h
#define Gui_FlowLayout_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QLayout>
#include <QList>
#include <QMargins>
#include <QRect>
#include <QSize>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

NATRON_NAMESPACE_ENTER

// Lays its items out left to right at their size hints, starting a new row when the next one would
// not fit, and centres each item vertically in its row. An item wider than a row gets one of its own,
// narrowed down to the row's width but no further than its minimum size. The layout's minimum width
// is its widest item's minimum, so a row of controls in it never forces its parent wider than that.
class FlowLayout
    : public QLayout {
public:
    FlowLayout(QWidget* parent,
               int horizontalSpacing,
               int verticalSpacing)
        : QLayout(parent)
        , _items()
        , _hSpacing(horizontalSpacing)
        , _vSpacing(verticalSpacing)
    {
        setContentsMargins(0, 0, 0, 0);
    }

    virtual ~FlowLayout() OVERRIDE
    {
        while (QLayoutItem* item = takeAt(0)) {
            delete item;
        }
    }

    virtual void addItem(QLayoutItem* item) OVERRIDE FINAL
    {
        _items.append(item);
    }

    virtual int count() const OVERRIDE FINAL
    {
        return _items.size();
    }

    virtual QLayoutItem* itemAt(int index) const OVERRIDE FINAL
    {
        return ((index >= 0) && (index < _items.size())) ? _items[index] : 0;
    }

    virtual QLayoutItem* takeAt(int index) OVERRIDE FINAL
    {
        return ((index >= 0) && (index < _items.size())) ? _items.takeAt(index) : 0;
    }

    virtual Qt::Orientations expandingDirections() const OVERRIDE FINAL
    {
        return Qt::Orientations();
    }

    virtual bool hasHeightForWidth() const OVERRIDE FINAL
    {
        return true;
    }

    virtual int heightForWidth(int width) const OVERRIDE FINAL
    {
        const QMargins margins = contentsMargins();

        return arrange(QRect(0, 0, width, 0).marginsRemoved(margins), false) + margins.top() + margins.bottom();
    }

    virtual void setGeometry(const QRect& rect) OVERRIDE FINAL
    {
        QLayout::setGeometry(rect);
        arrange(rect.marginsRemoved(contentsMargins()), true);
    }

    virtual QSize sizeHint() const OVERRIDE FINAL
    {
        return minimumSize();
    }

    virtual QSize minimumSize() const OVERRIDE FINAL
    {
        QSize size;
        for (int i = 0; i < _items.size(); ++i) {
            if (!_items[i]->isEmpty()) {
                size = size.expandedTo(QSize(_items[i]->minimumSize().width(), _items[i]->sizeHint().height()));
            }
        }
        const QMargins margins = contentsMargins();

        return size.grownBy(margins);
    }

private:
    static QSize fitted(const QLayoutItem* item,
                        int rowWidth)
    {
        const QSize hint = item->sizeHint();

        return QSize(std::max(item->minimumSize().width(), std::min(hint.width(), rowWidth)), hint.height());
    }

    int arrange(const QRect& rect,
                bool apply) const
    {
        int y = rect.y();
        bool anyRow = false;
        int first = 0;
        while (first < _items.size()) {
            // The items of one row are [first, end).
            int x = rect.x();
            int rowHeight = 0;
            int end = first;
            for (; end < _items.size(); ++end) {
                if (_items[end]->isEmpty()) {
                    continue;
                }
                const QSize hint = fitted(_items[end], rect.width());
                if ((x > rect.x()) && (x + hint.width() > rect.right() + 1)) {
                    break;
                }
                x += hint.width() + _hSpacing;
                rowHeight = std::max(rowHeight, hint.height());
            }
            if (x > rect.x()) {
                if (anyRow) {
                    y += _vSpacing;
                }
                anyRow = true;
                if (apply) {
                    x = rect.x();
                    for (int i = first; i < end; ++i) {
                        if (_items[i]->isEmpty()) {
                            continue;
                        }
                        const QSize hint = fitted(_items[i], rect.width());
                        _items[i]->setGeometry(QRect(QPoint(x, y + (rowHeight - hint.height()) / 2), hint));
                        x += hint.width() + _hSpacing;
                    }
                }
                y += rowHeight;
            }
            first = end;
        }

        return y - rect.y();
    }

    QList<QLayoutItem*> _items;
    int _hSpacing;
    int _vSpacing;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_FlowLayout_h
