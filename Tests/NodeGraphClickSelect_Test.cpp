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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <gtest/gtest.h>

#include "Gui/NodeGraphClickSelect.h"

NATRON_NAMESPACE_USING

TEST(NodeGraphClickSelect, PressOnUnselectedItemSelectsItAlone)
{
    EXPECT_EQ(ePressOnItemSelectAlone, pressOnItemSelection(false, false, true, 3));
}

TEST(NodeGraphClickSelect, ShiftPressOnUnselectedItemAddsIt)
{
    EXPECT_EQ(ePressOnItemAddToSelection, pressOnItemSelection(false, true, false, 3));
}

TEST(NodeGraphClickSelect, CtrlPressOnUnselectedItemSelectsItAlone)
{
    EXPECT_EQ(ePressOnItemSelectAlone, pressOnItemSelection(false, false, false, 3));
}

TEST(NodeGraphClickSelect, PlainPressOnSelectedItemOfMultiSelectionIsRemembered)
{
    EXPECT_EQ(ePressOnItemRememberForCollapse, pressOnItemSelection(true, false, true, 3));
}

TEST(NodeGraphClickSelect, PlainPressOnSoleSelectedItemKeepsIt)
{
    EXPECT_EQ(ePressOnItemKeepSelection, pressOnItemSelection(true, false, true, 1));
}

TEST(NodeGraphClickSelect, ShiftPressOnSelectedItemRemovesIt)
{
    EXPECT_EQ(ePressOnItemRemoveFromSelection, pressOnItemSelection(true, true, false, 3));
    EXPECT_EQ(ePressOnItemRemoveFromSelection, pressOnItemSelection(true, true, false, 1));
}

TEST(NodeGraphClickSelect, CtrlPressOnSelectedItemKeepsTheSelection)
{
    EXPECT_EQ(ePressOnItemKeepSelection, pressOnItemSelection(true, false, false, 3));
}

TEST(NodeGraphClickSelect, ReleaseWithoutDragCollapsesToTheRememberedItem)
{
    EXPECT_EQ(eNodeReleaseCollapseSelection, nodeReleaseAction(false, false, true));
}

TEST(NodeGraphClickSelect, ReleaseWithNothingRememberedDoesNothing)
{
    EXPECT_EQ(eNodeReleaseNothing, nodeReleaseAction(false, false, false));
}

TEST(NodeGraphClickSelect, CtrlReleaseWithoutDragOpensThePanelInsteadOfCollapsing)
{
    EXPECT_EQ(eNodeReleaseOpenPanel, nodeReleaseAction(false, true, true));
    EXPECT_EQ(eNodeReleaseOpenPanel, nodeReleaseAction(false, true, false));
}

TEST(NodeGraphClickSelect, ReleaseAfterDragEndsTheDragWhateverIsHeldOrRemembered)
{
    EXPECT_EQ(eNodeReleaseEndDrag, nodeReleaseAction(true, false, true));
    EXPECT_EQ(eNodeReleaseEndDrag, nodeReleaseAction(true, true, false));
}
