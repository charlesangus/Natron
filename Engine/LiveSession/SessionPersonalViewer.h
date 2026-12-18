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

#ifndef Engine_LiveSession_SessionPersonalViewer_h
#define Engine_LiveSession_SessionPersonalViewer_h

#include "Global/Macros.h"

#include <vector>

#include <QtCore/QPointF>
#include <QtCore/QString>

#include "Engine/EngineFwd.h"
#include "Engine/RectD.h"

NATRON_NAMESPACE_ENTER
namespace LiveSession {

/**
 * @brief The first top-level Viewer of project, in project order, whose owner is name, or null.
 **/
NodePtr findPersonalViewer(const ProjectPtr& project, const QString& name);

/**
 * @brief Where a new personal viewer goes in the node graph, whose y axis points down. Each rect
 * of viewerRects is a top-level viewer, x1/y1 being its position and x2/y2 its far corner;
 * graphBounds encloses every top-level node.
 *
 * With viewers, the spot one node width plus the standard spacing right of the right-most one, at
 * its y. Without, the spacing below the bottom-left corner of graphBounds; the origin when
 * graphBounds is null too.
 **/
QPointF personalViewerPosition(const std::vector<RectD>& viewerRects, const RectD& graphBounds);

/**
 * @brief Finds the personal viewer of the user called name in app's project, or claims or creates
 * it, and returns it; null when name is blank or no viewer could be made.
 *
 * With claimUnowned, which only the host passes, an unowned top-level viewer becomes name's: the
 * active one first. Otherwise a new Viewer is made right of the others and wired like the first
 * of them. The edits are recorded, so they reach the session's other users, but they are not an
 * undo step. Main thread only.
 **/
NodePtr ensurePersonalViewer(const AppInstancePtr& app, const QString& name, bool claimUnowned);

/**
 * @brief When viewer overlaps another top-level Viewer of its project, moves it where
 * personalViewerPosition() puts a new personal viewer among the other top-level nodes, and sets
 * position to that spot. Does nothing and returns false when it overlaps none, or unless viewer is
 * a top-level Viewer and the personal viewer of the user called name. The move is recorded unless
 * the caller suppresses recording. Main thread only.
 **/
bool placePersonalViewer(const NodePtr& viewer, const QString& name, QPointF* position);

/**
 * @brief Deletes every top-level Viewer of app's project whose owner is name, as a recorded edit
 * that is not an undo step. Does nothing for a blank name. Main thread only.
 **/
void removePersonalViewer(const AppInstancePtr& app, const QString& name);

} // namespace LiveSession
NATRON_NAMESPACE_EXIT

#endif // Engine_LiveSession_SessionPersonalViewer_h
