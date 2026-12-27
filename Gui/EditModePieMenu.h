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
#include <QWidget>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Gui/EditModePieModel.h"
#include "Gui/GuiFwd.h"
#include "Gui/HotboxMenu.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The Edit Mode pie: a HotboxMenu of an EditModePieEntry tree, titled with the root's
 * label, with a colour swatch on colour knobs and the entries holding the current knob marked.
 * It takes no input itself; the Edit Mode controller feeds it the pointer and acts on what it
 * picks.
 **/
class EditModePieMenu
    : public HotboxMenu {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit EditModePieMenu(QWidget* parent = nullptr);
    virtual ~EditModePieMenu() OVERRIDE;

    /**
     * @brief Shows root's entries around centre, kept on screen. current is the knob the Edit
     * Mode is on, which the entries holding it mark; null with the mode off.
     **/
    void open(const EditModePieEntry& root, const QPoint& centre, const KnobGui* current, int currentPart = -1);

    /**
     * @brief The pie entry behind a menu entry id, as picked() reports it; null for none.
     **/
    const EditModePieEntry* getPieEntry(int id) const;

    const EditModePieEntry* getLitPieEntry() const;

private:
    HotboxMenu::Entry toMenuEntry(const EditModePieEntry& entry, const KnobGui* current, int currentPart);

    EditModePieEntry _root;
    std::vector<const EditModePieEntry*> _byId;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_EditModePieMenu_h
