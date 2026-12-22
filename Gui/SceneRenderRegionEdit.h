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

#ifndef NATRON_GUI_SCENERENDERREGIONEDIT_H
#define NATRON_GUI_SCENERENDERREGIONEDIT_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include <QtCore/QString>

#include "Engine/EngineFwd.h"
#include "Gui/GuiFwd.h"
#include "Gui/SceneRenderRegion.h"

// The scene viewer's render region tool apart from drawing: whether it shows and edits, why not,
// and the USDRenderSettings node whose Data Window it edits. Free of GL and USD.

NATRON_NAMESPACE_ENTER

namespace SceneRenderRegionEdit {
enum StateEnum {
    // Enable Render Region is off.
    eStateHidden = 0,
    // The stage has no active render settings prim and no USDRenderSettings node is upstream.
    eStateNoSettingsNode,
    // A USDRenderSettings node is upstream, but the stage has no active render settings prim.
    eStateNoActiveSettings,
    // The active prim names no camera, or the view does not look through it: no rectangle.
    eStateNotLookingThrough,
    // Storm renders the view: the rectangle is drawn dimmed and does nothing.
    eStateStorm,
    // The active prim comes from a file, not from a node: the rectangle shows and cannot be dragged.
    eStateReadOnly,
    eStateEditable
};

struct Inputs {
    bool enabled = false;
    bool hasActivePrim = false;
    // A USDRenderSettings node is upstream of the viewed node, active or not.
    bool hasSettingsNodeUpstream = false;
    // The USDRenderSettings node that authored the active prim was found.
    bool hasAuthoringNode = false;
    bool lookingThroughSettingsCamera = false;
    bool storm = false;
};

StateEnum state(const Inputs& inputs);

// Whether the tool can be used at all: false in the states where it is disabled with a tooltip.
bool isAvailable(const Inputs& inputs);

bool drawsRegion(StateEnum state);

bool isEditable(StateEnum state);

// Why the tool is disabled or read-only for inputs; empty when it edits, or would if it were on.
QString reason(const Inputs& inputs);

/**
 * @brief The USDRenderSettings node upstream of viewed whose prim ends up at primPath, following
 * reparenting nodes as the camera lookup does. Null when none is: the prim then comes from a file.
 **/
NodePtr findSettingsNode(const NodePtr& viewed, const std::string& primPath);

// Whether any enabled USDRenderSettings node is upstream of viewed.
bool hasSettingsNodeUpstream(const NodePtr& viewed);

// The Data Window knob of a USDRenderSettings node, false when node has none.
bool readDataWindow(const NodePtr& node, SceneRenderRegion::Rect* region);

/**
 * @brief Writes region to node's Data Window knob as one edit, recorded in history (when not null)
 * as one undoable step whose undo restores the knob's values from before the call. False when the
 * node has no such knob or region equals the knob's values.
 **/
bool writeDataWindow(const NodePtr& node, const SceneRenderRegion::Rect& region, UndoHistory* history);
} // namespace SceneRenderRegionEdit

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_SCENERENDERREGIONEDIT_H
