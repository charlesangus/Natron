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

#ifndef Gui_HotboxMenu_h
#define Gui_HotboxMenu_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QColor>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QWidget>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

class QPaintEvent;

NATRON_NAMESPACE_ENTER

/**
 * @brief A pop-up menu of flat label boxes stacked around a titled centre box at the pointer.
 * It takes no input itself: its client feeds it the pointer, asks it to act on the lit box, and
 * hears back through picked() and cancelled(). An entry with children opens a grid of its own
 * around the same centre, titled with that entry's label; a click on the centre box of a nested
 * grid returns to the parent grid, while the pointer merely crossing it does not, since reaching
 * boxes on the far side means passing over it.
 *
 * Boxes are laid out in centred rows above and below the centre box, alternating between the
 * two sides and filling the nearest rows first, with one box each to the left and right of the
 * centre once the nearest rows are full; each row further out sits half a box across from the
 * one before it. The same entry list always lands in the same boxes.
 **/
class HotboxMenu
    : public QWidget {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON
    Q_PROPERTY(QStringList entries READ getEntryLabels)
    Q_PROPERTY(QVariantList entryRects READ getEntryRects)
    Q_PROPERTY(int litIndex READ getLitIndex)
    Q_PROPERTY(QString litLabel READ getLitLabel)
    Q_PROPERTY(int currentIndex READ getMarkedIndex)
    Q_PROPERTY(int depth READ getDepth)
    Q_PROPERTY(QStringList path READ getPathLabels)
    Q_PROPERTY(QString title READ getTitle)
    Q_PROPERTY(QPoint ringCentre READ getCentre)
    Q_PROPERTY(QRect centreRect READ getCentreRect)

public:
    struct Entry {
        QString label;
        /// Drawn as a small square at the box's left when valid.
        QColor swatch;
        bool enabled = true;
        /// Outlined in the accent colour, for the entry the client is on now.
        bool marked = false;
        /// What picked() reports; the menu never reads it.
        int id = -1;
        std::vector<Entry> children;

        bool hasChildren() const
        {
            return !children.empty();
        }
    };

    enum ActivateResultEnum {
        eActivateCancelled,
        eActivateDescended,
        eActivateAscended,
        eActivatePicked
    };

    /**
     * @brief The most boxes one grid is meant to hold; clients put the rest behind an entry of
     * their own.
     **/
    static int maxEntries();

    static QSize boxSize();
    static QSize centreBoxSize();
    static int boxGap();

    /**
     * @brief The rects of count boxes of size box around a centre box of size centre at the
     * origin, gap apart, in entry order.
     **/
    static std::vector<QRect> layoutBoxes(int count, const QSize& box, const QSize& centre, int gap);

    /**
     * @brief The index of the rect in rects that offset falls in, each grown by half of gap so
     * the pointer crossing between neighbours never lights nothing; -1 for none.
     **/
    static int boxAt(const std::vector<QRect>& rects, const QPoint& offset, int gap);

    /**
     * @brief Where a menu wanted at wanted goes so that bounds, its extent relative to its
     * centre, stays inside screen; at the screen's top-left where it is larger than the screen.
     * An empty screen leaves it at wanted.
     **/
    static QPoint centreOnScreen(const QPoint& wanted, const QRect& bounds, const QRect& screen);

    explicit HotboxMenu(QWidget* parent = nullptr);
    virtual ~HotboxMenu() OVERRIDE;

    /**
     * @brief Shows root's children around a centre box titled title at centre, kept on screen.
     **/
    void openMenu(const Entry& root, const QString& title, const QPoint& centre);

    /**
     * @brief Lights the enabled box under globalPos; over the centre box nothing is lit.
     **/
    void trackPointer(const QPoint& globalPos);

    /**
     * @brief Whether the pointer was last seen on the centre box; true from opening until the
     * first trackPointer().
     **/
    bool isPointerOnCentre() const
    {
        return _onCentre;
    }

    /**
     * @brief Opens the lit entry's grid; false when nothing with children is lit.
     **/
    bool descendLit();

    /**
     * @brief Acts on the lit box: opens its grid when it has children, emits picked() with its
     * id when it is a leaf. With nothing lit, the pointer on a nested grid's centre box goes back
     * to the parent grid; anywhere else it emits cancelled().
     **/
    ActivateResultEnum activateLit();

    /**
     * @brief Emits cancelled().
     **/
    void cancel();

    const Entry* getGrid() const;
    const Entry* getLitEntry() const;

    QPoint getCentre() const
    {
        return _levels.empty() ? QPoint() : _levels.back().centre;
    }

    QRect getCentreRect() const;
    QStringList getEntryLabels() const;
    QVariantList getEntryRects() const;

    int getLitIndex() const
    {
        return _lit;
    }

    QString getLitLabel() const;
    int getMarkedIndex() const;
    int getDepth() const
    {
        return _levels.empty() ? 0 : (int)_levels.size() - 1;
    }

    QStringList getPathLabels() const;
    QString getTitle() const;

Q_SIGNALS:

    void picked(int id);
    void cancelled();

protected:
    virtual void paintEvent(QPaintEvent* e) OVERRIDE;

private:
    struct Level {
        const Entry* entry;
        QString title;
        QPoint wanted;
        QPoint centre;
        std::vector<QRect> rects;
    };

    void pushLevel(const Entry* entry, const QString& title, const QPoint& wanted);
    void ascend();
    void relayout();

    Entry _root;
    std::vector<Level> _levels;
    int _lit;
    bool _onCentre;
    QPoint _localCentre;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_HotboxMenu_h
