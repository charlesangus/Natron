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

#ifndef Gui_NodeChangeRows_h
#define Gui_NodeChangeRows_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/ProjectMerge.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What a graph comparison lists for one node, one readable line per change: each changed
 * knob as before → after, with the key counts and key times of curves, the sources of inputs, a
 * rename, and the user knobs, roto shapes, tracks, position, appearance or plug-in that changed.
 * Before is the compared version, after the live graph.
 **/
namespace NodeChangeRows {

struct Row {
    QString text;
    // The name of the changed knob the row describes, empty for other rows.
    std::string knob;
};

std::vector<Row> describe(const ProjectMerge::NodeChange& change);

// The rows of a local edit an update keeps, from ChangeSummary::kept: each names the edit as kept,
// and none names a knob, since there is nothing to pick for one.
std::vector<Row> describeKept(const ProjectMerge::NodeChange& change);

QStringList texts(const ProjectMerge::NodeChange& change);

} // namespace NodeChangeRows

NATRON_NAMESPACE_EXIT

#endif // Gui_NodeChangeRows_h
