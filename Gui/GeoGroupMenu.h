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

#ifndef Gui_GeoGroupMenu_h
#define Gui_GeoGroupMenu_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>

#include <QMenu>
#include <QString>

#include "Engine/EngineFwd.h"

class QLineEdit;
class QWidgetAction;

NATRON_NAMESPACE_ENTER

/**
 * @brief The menu of a geometry group field: the groups of the classes it lists, with their
 * member counts, then the name and path attribute values of those classes as @name=... terms.
 * Each section shows at most kMaxEntries entries; past that a filter field at the top narrows
 * them. Picking an entry hands its pattern term to the pick function, with append set when Ctrl
 * was held.
 **/
class GeoGroupMenu
    : public QMenu {
public:
    static constexpr int kMaxEntries = 200;

    struct Content {
        // Null when the input has not been evaluated yet; unavailable then says why.
        GeoGroupSummaryConstPtr summary;
        QString unavailable;
        // GeoGroupClassFlags of the classes listed.
        unsigned classes = 0;
        // Each entry names its class, for a field whose class is guessed from its pattern.
        bool tagged = false;
    };

    typedef std::function<void(const QString& term, bool append)> PickFunction;

    explicit GeoGroupMenu(QWidget* parent);

    void setPickFunction(const PickFunction& pick);

    // Replaces the entries with content's; the filter text is cleared.
    void setContent(const Content& content);

private:
    virtual void mouseReleaseEvent(QMouseEvent* e) OVERRIDE FINAL;
    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE FINAL;

    void rebuild();
    void onTriggered(QAction* action);

    Content _content;
    PickFunction _pick;
    QWidgetAction* _filterAction;
    QLineEdit* _filter;
    // Modifiers of the event that triggers an entry, which keyboardModifiers() misses for
    // synthesised events.
    Qt::KeyboardModifiers _triggerModifiers;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_GeoGroupMenu_h
