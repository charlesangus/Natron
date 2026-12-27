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

#ifndef Gui_EditModePieModel_h
#define Gui_EditModePieModel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QString>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EditModeKind.h"
#include "Engine/EngineFwd.h"

#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

enum EditModePieEntryTypeEnum {
    eEditModePieEntryKnob,
    eEditModePieEntryGroup,
    eEditModePieEntryMore
};

/**
 * @brief One entry of the Edit Mode pie: a knob to engage on, or a knob group or "More" whose
 * children make a grid of their own. The root is a group holding the page's top grid.
 **/
struct EditModePieEntry {
    EditModePieEntryTypeEnum type = eEditModePieEntryGroup;
    QString label;
    EditModeKindEnum editKind = eEditModeKindIneligible;
    KnobGuiWPtr knob;
    /// The skewY of a Skew entry that stands for skewX and skewY together.
    KnobGuiWPtr partner;
    KnobIWPtr group;
    /// The dimension of a broken knob the entry edits alone, -1 for the whole knob.
    int part = -1;
    std::vector<EditModePieEntry> children;

    bool hasChildren() const
    {
        return !children.empty();
    }

    /**
     * @brief Whether knobGui is this entry's knob or partner, or that of any entry under it.
     **/
    bool holds(const KnobGui* knobGui) const;

    /**
     * @brief As holds(knobGui), except that an entry for one dimension of a broken knob only
     * holds knobGui's part. A negative part matches every dimension.
     **/
    bool holds(const KnobGui* knobGui, int part) const;
};

/**
 * @brief The most entries one grid has; entries past it go behind a "More" entry.
 **/
int editModePieMaxWedges();

/**
 * @brief The pie for knobs, which are eligible Edit Mode knobs in panel order: each knob's
 * parent groups nest it, a group with a single entry shows that entry in its place, a skewX and
 * skewY that edit together are one "Skew" entry, a top grid that would hold one group alone
 * holds that group's entries instead, and any grid with more than
 * editModePieMaxWedges() entries keeps one fewer and puts the rest behind "More".
 **/
EditModePieEntry buildEditModePieTree(const std::vector<KnobGui*>& knobs);

/**
 * @brief The panel's eligible Edit Mode knobs on page, in panel order, counting knobs in folded
 * groups; none when page is null, as knobs from other pages never join the pie.
 **/
std::vector<KnobGui*> editModePieKnobsOnPage(DockablePanel* panel, const KnobPagePtr& page);

EditModePieEntry buildEditModePie(DockablePanel* panel, const KnobPagePtr& page);

NATRON_NAMESPACE_EXIT

#endif // Gui_EditModePieModel_h
