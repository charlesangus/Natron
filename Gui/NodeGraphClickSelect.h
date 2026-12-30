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

#ifndef Gui_NodeGraphClickSelect_h
#define Gui_NodeGraphClickSelect_h

#include "Global/Macros.h"

#include <cstddef>

NATRON_NAMESPACE_ENTER

enum PressOnItemSelectionEnum {
    ePressOnItemSelectAlone,
    ePressOnItemAddToSelection,
    // A press on a selected item keeps the whole selection so a drag can move it; a release that
    // never became a drag then narrows the selection to the pressed item, as in any file browser.
    ePressOnItemRememberForCollapse,
    ePressOnItemRemoveFromSelection,
    ePressOnItemKeepSelection,
};

// shiftOnly and noModifiers are exclusive, so Ctrl (with or without Shift) keeps the selection.
inline PressOnItemSelectionEnum
pressOnItemSelection(bool itemSelected,
                     bool shiftOnly,
                     bool noModifiers,
                     std::size_t selectionSize)
{
    if (!itemSelected) {
        return shiftOnly ? ePressOnItemAddToSelection : ePressOnItemSelectAlone;
    }
    if (noModifiers && (selectionSize > 1)) {
        return ePressOnItemRememberForCollapse;
    }
    if (shiftOnly) {
        return ePressOnItemRemoveFromSelection;
    }

    return ePressOnItemKeepSelection;
}

enum NodeReleaseEnum {
    eNodeReleaseNothing,
    eNodeReleaseOpenPanel,
    eNodeReleaseCollapseSelection,
    eNodeReleaseEndDrag,
};

// rememberedItemStillSelected is false when the remembered item went away or left the selection
// while the button was held.
inline NodeReleaseEnum
nodeReleaseAction(bool draggedPastDragDistance,
                  bool controlDown,
                  bool rememberedItemStillSelected)
{
    if (draggedPastDragDistance) {
        return eNodeReleaseEndDrag;
    }
    if (controlDown) {
        return eNodeReleaseOpenPanel;
    }

    return rememberedItemStillSelected ? eNodeReleaseCollapseSelection : eNodeReleaseNothing;
}

NATRON_NAMESPACE_EXIT

#endif // Gui_NodeGraphClickSelect_h
