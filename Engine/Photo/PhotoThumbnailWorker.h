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

#ifndef Engine_Photo_PhotoThumbnailWorker_h
#define Engine_Photo_PhotoThumbnailWorker_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include <QtCore/QString>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/// The command-line switch (without dashes) that turns NatronRenderer into a thumbnail worker; its
/// value is the name of the local server to connect to.
extern const char kPhotoThumbnailWorkerSwitch[];

/// A Viewer of a take and the node connected to its first input. viewerPath is the Viewer's fully
/// qualified name, or what it would be for a Viewer that is not loaded.
struct TakeViewerFeed {
    std::string viewerPath;
    NodePtr feed;
};

/// The feeds of the activated Viewers among nodes whose first input is connected.
std::vector<TakeViewerFeed> viewerFeedsOf(const NodesList& nodes);

/// The node whose image stands for a take, given every node of the take, those inside groups
/// included, and its Viewer feeds: the activated RenderOutput whose purpose is "thumbnail", else
/// the first activated RenderOutput, else the feed of the first Viewer. "First" is by fully
/// qualified name. Null when there is none.
NodePtr pickTakeOutput(const NodesList& nodes, const std::vector<TakeViewerFeed>& viewerFeeds);

/// Loads a take project into a scratch app instance of this process, renders its thumbnail output
/// once at longEdge pixels and writes the JPEG to outFile, shown through the OpenColorIO display,
/// view and look of the take's first Viewer (the project's defaults when it has none), as the
/// Viewer shows it. Blocks the calling thread, which must be the main thread. Returns the reason
/// for a failure, empty on success. threads, when above 0, caps OpenImageIO's and OpenEXR's thread
/// pools for the render.
std::string renderTakeThumbnail(const std::string& takeFile, int longEdge, const std::string& outFile, int threads = 0);

/// Sets this process's image cache to PhotoThumbnailRenderer::kWorkerCacheBytes, whatever the
/// machine's RAM.
void applyWorkerCacheBudget();

/// The worker process: connects to the local server named serverName, renders the take of each job
/// line it receives and answers with one line. Returns the exit code once the server closes the
/// connection. Job and reply lines are tab separated, with every text field percent-encoded:
///   job:   "JOB" id takeFile outFile longEdge threads
/// threads sets the number of render threads for that job and the ones after it.
///   reply: "OK" id                 or  "ERR" id message
int runPhotoThumbnailWorker(const QString& serverName);

NATRON_NAMESPACE_EXIT

#endif // Engine_Photo_PhotoThumbnailWorker_h
