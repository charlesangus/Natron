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

#ifndef Gui_MaterialLoader_h
#define Gui_MaterialLoader_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The Load button of a USDEditMaterial in the GUI. The node's input scene is evaluated
 * and its Material Path read on workers, with the payloads a viewer showing the node has loaded
 * and no others, so the GUI stays responsive; the network is then built on the main thread as
 * one undo step. Loading another material, or resetting, over a network with edits asks first. Refusals and
 * edits that could not be kept are shown as notifications.
 **/
namespace MaterialLoader {
// Starts a load of node, a USDEditMaterial, replacing its whole network when reset is set; does
// nothing while one of it is already running. Main thread.
void start(const NodePtr& node,
           bool reset = false);
} // namespace MaterialLoader

NATRON_NAMESPACE_EXIT

#endif // Gui_MaterialLoader_h
