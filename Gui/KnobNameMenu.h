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

#ifndef Gui_KnobNameMenu_h
#define Gui_KnobNameMenu_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <string>
#include <vector>

#include <QMenu>
#include <QString>

#include "Engine/EngineFwd.h"
#include "Engine/KnobTypes.h"

class QLineEdit;
class QWidgetAction;

NATRON_NAMESPACE_ENTER

/**
 * @brief The menu of a string field's names (KnobString::setNameMenuProvider()): each name with
 * its note, sorted as the provider gives them, under a filter field that narrows them as one
 * types. Picking an entry hands its name to the pick function.
 **/
class KnobNameMenu
    : public QMenu {
public:
    typedef std::function<void(const QString& name)> PickFunction;

    explicit KnobNameMenu(QWidget* parent);

    void setPickFunction(const PickFunction& pick);

    // Shows that the entries are being gathered; the filter text is cleared.
    void setListing();

    // Replaces the entries, or, without any, shows unavailable.
    void setEntries(const std::vector<KnobString::NameMenuEntry>& entries,
                    const QString& unavailable);

private:
    void rebuild();
    void onTriggered(QAction* action);

    std::vector<KnobString::NameMenuEntry> _entries;
    QString _unavailable;
    bool _listing;
    PickFunction _pick;
    QWidgetAction* _filterAction;
    QLineEdit* _filter;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_KnobNameMenu_h
