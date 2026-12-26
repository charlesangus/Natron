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

#ifndef Gui_EditModePieMenu_h
#define Gui_EditModePieMenu_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QWidget>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Gui/EditModePieModel.h"
#include "Gui/GuiFwd.h"

class QPaintEvent;
class QPainter;

NATRON_NAMESPACE_ENTER

/**
 * @brief The Edit Mode pie: a ring of wedges around where the shortcut was held, one per entry
 * of an EditModePieEntry tree. It takes no input itself; the Edit Mode controller feeds it the
 * pointer and acts on what is lit. Moving past the ring on a group or "More" wedge opens that
 * entry's ring centred on the pointer, and coming back to a nested ring's centre goes back to
 * its parent, centred on the pointer in turn.
 **/
class EditModePieMenu
    : public QWidget {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON
    Q_PROPERTY(QStringList entries READ getEntryLabels)
    Q_PROPERTY(int litIndex READ getLitIndex)
    Q_PROPERTY(QString litLabel READ getLitLabel)
    Q_PROPERTY(int currentIndex READ getCurrentIndex)
    Q_PROPERTY(int depth READ getDepth)
    Q_PROPERTY(QStringList path READ getPathLabels)
    Q_PROPERTY(QPoint ringCentre READ getRingCentre)

public:
    static double centreRadius();
    static double ringRadius();

    explicit EditModePieMenu(QWidget* parent = nullptr);
    virtual ~EditModePieMenu() OVERRIDE;

    /**
     * @brief Shows root's ring centred on centre, kept on screen. current is the knob the Edit
     * Mode is on, which the wedge holding it marks; null with the mode off.
     **/
    void open(const EditModePieEntry& root, const QPoint& centre, const KnobGui* current);

    /**
     * @brief Lights the wedge the pointer at globalPos points into, and moves between rings as
     * the pointer leaves the ring on a group or comes back to a nested ring's centre.
     **/
    void trackPointer(const QPoint& globalPos);

    /**
     * @brief Opens the lit entry's ring centred on globalPos; false when nothing with children
     * is lit.
     **/
    bool descendLit(const QPoint& globalPos);

    const EditModePieEntry* getLitEntry() const;

    const EditModePieEntry* getRing() const;

    QPoint getRingCentre() const
    {
        return _rings.empty() ? QPoint() : _rings.back().centre;
    }

    QStringList getEntryLabels() const;
    int getLitIndex() const
    {
        return _lit;
    }

    QString getLitLabel() const;
    int getCurrentIndex() const;
    int getDepth() const
    {
        return _rings.empty() ? 0 : (int)_rings.size() - 1;
    }

    QStringList getPathLabels() const;

protected:
    virtual void paintEvent(QPaintEvent* e) OVERRIDE;

private:
    struct Ring {
        const EditModePieEntry* entry;
        QPoint centre;
        bool leftCentre;
    };

    void pushRing(const EditModePieEntry* entry, const QPoint& wantedCentre);
    void ascend(const QPoint& globalPos);
    void relayout();
    QRect labelRect(int index, int count, const EditModePieEntry& entry) const;
    void drawWedgeIcon(QPainter& p, const EditModePieEntry& entry, const QPointF& at) const;

    EditModePieEntry _root;
    std::vector<Ring> _rings;
    int _lit;
    /// Only ever compared, never followed: the knob may be gone by the time the pie paints.
    const KnobGui* _current;
    QPoint _localCentre;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_EditModePieMenu_h
