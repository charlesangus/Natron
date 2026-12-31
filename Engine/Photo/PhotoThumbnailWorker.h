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

#include <QtCore/QByteArray>
#include <QtCore/QString>

#include "Engine/EngineFwd.h"
#include "Engine/RectI.h"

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

/// The size in square pixels of a thumbnail longEdge pixels long of a display window of format
/// whose pixels are par times as wide as they are tall.
struct ThumbnailSize {
    int width = 0;
    int height = 0;
};
ThumbnailSize thumbnailSize(const RectI& format, double par, int longEdge);

/// The largest mipmap level L at which an edge pixels long is still at least length pixels long,
/// edge / 2^L >= length. 0 when edge is no longer than length.
unsigned int thumbnailMipmapLevel(int edge, int length);

/// The mipmap level a thumbnail of size renders at from format: the largest at which format is
/// still at least as big as size on both axes, so the thumbnail is only ever downscaled from it.
/// Each axis is measured in format's own, unsqueezed, pixels.
unsigned int thumbnailMipmapLevel(const RectI& format, const ThumbnailSize& size);

/// What renderTakeThumbnail rendered: the mipmap level the output node was asked for, the part of
/// its display window at that level that was rendered, and the size of the JPEG.
struct TakeThumbnailRenderInfo {
    unsigned int mipmapLevel = 0;
    RectI renderedRect;
    int width = 0;
    int height = 0;
};

/// Loads a take project into a scratch app instance of this process, renders its thumbnail output
/// once, at the mipmap level thumbnailMipmapLevel() picks for longEdge, and writes a JPEG longEdge
/// pixels long to outFile, shown through the OpenColorIO display, view and look of the take's first
/// Viewer (the project's defaults when it has none), as the Viewer shows it. Only the display
/// window is kept. Nothing but outFile is written. Blocks the calling thread, which must be the
/// main thread. Returns the reason for a failure, empty on success. threads, when above 0, caps
/// OpenImageIO's and OpenEXR's thread pools for the render. abortInfo, when set, lets another
/// thread stop the job with setAborted(); it then fails without writing outFile. info, when set,
/// receives what was rendered.
std::string renderTakeThumbnail(const std::string& takeFile,
                                int longEdge,
                                const std::string& outFile,
                                int threads = 0,
                                const AbortableRenderInfoPtr& abortInfo = AbortableRenderInfoPtr(),
                                TakeThumbnailRenderInfo* info = nullptr);

/// Sets this process's image cache to PhotoThumbnailRenderer::kWorkerCacheBytes, whatever the
/// machine's RAM.
void applyWorkerCacheBudget();

/// Turns off saving this process's preferences, then has Raw Demosaic nodes render zoomed out
/// with the Fast method: a thumbnail is always zoomed out, and the choice must never reach the
/// preferences the user's own instances share.
void applyWorkerSettings();

/// The worker process: connects to the local server named serverName, renders the take of each job
/// line it receives and answers with one line. Returns the exit code once the server closes the
/// connection. Lines are tab separated, with every text field percent-encoded:
///   job:    "JOB" id takeFile outFile longEdge threads
/// threads sets the number of render threads for that job and the ones after it.
///   cancel: "CANCEL" id
/// stops job id, whether it renders or waits; one already answered is left alone.
///   reply:  "OK" id workerThreads  or  "ERR" id message  or  "CANCELLED" id
int runPhotoThumbnailWorker(const QString& serverName);

/// The job loop of runPhotoThumbnailWorker() over the connected stream socket fd, which it takes
/// over and closes; pending holds bytes already read from it. Jobs render on the calling thread,
/// which must be the main thread, while a thread of its own reads the next lines.
int runPhotoThumbnailWorkerOn(int fd, const QByteArray& pending = QByteArray());

NATRON_NAMESPACE_EXIT

#endif // Engine_Photo_PhotoThumbnailWorker_h
